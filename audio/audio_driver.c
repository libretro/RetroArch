/**
 *  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2025 - Daniel De Matteis
 *  Copyright (C) 2023-2025 - Jesse Talavera-Greenberg
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under
 *  the terms of the GNU General Public License as published by the Free
 *  Software Foundation, either version 3 of the License, or (at your option)
 *  any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT
 *  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 *  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 *  more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with RetroArch. If not, see <http://www.gnu.org/licenses/>.
 **/

#include <limits.h>
#include <math.h>
#include <retro_math.h>
#include <string.h>
#include <memalign.h>

#if defined(__SSE__)
#include <xmmintrin.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#endif

#include <audio/conversion/simd.h>
#if (defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON))
#include <arm_neon.h>
#endif
#include <features/features_cpu.h>

#include "audio_driver.h"
#include "audio_sample_convert.h"
#ifdef HAVE_PYROWAVE
#include "audio_pyrowave.h"
#include "../record/record_pyrowave_receiver.h"
#endif

#include "../defaults.h"
#include "audio_stretch.h"
#include "audio_speed_lpf.h"

#include <retro_assert.h>
#include <string/stdstring.h>
#include <encodings/utf.h>
#include <retro_miscellaneous.h>
#include <clamping.h>
#include <audio/conversion/float_to_s16.h>
#include <audio/conversion/s16_to_float.h>
#include <audio/sinc_resampler_int16.h>
#ifdef HAVE_NEAREST_RESAMPLER
#include <audio/nearest_resampler_int16.h>
#endif
#ifdef HAVE_CC_RESAMPLER
#include <audio/cc_resampler_int16.h>
#endif
#include <audio/conversion/dual_mono.h>
#include <audio/audio_mix.h>
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
#include <immintrin.h>
#endif
#ifdef HAVE_AUDIOMIXER
#include <audio/audio_mixer.h>
#include "../tasks/task_audio_mixer.h"
#endif
#ifdef HAVE_DSP_FILTER
#include <audio/dsp_filter.h>
#endif
#include "device_list.h"
#include <lists/dir_list.h>

#include <compat/strl.h>

#ifdef HAVE_THREADS
#include "audio_thread_wrapper.h"
#include "audio_pipeline_layout.h"
#endif

#ifdef HAVE_MENU
#include "../menu/menu_driver.h"
#endif

#ifdef HAVE_NETWORKING
#include "../network/netplay/netplay.h"
#endif

#ifdef HAVE_MICROPHONE
#include "microphone_driver.h"
#endif

#include "../command.h"
#include "../configuration.h"
#include "../core_instance.h"
#include "../driver.h"
#include "../frontend/frontend_driver.h"
#include "../retroarch.h"
#include "../list_special.h"
#include "../file_path_special.h"
#include "../record/record_driver.h"
#if defined(HAVE_RECORD_MEDIACODEC) || defined(HAVE_PYROWAVE) || defined(RECORD_AUDIO_TAP_TEST)
#include "../record/record_audio_tap.h"
#endif
#include "../tasks/task_content.h"
#include "../runloop.h"
#include "../midi_driver.h"
#include "../verbosity.h"

#ifdef HAVE_PYROWAVE
/* Audio-owner borrows only; detach precedes binding destruction. */
static record_pyrowave_audio_clock_t *audio_driver_pyrowave_output;
static record_pyrowave_audio_clock_t *audio_driver_pyrowave_pending;
static bool audio_driver_pyrowave_lend;
#endif

/* Set before device construction and kept stable until device teardown. */
static bool audio_driver_presentation_request;
static bool audio_driver_presentation_changed;

#ifdef HAVE_THREADS
typedef struct audio_pipeline_stretch audio_pipeline_stretch_t;

struct audio_pipeline_stretch_block
{
   const void *data;
   size_t frames;
   /* Source frames released immediately by WSOLA/LPF; direct views release their
    * source only when acknowledged with consume(). */
   size_t input_used;
   unsigned layout;
   uint32_t reset_serial;
   /* Unchanged source frames; consume() releases their ring storage.
    * The view may use one-frame wrap scratch. */
   bool passthrough;
};

struct audio_pipeline_stretch
{
   audio_stretch_stream_t *stream;
   retro_spsc_t *ring;
   audio_pipeline_layout_t *metadata;
   const uint8_t *direct;
   void *output;
   size_t output_frames, filtered;
   audio_speed_lpf_t lpf;
   size_t direct_frames, offered, frame_bytes, sample_bytes;
   unsigned layout;
   uint32_t seen_reset, reset_serial, cutoff, control;
   bool draining_layout, direct_source;
   union { float f[AUDIO_STRETCH_MAX_CHANNELS]; int16_t i[AUDIO_STRETCH_MAX_CHANNELS]; } wrap;
};
#endif

#if (defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON))
#define AUDIO_CLAMP_FEATURE RETRO_SIMD_NEON
#elif defined(__SSE2__)
#define AUDIO_CLAMP_FEATURE RETRO_SIMD_SSE2
#elif defined(__SSE__)
#define AUDIO_CLAMP_FEATURE RETRO_SIMD_SSE
#endif
#ifdef AUDIO_CLAMP_FEATURE
static bool audio_clamp_simd_enabled;
#endif

audio_driver_t audio_null = {
   NULL, /* init */
   NULL, /* write */
   NULL, /* stop */
   NULL, /* start */
   NULL, /* alive */
   NULL, /* set_nonblock_state */
   NULL, /* free */
   NULL, /* use_float */
   "null",
   NULL,
   NULL,
   NULL, /* write_avail */
   NULL, /* buffer_size */
   NULL  /* write_raw */
};

audio_driver_t *audio_drivers[] = {
#ifdef HAVE_ALSA
   &audio_alsa,
#endif
#ifdef HAVE_TINYALSA
   &audio_tinyalsa,
#endif
#if defined(HAVE_AUDIOIO)
   &audio_audioio,
#endif
#if defined(HAVE_OSS) || defined(HAVE_OSS_BSD)
   &audio_oss,
#endif
#ifdef HAVE_RSOUND
   &audio_rsound,
#endif
#ifdef HAVE_COREAUDIO
   &audio_coreaudio,
#endif
#ifdef HAVE_AL
   &audio_openal,
#endif
#ifdef HAVE_SL
   &audio_opensl,
#endif
#ifdef HAVE_AAUDIO
   &audio_aaudio,
#endif
#ifdef HAVE_ROAR
   &audio_roar,
#endif
#ifdef HAVE_JACK
   &audio_jack,
#endif
#ifdef HAVE_WASAPI
   &audio_wasapi,
#endif
#ifdef HAVE_ASIO
   &audio_asio,
#endif
#ifdef HAVE_WDMKS
   &audio_wdmks,
#endif
#ifdef HAVE_XAUDIO
   &audio_xa,
#endif
#ifdef HAVE_DSOUND
   &audio_dsound,
#endif
#ifdef HAVE_WAVEOUT
   &audio_waveout,
#endif
#ifdef HAVE_SDL
   &audio_sdl1,
#endif
#ifdef HAVE_SDL2
   &audio_sdl2,
#endif
#ifdef HAVE_SDL3
   &audio_sdl3,
#endif
#ifdef HAVE_PULSE
   &audio_pulse,
#endif
#ifdef HAVE_PIPEWIRE
   &audio_pipewire,
#endif
#if defined(__PSL1GHT__) || defined(__PS3__)
   &audio_ps3,
#endif
#ifdef XENON
   &audio_xenon360,
#endif
#ifdef GEKKO
   &audio_gx,
#endif
#ifdef WIIU
   &audio_ax,
#endif
#if defined(HAVE_RWEBAUDIO)
   &audio_rwebaudio,
#endif
#if defined(HAVE_AUDIOWORKLET)
   &audio_audioworklet,
#endif
#if defined(PSP)
  &audio_psp,
#endif
#if defined(VITA)
  &audio_psp2,
#endif
#if defined(ORBIS)
  &audio_ps4,
#endif
#if defined(PS2)
  &audio_ps2,
#endif
#ifdef _3DS
   &audio_ctr_csnd,
   &audio_ctr_dsp,
#endif
#ifdef SWITCH
   &audio_switch,
   &audio_switch_libnx_audren,
#endif
   &audio_null,
   NULL,
};

#ifdef HAVE_MICROPHONE
static microphone_driver_state_t mic_driver_st;

microphone_driver_t microphone_null = {
      NULL,
      NULL,
      NULL,
      "null",
      NULL,
      NULL,
      NULL,
      NULL
};

microphone_driver_t *microphone_drivers[] = {
#ifdef HAVE_ALSA
      &microphone_alsa,
#endif
#ifdef HAVE_WASAPI
      &microphone_wasapi,
#endif
#ifdef HAVE_WDMKS
      &microphone_wdmks,
#endif
#ifdef HAVE_SDL2
      &microphone_sdl, /* Microphones are not supported in SDL 1 */
#endif
#ifdef HAVE_SDL3
      &microphone_sdl3,
#endif
#ifdef HAVE_PIPEWIRE
      &microphone_pipewire,
#endif
#ifdef HAVE_PULSE
      &microphone_pulse,
#endif
#ifdef HAVE_JACK
      &microphone_jack,
#endif
#ifdef HAVE_AL
      &microphone_openal,
#endif
#ifdef HAVE_TINYALSA
      &microphone_tinyalsa,
#endif
#ifdef HAVE_AAUDIO
      &microphone_aaudio,
#endif
#if defined(HAVE_SL) && defined(ANDROID)
      &microphone_opensl,
#endif
#if defined(HAVE_COREAUDIO)
      &microphone_coreaudio,
#endif
#if defined(HAVE_WAVEOUT)
      &microphone_wavein,
#endif
#if defined(HAVE_OSS) || defined(HAVE_OSS_BSD)
      &microphone_oss,
#endif
#if defined(HAVE_AUDIOIO)
      &microphone_audioio,
#endif
#if defined(HAVE_ASIO)
      &microphone_asio,
#endif
#if defined(VITA)
      &microphone_vita,
#endif
#if defined(SWITCH) && defined(HAVE_LIBNX)
      &microphone_switch,
#endif
#if defined(__EMSCRIPTEN__)
      &microphone_web,
#endif
      &microphone_null,
      NULL,
};
#endif

static audio_driver_state_t audio_driver_st = {0}; /* double alignment */
#ifdef HAVE_AUDIOMIXER
static unsigned audio_driver_mixer_init_rate;
#endif

struct audio_inline_transport
{
   audio_stretch_stream_t *stream;
   void *output, *source, *front;
   unsigned channels, layout;
   audio_speed_lpf_t lpf;
   uint32_t cutoff;
   bool floating, bypassed, source_progress;
};

/* A device set aside across a content switch, and what it was opened
 * with: the next init takes it back when it would open the same, and
 * frees it otherwise. Stopped while it waits - the threaded wrapper
 * parked, so its thread reads nothing that is rebuilt meanwhile. */
static struct
{
   const audio_driver_t *driver;
   void    *data;
   char     ident[sizeof(((settings_t*)0)->arrays.audio_driver)];
   char     device[sizeof(((settings_t*)0)->arrays.audio_device)];
   size_t   device_latency_frames;
   size_t   device_period_frames;
   unsigned rate;
   unsigned latency;
   bool     wrapper;
   bool     priority;
   bool     fast_cores;
   bool     requested;
} audio_driver_kept;
/* The latency the open device was asked for, and whether it was opened
 * through the threaded wrapper. */
static unsigned audio_driver_open_latency;
static bool     audio_driver_open_wrapper;
/* The rest of what the open device and pipeline were set up with that
 * a content switch can change - a core's override, its float or
 * multi-channel entries, its own audio callback - for
 * audio_driver_session_carry_ok() to compare against. */
static struct
{
   unsigned out_rate;
   unsigned resampler_quality;
   bool     hq_oversampling;
   bool     virtual_surround;
   bool     threaded_pipeline;
   bool     priority;
   bool     fast_cores;
   bool     core_float;
   bool     core_multi;
   bool     callback;
   char     ident[sizeof(((settings_t*)0)->arrays.audio_driver)];
   char     device[sizeof(((settings_t*)0)->arrays.audio_device)];
   char     resampler[sizeof(((settings_t*)0)->arrays.audio_resampler)];
} audio_driver_opened;

/* Said once each. IMPLAUSIBLE, TOO_SLOW and UNSETTLED are the
 * estimator's and live in sink_warned; DROPPED is the flush's and
 * lives in sink_warned_flush. The two run on different threads; see
 * the note at their declaration. */
enum
{
   AUDIO_SINK_WARNED_IMPLAUSIBLE = 1 << 0,
   AUDIO_SINK_WARNED_DROPPED     = 1 << 1,
   AUDIO_SINK_WARNED_TOO_SLOW    = 1 << 2,
   AUDIO_SINK_WARNED_UNSETTLED   = 1 << 3
};

/* A stage that makes the device's frames one at a time, its state
 * carried from one call to the next: frames [@first, @first + @n) of
 * the flush into @dst. A stage ending in float-to-s16 conversion returns
 * the converted span's float source, valid through write_end and until
 * the next stage call. Other stages return NULL. */
typedef const float *(*audio_stage_t)(audio_driver_state_t *audio_st, void *dst,
      size_t first, size_t n, const void *src);

/* What an upmix stage reads: the stereo, and whether the core's own
 * surround channels are merged over it */
typedef struct
{
   const void *in;
   bool        merge;
   bool        floating;
   unsigned    front_stride; /* PCM front pair spacing in samples */
} audio_stage_upmix_src_t;

#ifdef HAVE_THREADS
#ifdef HAVE_MENU
static const float audio_menu_silence_float[1024] = {0};
static const int16_t audio_menu_silence_int16[2048] = {0};
#endif
#endif

/* Original input borrowed by one nested stereo playback batch. */
struct audio_record_source
{
   const void *data;
   size_t frames;
   uint32_t layout;
   unsigned channels;
   bool floating;
   bool borrow_extras;
   bool borrow_fronts;
   /* Render-only canonical slot map. Zero denotes the standard layout paths. */
   uint8_t slots[AUDIO_PIPE_CANON_CHANNELS];
};

/**
 * audio_driver_sample_batch_float:
 *
 * Float counterpart of audio_driver_sample_batch(). Samples are interleaved
 * stereo float normalized to [-1.0, 1.0].
 *
 * @return Number of frames processed.
 **/
static size_t audio_driver_sample_batch_float(const float *data, size_t frames);
/* The multi-channel batch entries: a frame of the layout's channels,
 * folded to stereo and passed to the classic entry of the same sample
 * format. 0 for a layout not taken. */
static size_t audio_driver_sample_batch_multi_int16(const int16_t *data, size_t frames, unsigned channels, unsigned layout);
static size_t audio_driver_sample_batch_multi_float(const float *data, size_t frames, unsigned channels, unsigned layout);
#ifdef CORE_INSTANCE_HAVE_SHADOW
static void audio_driver_sample_shadow(int16_t left, int16_t right);
static size_t audio_driver_sample_batch_shadow(const int16_t *data,
      size_t frames);
static size_t audio_driver_sample_batch_multi_int16_shadow(
      const int16_t *data, size_t frames, unsigned channels, unsigned layout);
static size_t audio_driver_sample_batch_multi_float_shadow(
      const float *data, size_t frames, unsigned channels, unsigned layout);
static size_t audio_driver_sample_batch_float_shadow(const float *data,
      size_t frames);
#endif
#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define AUDIO_DRIVER_SAMPLE_CONSOLE_DECL(k) \
static void audio_driver_sample_console##k(int16_t left, int16_t right);
#define AUDIO_DRIVER_SAMPLE_BATCH_CONSOLE_DECL(k) \
static size_t audio_driver_sample_batch_console##k(const int16_t *data, \
      size_t frames);
#define AUDIO_DRIVER_SAMPLE_BATCH_MULTI_INT16_CONSOLE_DECL(k) \
static size_t audio_driver_sample_batch_multi_int16_console##k( \
      const int16_t *data, size_t frames, unsigned channels, unsigned layout);
#define AUDIO_DRIVER_SAMPLE_BATCH_MULTI_FLOAT_CONSOLE_DECL(k) \
static size_t audio_driver_sample_batch_multi_float_console##k( \
      const float *data, size_t frames, unsigned channels, unsigned layout);
#define AUDIO_DRIVER_SAMPLE_BATCH_FLOAT_CONSOLE_DECL(k) \
static size_t audio_driver_sample_batch_float_console##k(const float *data, \
      size_t frames);
CORE_INSTANCE_FOR_CONSOLES(AUDIO_DRIVER_SAMPLE_CONSOLE_DECL)
CORE_INSTANCE_FOR_CONSOLES(AUDIO_DRIVER_SAMPLE_BATCH_CONSOLE_DECL)
CORE_INSTANCE_FOR_CONSOLES(AUDIO_DRIVER_SAMPLE_BATCH_MULTI_INT16_CONSOLE_DECL)
CORE_INSTANCE_FOR_CONSOLES(AUDIO_DRIVER_SAMPLE_BATCH_MULTI_FLOAT_CONSOLE_DECL)
CORE_INSTANCE_FOR_CONSOLES(AUDIO_DRIVER_SAMPLE_BATCH_FLOAT_CONSOLE_DECL)
#endif

const retro_audio_sample_t audio_driver_sample_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(audio_driver_sample, audio_driver_sample_shadow);

const retro_audio_sample_batch_t audio_driver_sample_batch_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(audio_driver_sample_batch,
         audio_driver_sample_batch_shadow);

const retro_audio_sample_batch_multi_int16_t
audio_driver_sample_batch_multi_int16_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(audio_driver_sample_batch_multi_int16,
         audio_driver_sample_batch_multi_int16_shadow);

const retro_audio_sample_batch_multi_float_t
audio_driver_sample_batch_multi_float_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(audio_driver_sample_batch_multi_float,
         audio_driver_sample_batch_multi_float_shadow);

const retro_audio_sample_batch_float_t
audio_driver_sample_batch_float_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(audio_driver_sample_batch_float,
         audio_driver_sample_batch_float_shadow);

#ifdef HAVE_AUDIOMIXER
/* A sound's tag: its slot in the low bits, and above them a count of
 * the sounds the table has taken in, so a finish the mix reports for a
 * sound since replaced is told apart. Set as the sound is taken in,
 * before any voice plays it. */
#define AUDIO_MIXER_TAG_SLOT_BITS 5
#define AUDIO_MIXER_TAG_SLOT(tag) \
   ((tag) & ((1u << AUDIO_MIXER_TAG_SLOT_BITS) - 1))
#define AUDIO_MIXER_TAG_SEQ_MASK  ((1u << (31 - AUDIO_MIXER_TAG_SLOT_BITS)) - 1)
typedef char audio_mixer_tag_slot_fits[
   (AUDIO_MIXER_MAX_SYSTEM_STREAMS <= (1 << AUDIO_MIXER_TAG_SLOT_BITS)) ? 1 : -1];

/* The file each system slot was last asked to load. A slot that holds
 * a sound from the same file keeps it: a reload after a driver reinit
 * or a content load neither cuts a sound that is playing nor restarts
 * the menu music. A slot the mixer lost loads again. Main thread, as
 * the table's other writers are. */
static char audio_driver_system_sound_path
   [AUDIO_MIXER_MAX_SYSTEM_STREAMS - AUDIO_MIXER_MAX_STREAMS][PATH_MAX_LENGTH];
#endif

#ifdef HAVE_THREADS
enum audio_transport_action
{
   AUDIO_TRANSPORT_PREPARE,
   AUDIO_TRANSPORT_RELEASE,
   AUDIO_TRANSPORT_SUSPEND,
   AUDIO_TRANSPORT_RESUME
};

struct audio_transport_prepare
{
   unsigned rate;
   uint32_t search, control, cutoff;
   enum audio_transport_action action;
   bool result;
};

/* A change handed to the running consumer, and what it hands back. */
struct audio_transport_handover
{
   audio_pipeline_stretch_t *stage;        /* a prepare's, until installed */
   void *output;
   audio_pipeline_stretch_t *old_stage;    /* replaced or released */
   audio_pipeline_stretch_t *old_suspended;
   void *old_output;
   uint32_t control, cutoff;
   enum audio_transport_action action;
};

static struct audio_transport_handover audio_driver_transport_req;

/* A source format change handed to the running consumer: the stage the
 * transport needs in the new format, made here, and what the consumer
 * hands back. */
struct audio_format_handover
{
   audio_pipeline_stretch_t *stage;
   void *output;
   audio_pipeline_stretch_t *old_stage;
   void *old_output;
   bool floating;
   bool drop_transport;  /* the new format's stage could not be made */
};

static struct audio_format_handover audio_driver_format_req;
#endif

/* The resamplers for the new ratio go in; the old ones come back out
 * to be freed once the consumer no longer runs them. So does a larger
 * ring: the new one is made by the caller, and the old one handed back. */
struct audio_driver_rate_change
{
   double ratio;
   const retro_resampler_t *resampler;
   void *resampler_data;
   retro_resampler_int16_t res16;
#ifdef HAVE_THREADS
   retro_spsc_t ring;
#endif
   size_t pass_frames;
   float input;
   bool hq;
   bool swap;    /* false: the rate holds, only the ring and slice follow */
};

#ifdef HAVE_THREADS
/* The change handed to the consumer; the caller's again once
 * pipe_rate_seen has caught up with pipe_rate_seq. */
static struct audio_driver_rate_change audio_driver_rate_req;
#endif

#ifdef HAVE_MICROPHONE
/* How a flush's last stage reaches the outgoing ring */
enum mic_fill
{
   MIC_FILL_FLOAT = 0, /* float samples, narrowed */
   MIC_FILL_LEFT_FLOAT,
   MIC_FILL_LEFT_S16   /* the left of int16 stereo frames */
};
#endif

#ifdef HAVE_PYROWAVE

static void audio_driver_pyrowave_written(audio_driver_state_t *audio_st,
      ssize_t written, size_t frame_bytes)
{
   audio_presentation_position_t device;
   record_pyrowave_audio_clock_t *clock = audio_driver_pyrowave_output;
   const audio_driver_t *audio = audio_st->current_audio;
   if (!clock) return;
   if (written < 0 || !frame_bytes || (size_t)written % frame_bytes)
   { record_pyrowave_audio_clock_fail(clock); return; }
   if (!written) return;
   if (!audio->presentation_position
         || !audio->presentation_position(audio_st->context_audio_data, &device)
         || device.written < (uint64_t)written / frame_bytes
         || (uint64_t)written / frame_bytes > 0xffffffffU
         || !record_pyrowave_audio_clock_accepted(clock,
            device.written - (uint64_t)written / frame_bytes, (uint32_t)((size_t)written / frame_bytes)))
      record_pyrowave_audio_clock_fail(clock);
}
#endif

void audio_driver_request_presentation(bool enabled)
{
   if (audio_driver_presentation_request != enabled)
      audio_driver_presentation_changed = true;
   audio_driver_presentation_request = enabled;
}

bool audio_driver_presentation_requested(void)
{
   return audio_driver_presentation_request;
}

#ifdef HAVE_DSP_FILTER
static void audio_driver_dsp_reap(audio_driver_state_t *audio_st);
#endif

/* The mixer's stream table is held without a lock where compare-and-swap
 * is atomic; see audio_driver_mixer_hold(). */
#if defined(HAVE_THREADS) \
   && (defined(RETRO_ATOMIC_LOCK_FREE) || defined(RETRO_ATOMIC_BACKEND_PS2))
#define AUDIO_MIXER_TABLE_OWNERSHIP
#endif

#ifdef HAVE_THREADS

/* ---- the pipeline's stretch stage ---- */

/* Create while processing is stopped. The caller owns ring, metadata and the
 * aligned native output buffer for the lifetime of the stage. The output
 * buffer must not overlap ring storage. The producer
 * publishes whole native frames and preceding transport metadata. This stage
 * exclusively owns the ring tail and metadata retirement; do not read/skip
 * either queue elsewhere. Ordered cutoff metadata enables native filtering
 * after transport, in the existing output buffer. Dry inactive blocks retain
 * direct ring views. No SRC, device pacing or format conversion here. */
static audio_pipeline_stretch_t *(audio_pipeline_stretch_new)(unsigned rate,
      unsigned channels, bool is_float, uint32_t search_channels,
      retro_spsc_t *ring, audio_pipeline_layout_t *metadata,
      void *output, size_t output_frames);
static void audio_pipeline_stretch_free(audio_pipeline_stretch_t *state);
/* Consumer only. True guarantees no retained output/synthesis can run without
 * more source. Pending metadata must still be serviced before waiting.
 * False is conservative: call next() to determine whether progress is possible. */
static bool audio_pipeline_stretch_needs_input(const audio_pipeline_stretch_t *state);

/* Consumer only. One bounded processing step. Pending output is returned
 * before any new source/control is read. Input budget bounds new source work;
 * zero allows pending synthesis/exit to drain. Zero output budget is inert.
 * A successful step may consume input without producing output. Compare the
 * returned reset serial even on empty blocks, resetting downstream SRC when
 * it changes. Layout changes drain the old native tail with its old layout
 * before advancing the serial; explicit resets discard that tail instead.
 * Data stays valid until consume/discard/free. Do not write to a direct view. */
static bool audio_pipeline_stretch_next(audio_pipeline_stretch_t *state,
      size_t input_budget, size_t output_budget,
      struct audio_pipeline_stretch_block *block);

/* Acknowledge at most the last offered frame count. Partial acknowledgement
 * retains the rest without copying. Zero acknowledges nothing. */
static bool audio_pipeline_stretch_consume(audio_pipeline_stretch_t *state,
      size_t frames);

/* EOF, after all queued source has been consumed. Drain bounded native output
 * until complete, acknowledging each block as usual. No padding is appended.
 * Further source requires a discontinuity/reset. Zero output budget is inert. */
static bool audio_pipeline_stretch_finish(audio_pipeline_stretch_t *state,
      size_t output_budget, struct audio_pipeline_stretch_block *block,
      bool *complete);

/* Discontinuity: cancel retained output/history, discard exactly frames from
 * the source ring and advance reset_serial. Zero resets history without
 * dropping queued source. Oversized requests fail without changing anything.
 * The caller must also abandon/reset its downstream pending output and SRC. */
static bool audio_pipeline_stretch_discard(audio_pipeline_stretch_t *state,
      size_t frames);

/* The name in parentheses: a harness may hook the call with a function-like
 * macro and still reach this one. */
static audio_pipeline_stretch_t *(audio_pipeline_stretch_new)(unsigned rate,
      unsigned channels, bool is_float, uint32_t search_channels,
      retro_spsc_t *ring, audio_pipeline_layout_t *metadata,
      void *output, size_t output_frames)
{
   audio_pipeline_stretch_t *s;
   size_t sample = is_float ? sizeof(float) : sizeof(int16_t);
   if (!ring || !metadata || !output || !output_frames
         || !channels || channels > AUDIO_STRETCH_MAX_CHANNELS
         || (uintptr_t)output % sample || output_frames > SIZE_MAX / (channels * sample)
         || ring->capacity < channels * sample) return NULL;
   s = (audio_pipeline_stretch_t*)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   s->stream = audio_stretch_stream_new(rate, channels, is_float, search_channels);
   if (!s->stream || !audio_stretch_stream_bind(s->stream, output, output_frames))
   {
      audio_pipeline_stretch_free(s);
      return NULL;
   }
   s->ring          = ring;
   s->metadata      = metadata;
   s->output        = output;
   s->output_frames = output_frames;
   audio_speed_lpf_init(&s->lpf, rate, channels, is_float);
   s->frame_bytes   = channels * sample;
   s->sample_bytes  = sample;
   s->layout        = metadata->current_layout;
   s->seen_reset    = metadata->reset_serial;
   s->control       = 65536;
   return s;
}

static void audio_pipeline_stretch_free(audio_pipeline_stretch_t *s)
{
   if (s)
   {
      audio_stretch_stream_free(s->stream);
      free(s);
   }
}

static bool audio_pipeline_stretch_needs_input(const audio_pipeline_stretch_t *s)
{
   /* An event may be retired while its application waits for old output.
    * Keep running until the stream has seen that processing request. */
   return s && !s->direct_frames && !s->draining_layout
      && s->control    == s->metadata->current_control
      && s->cutoff     == s->metadata->current_cutoff
      && s->layout     == s->metadata->current_layout
      && s->seen_reset == s->metadata->reset_serial
      && audio_stretch_stream_needs_input(s->stream);
}

static void apstretch_offer(audio_pipeline_stretch_t *s,
      struct audio_pipeline_stretch_block *block, const void *data,
      size_t frames, size_t budget)
{
   if (frames > budget)
      frames = budget;
   if (frames && !s->direct_frames && !s->filtered)
   {
      if (!audio_speed_lpf_quiescent(&s->lpf))
         audio_speed_lpf_process(&s->lpf, (void*)data, frames);
      s->filtered      = frames;
   }
   /* A smaller retry budget must not expose an unfiltered suffix. */
   if (!s->direct_frames && s->filtered && frames > s->filtered)
      frames           = s->filtered;
   block->data         = frames ? data : NULL;
   block->frames       = s->offered = frames;
   block->passthrough  = frames && s->direct_frames && s->direct_source;
   block->layout       = s->layout;
   block->reset_serial = s->reset_serial;
}

static bool audio_pipeline_stretch_next(audio_pipeline_stretch_t *s,
      size_t input_budget, size_t output_budget,
      struct audio_pipeline_stretch_block *block)
{
   const void *data;
   size_t frames, bytes, limited, span, used = 0;
   uint32_t control;
   bool active;
   if (!block)
      return false;
   block->data         = NULL;
   block->frames       = block->input_used = 0;
   block->passthrough  = false;
   block->layout       = s ? s->layout : 0;
   block->reset_serial = s ? s->reset_serial : 0;
   if (!s)
      return false;
   if (!output_budget)
      return true;
   if (s->direct_frames)
   {
      apstretch_offer(s, block, s->direct, s->direct_frames, output_budget);
      return true;
   }
   data = audio_stretch_stream_peek(s->stream, &frames);
   if (frames)
   {
      apstretch_offer(s, block, data, frames, output_budget);
      return true;
   }
   if (s->draining_layout)
   {
      bool complete;
      if (!audio_stretch_stream_finish_limit(s->stream, &complete, output_budget))
         return false;
      if (!complete)
      {
         data = audio_stretch_stream_peek(s->stream, &frames);
         apstretch_offer(s, block, data, frames, output_budget);
         return true;
      }
      audio_stretch_stream_reset(s->stream);
      audio_speed_lpf_reset(&s->lpf);
      s->layout = s->metadata->current_layout;
      s->seen_reset = s->metadata->reset_serial;
      s->reset_serial++;
      s->draining_layout = false;
   }
   bytes = retro_spsc_peek_available(s->ring, &data, &span);
   if (bytes % s->frame_bytes) return false;
   frames = bytes / s->frame_bytes;
   if (frames > input_budget) frames = input_budget;
   /* The budget only reduces a count already bounded by the ring. */
   bytes = frames * s->frame_bytes;
   limited = audio_pipeline_layout_limit_transport(s->metadata,
         retro_atomic_load_relaxed_size(&s->ring->tail),
         bytes, s->ring->capacity);
   if (limited < bytes)
   {
      if (limited % s->frame_bytes) return false;
      frames = limited / s->frame_bytes;
      bytes  = limited;
   }
   if (s->layout != s->metadata->current_layout
         && s->seen_reset == s->metadata->reset_serial
         && !audio_stretch_stream_quiescent(s->stream))
   {
      bool complete;
      if (!audio_stretch_stream_finish_limit(s->stream, &complete, output_budget))
         return false;
      if (!complete)
      {
         s->draining_layout = true;
         data = audio_stretch_stream_peek(s->stream, &frames);
         apstretch_offer(s, block, data, frames, output_budget);
         return true;
      }
   }
   if (s->layout != s->metadata->current_layout
         || s->seen_reset != s->metadata->reset_serial)
   {
      audio_stretch_stream_reset(s->stream);
      audio_speed_lpf_reset(&s->lpf);
      s->layout = s->metadata->current_layout;
      s->seen_reset = s->metadata->reset_serial;
      s->reset_serial++;
   }
   if (s->cutoff != s->metadata->current_cutoff)
   {
      uint32_t cutoff = s->metadata->current_cutoff;
      /* A consumed source boundary can precede still-synthesizable output.
       * Render that prefix with its old cutoff before changing the filter. */
      if (!audio_stretch_stream_quiescent(s->stream))
      {
         size_t pending;
         const void *buffered;
         if (!audio_stretch_stream_push_limit(s->stream, NULL, 0, &used,
                  (double)(s->control & AUDIO_PIPELINE_TEMPO_MASK) / 65536.0,
                  (s->control & AUDIO_PIPELINE_STRETCH) != 0, output_budget))
            return false;
         buffered = audio_stretch_stream_peek(s->stream, &pending);
         if (pending)
         {
            apstretch_offer(s, block, buffered, pending, output_budget);
            return true;
         }
      }
      audio_speed_lpf_set(&s->lpf, cutoff != 0,
            cutoff ? cutoff : (s->cutoff ? s->cutoff : 20));
      s->cutoff = cutoff;
   }
   if (!frames)
      data = NULL;
   else
   {
      /* An incomplete or unaligned physical frame needs just one-frame
       * staging. The source remains owned by the ring until acknowledged. */
      if (span < s->frame_bytes || ((uintptr_t)data & (s->sample_bytes - 1)))
      {
         if (retro_spsc_peek(s->ring, &s->wrap, s->frame_bytes) != s->frame_bytes)
            return false;
         data = &s->wrap; frames = 1;
      }
      else if (span < bytes)
         frames = span / s->frame_bytes;
   }
   control    = s->metadata->current_control;
   s->control = control;
   active     = (control & AUDIO_PIPELINE_STRETCH) != 0;
   if (!active && audio_stretch_stream_quiescent(s->stream))
   {
      if (frames > output_budget)
         frames = output_budget;
      s->direct_source = true;
      if (frames && !audio_speed_lpf_quiescent(&s->lpf))
      {
         /* A fading filter needs owned output only through its ramp.
          * Leave the dry suffix in the ring for the next direct offer. */
         if (!s->lpf.wet_target)
         {
            size_t remaining = s->lpf.ramp_frames - s->lpf.wet_progress;
            if (frames > remaining)
               frames = remaining;
         }
         if (frames > s->output_frames)
            frames = s->output_frames;
         if (!audio_speed_lpf_process_into(&s->lpf, data, s->output, frames))
            return false;
         if (retro_spsc_skip(s->ring, frames * s->frame_bytes) != frames * s->frame_bytes)
            return false;
         block->input_used = frames;
         data              = s->output;
         s->direct_source  = false;
      }
      s->direct        = (const uint8_t*)data;
      s->direct_frames = frames;
   }
   else
   {
      if (!audio_stretch_stream_push_limit(s->stream, data, frames, &used,
               (double)(control & AUDIO_PIPELINE_TEMPO_MASK) / 65536.0,
               active, output_budget)) return false;
      if (used && retro_spsc_skip(s->ring, used * s->frame_bytes) != used * s->frame_bytes)
         return false;
      block->input_used = used;
      data = audio_stretch_stream_peek(s->stream, &frames);
   }
   apstretch_offer(s, block, data, frames, output_budget);
   return true;
}

static bool audio_pipeline_stretch_consume(audio_pipeline_stretch_t *s, size_t frames)
{
   if (!s || frames > s->offered)
      return false;
   if (frames)
   {
      if (s->direct_frames)
      {
         size_t bytes = frames * s->frame_bytes;
         if (s->direct_source && retro_spsc_skip(s->ring, bytes) != bytes)
            return false;
         s->direct        += bytes;
         s->direct_frames -= frames;
      }
      else
      {
         if (!audio_stretch_stream_consume(s->stream, frames))
            return false;
         s->filtered -= frames;
      }
      s->offered -= frames;
   }
   return true;
}

static bool audio_pipeline_stretch_finish(audio_pipeline_stretch_t *s,
      size_t output_budget, struct audio_pipeline_stretch_block *block,
      bool *complete)
{
   const void *data;
   size_t frames;
   if (complete)
      *complete = false;
   if (!block || !complete)
      return false;
   block->data         = NULL;
   block->frames       = block->input_used = 0;
   block->passthrough  = false;
   block->layout       = s ? s->layout : 0;
   block->reset_serial = s ? s->reset_serial : 0;
   if (!s || retro_spsc_read_avail(s->ring))
      return false;
   if (s->direct_frames)
   {
      if (output_budget)
         apstretch_offer(s, block, s->direct, s->direct_frames, output_budget);
   }
   else
   {
      if (!audio_stretch_stream_finish_limit(s->stream, complete, output_budget))
         return false;
      if (!output_budget) return true;
      data = audio_stretch_stream_peek(s->stream, &frames);
      apstretch_offer(s, block, data, frames, output_budget);
   }
   return true;
}

static bool audio_pipeline_stretch_discard(audio_pipeline_stretch_t *s, size_t frames)
{
   if (!s || frames > retro_spsc_read_avail(s->ring) / s->frame_bytes)
      return false;
   if (frames && retro_spsc_skip(s->ring, frames * s->frame_bytes) != frames * s->frame_bytes)
      return false;
   audio_stretch_stream_reset(s->stream);
   audio_speed_lpf_reset(&s->lpf);
   s->filtered        = 0;
   s->direct          = NULL;
   s->direct_frames   = 0;
   s->offered         = 0;
   s->draining_layout = false;
   s->reset_serial++;
   return true;
}

/* ---- end of the stretch stage ---- */

#define AUDIO_TRANSPORT_FOLLOW 1
#define AUDIO_TRANSPORT_LOWPASS 2
#define AUDIO_TRANSPORT_UPDATE 4
/* pipe_transport_mode */
#define AUDIO_TRANSPORT_NONE      0
#define AUDIO_TRANSPORT_RUNNING   1
#define AUDIO_TRANSPORT_SUSPENDED 2
static bool audio_driver_transport_update_runloop(audio_driver_state_t *audio_st);
static bool audio_driver_transport_recover(bool resume, uint32_t tempo);
static bool audio_driver_pipe_ff_waits(audio_driver_state_t *audio_st);
static bool audio_driver_pipeline_transport_publish(uint32_t tempo_q16,
      bool active, bool reset, uint32_t cutoff, bool engage_ahead);
static void audio_driver_rate_install(void);
static bool audio_driver_transport_install(audio_driver_state_t *audio_st);
static void audio_driver_transport_drop(audio_driver_state_t *audio_st);
static void audio_driver_format_install(audio_driver_state_t *audio_st);
static void audio_driver_format_drop(audio_driver_state_t *audio_st);
static void audio_driver_rate_drop(audio_driver_state_t *audio_st);
#ifdef HAVE_DSP_FILTER
static float audio_driver_input_rate(const audio_driver_state_t *audio_st);
#endif
#endif

/* ---- the binaural render ---- */

/* layout is one audio_layout_supported() accepts; stereo is rendered
 * too (fronts at +/-30 degrees, a mild crossfeed). */
static bool audio_binaural_init(audio_binaural_t *b, uint32_t layout, unsigned rate);

#define PI_F 3.14159265358979f

/* A speaker's direction and how the head treats it. Azimuth in
 * degrees, 0 ahead, positive to the right; the far-ear level and
 * low-pass corner by how far round it is; the rear low-pass for
 * everything behind the ears. */
static void speaker_at(audio_binaural_speaker_t *s, int slot, float azimuth_deg,
      bool behind, unsigned rate)
{
   float az     = azimuth_deg * PI_F / 180.0f;
   float sa     = sinf(az);                  /* -1 left .. +1 right */
   /* Woodworth's head: the far ear's extra path is r * (a + sin a) for
    * a head of radius r, about 8.75 cm; at the side that is about
    * 0.65 ms. Whole samples at the rate. */
   float itd_s  = 0.0875f * (fabsf(az) + fabsf(sa)) / 343.0f;
   int   itd    = (int)(itd_s * (float)rate + 0.5f);
   /* Far-ear level: down to -6 dB at the side. Far-ear low-pass:
    * from open ahead down to about 2 kHz at the side. */
   float far_g  = 1.0f - 0.5f * fabsf(sa);
   float far_hz = 12000.0f - 10000.0f * fabsf(sa);
   float far_lp = 1.0f - expf(-2.0f * PI_F * far_hz / (float)rate);
   float rear_lp = behind ? 1.0f - expf(-2.0f * PI_F * 6000.0f / (float)rate) : 1.0f;

   if (itd > AUDIO_BINAURAL_MAX_DELAY - 1)
      itd = AUDIO_BINAURAL_MAX_DELAY - 1;
   s->slot = slot;
   s->lp_state_l = s->lp_state_r = 0.0f;
   if (sa < 0.0f)   /* on the left: left ear near */
   {
      s->gain_l = 1.0f;       s->gain_r = far_g;
      s->delay_l = 0;         s->delay_r = itd;
      s->lp_l = rear_lp;      s->lp_r = far_lp < rear_lp ? far_lp : rear_lp;
   }
   else if (sa > 0.0f)
   {
      s->gain_r = 1.0f;       s->gain_l = far_g;
      s->delay_r = 0;         s->delay_l = itd;
      s->lp_r = rear_lp;      s->lp_l = far_lp < rear_lp ? far_lp : rear_lp;
   }
   else                       /* ahead or behind on the midline */
   {
      s->gain_l = s->gain_r = 0.70710678f;   /* -3 dB each: the sum is unity power */
      s->delay_l = s->delay_r = 0;
      s->lp_l = s->lp_r = rear_lp;
   }
}

static bool audio_binaural_init(audio_binaural_t *b, uint32_t layout, unsigned rate)
{
   audio_upmix_t slots;
   memset(b, 0, sizeof(*b));
   if (!audio_layout_supported(layout))
      return false;
   if (!rate)
      rate = 48000;
   /* The slot of each position, from the upmix's layout logic. */
   audio_upmix_init(&slots, layout, rate);
   b->layout   = layout;
   b->channels = slots.channels;
   /* Directions: ITU-R BS.775 for the fronts and rears; sides at 90. */
   if (slots.fl  >= 0) speaker_at(&b->speakers[b->nspeakers++], slots.fl,  -30.0f, false, rate);
   if (slots.fr  >= 0) speaker_at(&b->speakers[b->nspeakers++], slots.fr,   30.0f, false, rate);
   if (slots.fc  >= 0) speaker_at(&b->speakers[b->nspeakers++], slots.fc,    0.0f, false, rate);
   if (slots.lfe >= 0)
   {
      /* The LFE has no direction and no shadow: both ears, no filter. */
      audio_binaural_speaker_t *s = &b->speakers[b->nspeakers++];
      speaker_at(s, slots.lfe, 0.0f, false, rate);
      s->lp_l = s->lp_r = 1.0f;
   }
   if (slots.bl  >= 0) speaker_at(&b->speakers[b->nspeakers++], slots.bl, -110.0f, true,  rate);
   if (slots.br  >= 0) speaker_at(&b->speakers[b->nspeakers++], slots.br,  110.0f, true,  rate);
   if (slots.sl  >= 0) speaker_at(&b->speakers[b->nspeakers++], slots.sl,  -90.0f, true,  rate);
   if (slots.sr  >= 0) speaker_at(&b->speakers[b->nspeakers++], slots.sr,   90.0f, true,  rate);
   /* Each ear hears its near front speaker at unity and the far one
    * at its shadowed level, so a source in the middle of the stereo
    * would arrive louder than it left; the whole render is scaled so
    * that it does not. */
   b->gain = 1.0f / (1.0f + b->speakers[0].gain_r);
   return true;
}

static INLINE void audio_binaural_render_frame(audio_binaural_t *b, float *out)
{
   unsigned k, at = b->at;
   float l = 0.0f, r = 0.0f;
   for (k = 0; k < b->nspeakers; k++)
   {
      audio_binaural_speaker_t *s = &b->speakers[k];
      const float *line = b->delay[s->slot];
      float xl = line[(at + AUDIO_BINAURAL_MAX_DELAY - s->delay_l) & (AUDIO_BINAURAL_MAX_DELAY - 1)];
      float xr = line[(at + AUDIO_BINAURAL_MAX_DELAY - s->delay_r) & (AUDIO_BINAURAL_MAX_DELAY - 1)];
      s->lp_state_l += s->lp_l * (xl - s->lp_state_l);
      s->lp_state_r += s->lp_r * (xr - s->lp_state_r);
      l += s->gain_l * s->lp_state_l;
      r += s->gain_r * s->lp_state_r;
   }
   out[0]     = l * b->gain;
   out[1] = r * b->gain;
   b->at = (at + 1) & (AUDIO_BINAURAL_MAX_DELAY - 1);
}

/* ---- end of the binaural render ---- */

/* Used only here: declared static ahead of their uses. */
/**
 * audio_driver_core_silenced:
 *
 * True between the pause tail and the resume ramp, while the frontend has
 * deliberately ended the core's audio. Lets a caller that would ramp out for
 * its own reasons - a state load - leave an already-down stream alone rather
 * than bring it back up on the way out.
 **/
static bool audio_driver_core_silenced(void);
static void audio_driver_callback_park_notify(void);
#ifdef HAVE_THREADS
/* Main producer thread, without worker locks held. Prepare on an empty source
 * ring with no pending device output; replacement starts a new DSP epoch.
 * Prepared sessions are consumed by the audio callback. The caller supplies
 * source-ordered controls; normal callbacks do not declare EOF.
 * Failure preserves an existing session. Release explicitly cancels retained
 * output/history. Both transactions park and restore the real wrapper.
 * Empty-ring format renegotiation rebuilds the session; allocation failure
 * releases it while preserving the new native ring format. */
static bool audio_driver_pipeline_transport_prepare(unsigned rate, uint32_t search_channels);
/* Prepare and seed current runloop tempo/cutoff in one parked transaction.
 * Empty source/no pending device output required. Failure preserves the old
 * transport and metadata; unsupported speed is rejected before allocation.
 * Explicit startup API: does not register an automatic update caller. */
static bool audio_driver_pipeline_transport_prepare_runloop(unsigned rate,
      uint32_t search_channels, bool lowpass);
/* Opt in to producer updates before the first publish of each frame.
 * Unsupported speed cancels retained DSP/device output and returns to the
 * legacy pipeline while retaining transport storage. Supported speed resumes
 * after queued source and pending device output drain; no forced source drop
 * or allocation on recovery. Metadata pressure drops that publish and retries
 * at the next one. Same preparation preconditions. */
static bool audio_driver_pipeline_transport_start_runloop(unsigned rate,
      uint32_t search_channels, bool lowpass);
/* Main source producer only, before publishing the affected audio. Tempo is
 * source frames/output frame in Q16, 0.25..32 when active (ignored when inactive).
 * cutoff is core-rate Hz, or zero to disable filtering. Preserve the current
 * source layout; publish layout changes before this call at the same boundary.
 * A missing session, invalid tempo or full queue returns false without changing
 * the request. Retry before publishing affected audio. No mode activation. */
static bool audio_driver_pipeline_transport_request(uint32_t tempo_q16,
      bool active, bool reset, uint32_t cutoff);
/* Same transaction, with optional speed-linked low-pass coloration.
 * The cutoff uses the prepared core rate and requested Q16 speed; unity
 * and slow motion are dry. Filtering is independent of active (WSOLA).
 * On failure retry before publishing source. */
static bool audio_driver_pipeline_transport_request_speed(uint32_t tempo_q16,
      bool active, bool reset, bool lowpass);
/* Consumer thread, or main thread with the wrapper parked; no worker locks
 * held. Cancel owned transport/device output and reset DSP history, skipping
 * exactly frames of queued native source. Zero preserves queued source.
 * Invalid/oversized requests leave state untouched. Notify the producer when
 * source space is released. This does not acknowledge a device underrun. */
static bool audio_driver_pipeline_transport_discard(size_t frames);
#endif
/**
 * audio_driver_state_lock:
 * audio_driver_state_unlock:
 *
 * Brackets a pass over the DSP filter, the record tap and the device;
 * a mutex only where the atomics have no pointer operations. Cheap and
 * safe to call before the audio driver is up.
 **/
static void audio_driver_state_lock(void);
static void audio_driver_state_unlock(void);
#ifdef HAVE_AUDIOMIXER
/* Main thread, once a frame: settles the plays the mix has finished. */
static void audio_driver_mixer_reap(void);
#endif

/* Largest number of int16 samples handed to audio_driver_flush() in one
 * call. The batch callback slices anything bigger into pieces of this
 * many samples, and the single-sample accumulator is the same size, so
 * both core callback styles reach the resampler in the same unit. */
#define AUDIO_CHUNK_SIZE_NONBLOCKING   2048

/* Core audio goes to the device only while the driver is both up and
 * started: a driver that was stopped - the audio toggle, a window
 * size/move, CoreAudio's interruption - drains nothing, and a blocking
 * write to it would never return. The threaded commit already lets go
 * on a stopped driver; these gates do the same on the direct path. */
#define AUDIO_FLAGS_OUTPUT_UP          (AUDIO_FLAG_ACTIVE | AUDIO_FLAG_STARTED)
#define AUDIO_OUTPUT_DOWN(f)           (((f) & AUDIO_FLAGS_OUTPUT_UP) != AUDIO_FLAGS_OUTPUT_UP)

/* Capacity of the single-sample accumulator (audio_driver_state_t::
 * sample_accum) in int16 samples. Equal to the batch slice size: a core
 * emitting more than this per retro_run() gets its audio flushed in
 * slices exactly as a batch core delivering the same count would. */
#define AUDIO_SAMPLE_ACCUM_INT16S      AUDIO_CHUNK_SIZE_NONBLOCKING

/* Threaded pipeline: the consumer pulls at most this many int16 samples
 * out of pipe_ring per pass (one batch slice), and the producer stages
 * at most this many when it has to convert a float batch first. */
#define AUDIO_PIPE_SLICE_INT16S        AUDIO_CHUNK_SIZE_NONBLOCKING

/* Multichannel fold staging (audio_driver_state_t::multi_fold), in
 * frames. Every multichannel entry slices its batch to at most this
 * many frames before folding, so the region is sized once at init and
 * the fold never grows it on the batch callback. Shared by the float
 * and int16 paths; sized for float, the larger. */
#define AUDIO_MULTI_FOLD_FRAMES        (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1)

/* One recorder slice with every supported speaker position populated. */
#define AUDIO_RECORD_REMAP_INT16S      ((AUDIO_CHUNK_SIZE_NONBLOCKING >> 1) \
                                        * AUDIO_PIPE_CANON_CHANNELS)

/* pipe_ring capacity in video frames of core audio. The ring is only
 * the hand-off between the frame-end publish and the device-paced
 * consumer: the consumer takes what each device period needs and no
 * more, so the ring holds about one frame in steady state and rate
 * control steers the device, exactly as the inline path does. Three
 * frames is slack for the producer's burst and the consumer's period
 * to slip past each other, not latency. */
#define AUDIO_PIPE_RING_FRAMES         3
/* Publishes a pipe without rate control may add to its target after
 * underruns: see audio_driver_pipe_late_grow() */
#define AUDIO_PIPE_LATE_SLACK_MAX      2

/* Longest the producer waits for ring space before dropping, in
 * microseconds. With audio_sync on this wait is the frontend's audio
 * throttle, the same thing a blocking driver write was; the cap only
 * exists so a device that stops draining cannot hang the frontend. */
#ifndef AUDIO_PIPE_WAIT_MAX_US
#define AUDIO_PIPE_WAIT_MAX_US         1000000
#endif
/* The producer's own bound is derived from the ring rather than flat:
 * this many of its playing times, floored so a tiny ring still leaves
 * a usable wait. See audio_driver_pipe_wait_us(). */
#define AUDIO_PIPE_WAIT_FILLS          4
#define AUDIO_PIPE_WAIT_MIN_US         20000

/* The policy floor on the latency setting, in milliseconds, applied
 * once here before any driver sees it. The setting's range starts at
 * zero, and zero reached the drivers: some floored it themselves, each
 * at its own value, one refused to open, one fell back to a fixed
 * fifo. A driver keeps only a floor of its hardware's own.
 *
 * Eight is the default and was for a long time the only value. It is a
 * setting now - audio_latency_floor - because the reasoning above is
 * about drivers mishandling zero rather than about hardware, and an
 * exclusive-mode driver that negotiates its period with the device can
 * go below it where the device allows. Never below one: zero is the
 * value that caused the trouble this floor exists for. */
#define AUDIO_LATENCY_MIN_MS           1

/* Region spacing inside the two scratch arenas, in elements: 64 bytes
 * for either type. Every region starts on a 64-byte boundary for the
 * SIMD conversion and resampler paths, and one extra 64-byte pad sits
 * between regions so consecutive regions are never a multiple of 4 KiB
 * apart. The buffer sizes are all 4096 * n, so without the pad the
 * resampler's input and output, or the s16 path's source and scratch,
 * would share their low 12 address bits and stall on load/store
 * aliasing. */
#define AUDIO_ARENA_ALIGN_INT16        32
#define AUDIO_ARENA_ALIGN_FLOAT        16

/* Advance an arena cursor past a region of n elements: round up to the
 * alignment, then leave one alignment unit of padding. */
#define AUDIO_ARENA_NEXT(cur, n, align) \
   ((((cur) + (n) + (align) - 1) / (align)) * (align) + (align))

#define AUDIO_MAX_RATIO                16
#define AUDIO_MIN_RATIO                0.0625

/* Frames over which the tail's join to what was playing is eased in. */
#define AUDIO_PAUSE_TAIL_JOIN_FRAMES   128

/* Output frames dropped after the pause tail, to swallow whatever the
 * resampler was still holding. */
#define AUDIO_PAUSE_MUTE_FRAMES        512

/* Fastforward timing calculations running average samples. Helps with
 * a consistent pitch when fast-forwarding. */
#define AUDIO_FF_EXP_AVG_SAMPLES       16

/* Assumed content fps when av_info.timing.fps is unset or implausible
 * (cold start before core load, etc.). Used only to bootstrap the DRC
 * threshold; once a core is loaded and SET_SYSTEM_AV_INFO has fired,
 * audio_driver_update_drc_threshold uses the actual fps. */
#define AUDIO_DRC_FALLBACK_FPS         60.0

/* Floor on the DRC threshold (int16 stereo samples). Guards against
 * pathological input rates or fps values resulting in a near-zero
 * threshold that would fire on every call. ~10 ms at 48 kHz stereo. */
#define AUDIO_DRC_MIN_THRESHOLD_INT16S 1024

#define MENU_SOUND_FORMATS "ogg|mod|xm|s3m|mp3|flac|wav"

 /* Converts decibels to voltage gain. Returns voltage gain value. */
#define DB_TO_GAIN(db) (powf(10.0f, (db) / 20.0f))
/* The s16 mixer pipeline takes Q16.16 gains so that it needs no float
 * of its own. The frontend still keeps its gains as floats, so the
 * conversion happens here, at the boundary. */
#define GAIN_TO_Q16(g) ((int32_t)((g) * 65536.0f + 0.5f))

static void audio_driver_clamp_init_simd(void)
{
#ifdef AUDIO_CLAMP_FEATURE
   audio_clamp_simd_enabled = (cpu_features_get() & AUDIO_CLAMP_FEATURE) != 0;
#endif
}

void audio_driver_list_remove(const audio_driver_t *drv)
{
   size_t i, j;
   for (i = j = 0; audio_drivers[i]; i++)
      if (audio_drivers[i] != drv)
         audio_drivers[j++] = audio_drivers[i];
   audio_drivers[j] = NULL;
}

/* The setting's values, in menu order: what each opens. */
uint32_t audio_driver_layout_of_setting(unsigned value)
{
   switch (value)
   {
      case 1:  return AUDIO_LAYOUT_QUAD;
      case 2:  return AUDIO_LAYOUT_5POINT1;
      case 3:  return AUDIO_LAYOUT_5POINT1_SURROUND;
      case 4:  return AUDIO_LAYOUT_7POINT1;
      default: break;
   }
   return AUDIO_LAYOUT_STEREO;
}

uint32_t audio_driver_requested_layout(void)
{
   settings_t *settings = config_get_ptr();
   return audio_driver_layout_of_setting(
         settings ? settings->uints.audio_output_layout : 0);
}

static INLINE size_t audio_driver_dev_frame_bytes(const audio_driver_state_t *audio_st)
{
   unsigned ch = audio_st->out_channels ? audio_st->out_channels : 2;
   return ch * ((AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_USE_FLOAT)
         ? sizeof(float) : sizeof(int16_t));
}

/**************************************/

audio_driver_state_t *audio_state_get_ptr(void)
{
   return &audio_driver_st;
}

/**
 * config_get_audio_driver_options:
 *
 * Get an enumerated list of all audio driver names, separated by '|'.
 *
 * Returns: string listing of all audio driver names, separated by '|'.
 **/
const char *config_get_audio_driver_options(void)
{
   return char_list_new_special(STRING_LIST_AUDIO_DRIVERS, NULL);
}

#ifdef HAVE_TRANSLATE
/* TODO/FIXME - Doesn't currently work.  Fix this. */
bool audio_driver_is_ai_service_speech_running(void)
{
#ifdef HAVE_AUDIOMIXER
   enum audio_mixer_state res = audio_driver_mixer_get_stream_state(10);
   if (!((res == AUDIO_STREAM_STATE_NONE) || (res == AUDIO_STREAM_STATE_STOPPED)))
      return true;
#endif
   return false;
}
#endif

/* The driver whose device_list_new to call. The devices listed are the
 * ones the Device setting will be applied to, and that is the
 * configured driver: when it is the one running, ask it, through the
 * wrapper if the threaded pipeline is on; when the user has picked a
 * different driver in the menu and nothing has reinitialised yet, ask
 * the configured driver with no context, which enumeration allows.
 * Asking the running driver in that case listed the old driver's
 * devices under the new driver's name until the next restart. */
static const audio_driver_t *audio_driver_enumeration_driver(
      audio_driver_state_t *audio_st, void **ctx)
{
   settings_t *settings        = config_get_ptr();
   const audio_driver_t *audio = audio_st->current_audio;
   const char *running_ident   = audio ? audio->ident : NULL;
   *ctx                        = audio_st->context_audio_data;
#ifdef HAVE_THREADS
   if (audio && string_is_equal(audio->ident, "audio-thread"))
   {
      const audio_driver_t *inner =
         audio_thread_wrapped_driver(audio_st->context_audio_data);
      if (inner)
         running_ident = inner->ident; /* the wrapper forwards, context intact */
      else
      {
         /* Wrapper selected but never started: no inner driver to ask.
          * Fall through to the configured one with no context. */
         audio         = NULL;
         running_ident = NULL;
      }
   }
#endif
   if (     audio
         && running_ident
         && !string_is_equal(running_ident, settings->arrays.audio_driver))
      audio = NULL;
   if (!audio)
   {
      int i = (int)driver_find_index("audio_driver",
            settings->arrays.audio_driver);
      if (i >= 0)
         audio = (const audio_driver_t*)audio_drivers[i];
      *ctx  = NULL;
   }
   return audio;
}

static bool audio_driver_free_devices_list(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   const audio_driver_t *audio    = audio_st->devices_list_driver;
   if (!audio_st->devices_list)
      return false;
   /* Released by the driver that built it. The context it was built
    * with may be gone by now; every driver's free takes the list alone
    * and tolerates a NULL context. */
   if (audio && audio->device_list_free)
      audio->device_list_free(NULL, audio_st->devices_list);
   else
      audio_device_list_free(audio_st->devices_list);
   audio_st->devices_list        = NULL;
   audio_st->devices_list_driver = NULL;
   return true;
}

void audio_driver_refresh_devices_list(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   void *ctx                      = NULL;
   const audio_driver_t *audio;
   audio_driver_free_devices_list();
   audio = audio_driver_enumeration_driver(audio_st, &ctx);
   if (audio && audio->device_list_new)
   {
      audio_st->devices_list = (struct audio_device_list*)
         audio->device_list_new(ctx);
      audio_st->devices_list_driver = audio;
#ifdef HAVE_THREADS
      /* Built through the wrapper: the wrapped driver allocated it,
       * and is the one to free it - the wrapper's own free needs the
       * context to find that driver, which the free below does not
       * carry. */
      if (string_is_equal(audio->ident, "audio-thread"))
      {
         const audio_driver_t *inner = audio_thread_wrapped_driver(ctx);
         if (inner)
            audio_st->devices_list_driver = inner;
      }
#endif
   }
}

#ifdef DEBUG
static void audio_driver_report_audio_buffer_statistics(void)
{
   audio_statistics_t audio_stats;
   audio_stats.samples                   = 0;
   audio_stats.average_buffer_saturation = 0.0f;
   audio_stats.std_deviation_percentage  = 0.0f;
   audio_stats.close_to_underrun         = 0.0f;
   audio_stats.close_to_blocking         = 0.0f;

   if (!audio_compute_buffer_statistics(&audio_stats))
      return;

   RARCH_LOG("[Audio] Average audio buffer saturation: %.2f %%,"
         " standard deviation (percentage points): %.2f %%.\n"
         "[Audio] Amount of time spent close to underrun: %.2f %%."
         " Close to blocking: %.2f %%.\n",
         audio_stats.average_buffer_saturation,
         audio_stats.std_deviation_percentage,
         audio_stats.close_to_underrun,
         audio_stats.close_to_blocking);
}
#endif

static void audio_driver_deinit_resampler(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   if (audio_st->resampler && audio_st->resampler_data)
      audio_st->resampler->free(audio_st->resampler_data);
   if (audio_st->resampler_data_int16 && audio_st->resampler_int16_free)
      audio_st->resampler_int16_free(audio_st->resampler_data_int16);
   audio_st->resampler          = NULL;
   audio_st->resampler_data     = NULL;
   audio_st->resampler_data_int16 = NULL;
   audio_st->resampler_int16_process = NULL;
   audio_st->resampler_int16_free    = NULL;
   audio_st->resampler_int16_reset   = NULL;
   audio_st->resampler_int16_sibling = NULL;
   audio_st->resampler_ident[0] = '\0';
   audio_st->resampler_quality  = RESAMPLER_QUALITY_DONTCARE;
   audio_st->resampler_hq       = false;
}

static bool audio_driver_resampler_realloc(audio_driver_state_t *audio_st,
      bool hq_oversampling)
{
   bool initialized = retro_resampler_realloc_hq(&audio_st->resampler_data,
         &audio_st->resampler, audio_st->resampler_ident,
         audio_st->resampler_quality, audio_st->src_ratio_orig, hq_oversampling);
   audio_st->resampler_hq = initialized && hq_oversampling
      && audio_st->src_ratio_orig >= 2.0
      && audio_st->resampler
      && (audio_st->resampler->caps & RESAMPLER_CAP_HQ_OVERSAMPLE);
   return initialized;
}

size_t audio_driver_get_underruns(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   if (     audio_st->current_audio && audio_st->current_audio->underruns
         && audio_st->context_audio_data
         && retro_atomic_load_acquire_int(&audio_st->underruns_based))
   {
      /* The count, then what it is counted from: a stream that starts
       * over between the two reads as nothing counted yet. */
      size_t count = audio_st->current_audio->underruns(
            audio_st->context_audio_data);
      size_t base  = audio_st->underruns_base;
      if (count > base)
         return count - base;
   }
   return 0;
}

enum audio_thread_grant audio_driver_get_thread_grant(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   if (     audio_st->current_audio && audio_st->current_audio->thread_grant
         && audio_st->context_audio_data)
      return audio_st->current_audio->thread_grant(
            audio_st->context_audio_data);
   return AUDIO_THREAD_GRANT_NONE;
}

/* ---- the discrete extras ------------------------------------------ */

static void audio_driver_extra_free(audio_driver_state_t *audio_st)
{
   unsigned i;
   for (i = 0; i < audio_st->extra.nres; i++)
   {
      if (!audio_st->extra.res[i])
         continue;
      if (audio_st->extra.res_int16)
      {
         if (audio_st->resampler_int16_free)
            audio_st->resampler_int16_free(audio_st->extra.res[i]);
      }
      else if (audio_st->extra.res_drv)
         audio_st->extra.res_drv->free(audio_st->extra.res[i]);
      audio_st->extra.res[i] = NULL;
   }
   free(audio_st->extra.in_f);
   free(audio_st->extra.in_i);
   free(audio_st->extra.pair_in);
   free(audio_st->extra.pair_out);
   free(audio_st->extra.pair_in_i);
   free(audio_st->extra.pair_out_i);
   free(audio_st->extra.out_f);
   free(audio_st->extra.out_i);
   memset(&audio_st->extra, 0, sizeof(audio_st->extra));
}

/* An int16 resampler instance of the kind the front pair uses, over the
 * front pair's tables where the backend shares them. */
static void *audio_driver_int16_resampler_new(audio_driver_state_t *audio_st)
{
   retro_resampler_int16_t rs;
   if (audio_st->resampler_int16_sibling && audio_st->resampler_data_int16)
      return audio_st->resampler_int16_sibling(audio_st->resampler_data_int16);
   retro_resampler_int16_new(&rs,
         (audio_st->resampler && audio_st->resampler->short_ident)
               ? audio_st->resampler->short_ident : NULL,
         audio_st->resampler_quality, audio_st->src_ratio_orig,
         audio_st->resampler_hq);
   return rs.data;
}

#ifdef __SSE2__
static INLINE bool audio_driver_can_narrow_surround(const audio_driver_state_t *st);
#endif

/* Room for a batch of extras: the buffers, and resampler instances of
 * the kind the front pair's path uses. The instances are remade when
 * the kind changes. */
static bool audio_driver_extra_prepare_input(audio_driver_state_t *audio_st,
      unsigned channels, uint32_t positions, size_t frames, bool is_float,
      bool int16_path, bool synchronous)
{
   unsigned nres = (channels + 1) / 2, i;
   /* Wider integer inputs are widened while gathering each float pair. */
   bool need_float_input = is_float || (!int16_path && channels == 2);
   bool need_pcm_input = !is_float || int16_path;
   bool need_pcm;
   size_t cap_out = frames * 4 + 1024;
   size_t front_cap = int16_path
      ? audio_st->output_samples_int16_length / (2 * sizeof(int16_t))
      : audio_st->output_samples_buf_length / (2 * sizeof(float));
   /* The front pair's ratio bound must also fit every extra pair. */
   if (cap_out < front_cap)
      cap_out = front_cap;
   if (!channels || channels != audio_st->extra.channels || positions != audio_st->extra.positions
         || int16_path != audio_st->extra.res_int16 || nres != audio_st->extra.nres)
   {
      audio_driver_extra_free(audio_st);
      if (!channels || channels > 2 * ARRAY_SIZE(audio_st->extra.res))
         return false;
      audio_st->extra.channels  = channels;
      audio_st->extra.positions = positions;
      audio_st->extra.nres      = nres;
      audio_st->extra.res_int16 = int16_path;
      for (i = 0; i < nres; i++)
      {
         if (int16_path)
            audio_st->extra.res[i] = audio_driver_int16_resampler_new(audio_st);
         else if (audio_st->resampler && audio_st->resampler->sibling
               && audio_st->resampler_data)
         {
            audio_st->extra.res[i]  = audio_st->resampler->sibling(
                  audio_st->resampler_data);
            audio_st->extra.res_drv = audio_st->resampler;
         }
         else
         {
            const retro_resampler_t *drv = NULL;
            retro_resampler_realloc_hq(&audio_st->extra.res[i], &drv,
                  audio_st->resampler_ident, audio_st->resampler_quality,
                  audio_st->src_ratio_orig, audio_st->resampler_hq);
            audio_st->extra.res_drv = drv;
         }
         if (!audio_st->extra.res[i])
         {
            audio_driver_extra_free(audio_st);
            return false;
         }
      }
   }
   /* Direct narrowing writes into the device stage without PCM scratch. */
   /* Headphones narrow only the final stereo mix, even on a PCM device. */
   need_pcm = int16_path || (!(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_USE_FLOAT)
         && !(audio_st->virtualize && audio_st->out_channels <= 2));
#ifdef __SSE2__
   if (!int16_path && need_pcm && audio_driver_can_narrow_surround(audio_st))
      need_pcm = false;
#endif
   /* Synchronous input gathers straight into stereo SRC buffers and
    * packs into idle output on bypass. Bulk float-to-PCM conversion
    * still needs separate storage for both formats. */
   if (synchronous && !(is_float && int16_path))
   {
      need_float_input = channels == 2 && !int16_path && !need_pcm;
      need_pcm_input   = channels == 2 && int16_path;
   }
   if (frames > audio_st->extra.cap_in)
   {
      size_t width = channels > 2 ? channels : 2;
      if (frames > ((size_t)-1 - 1024) / 4
            || frames > (size_t)-1 / width / sizeof(float)
            || cap_out > (size_t)-1 / width / sizeof(float))
      {
         audio_driver_extra_free(audio_st);
         return false;
      }
      free(audio_st->extra.in_f);
      free(audio_st->extra.in_i);
      free(audio_st->extra.pair_in);
      free(audio_st->extra.pair_in_i);
      audio_st->extra.in_f = NULL;
      audio_st->extra.in_i = NULL;
      audio_st->extra.pair_in = NULL;
      if (channels != 2 && int16_path)
         audio_st->extra.pair_in_i = (int16_t*)malloc(frames * 2 * sizeof(int16_t));
      audio_st->extra.cap_in = frames;
   }
   /* A source format change can require conversion without resizing or
    * resetting the resamplers. Keep both inputs once that happens. */
   if (need_float_input && !audio_st->extra.in_f && audio_st->extra.cap_in)
      audio_st->extra.in_f = (float*)malloc(audio_st->extra.cap_in * channels * sizeof(float));
   if (need_pcm_input && !audio_st->extra.in_i && audio_st->extra.cap_in)
      audio_st->extra.in_i = (int16_t*)malloc(audio_st->extra.cap_in * channels * sizeof(int16_t));
   if (cap_out > audio_st->extra.cap_out)
   {
      size_t width = channels > 2 ? channels : 2;
      if (cap_out > (size_t)-1 / width / sizeof(float))
      {
         audio_driver_extra_free(audio_st);
         return false;
      }
      free(audio_st->extra.pair_out);
      free(audio_st->extra.pair_out_i);
      free(audio_st->extra.out_f);
      free(audio_st->extra.out_i);
      /* A lone extra uses stereo output capacity and compacts in place. */
      if (channels > 2)
      {
         if (int16_path)
            audio_st->extra.pair_out_i = (int16_t*)malloc(cap_out * 2 * sizeof(int16_t));
         else
            audio_st->extra.pair_out = (float*)malloc(cap_out * 2 * sizeof(float));
      }
      audio_st->extra.out_f = int16_path ? NULL
            : (float*)malloc(cap_out * width * sizeof(float));
      audio_st->extra.out_i = NULL;
      audio_st->extra.cap_out    = cap_out;
   }
   if (need_pcm && !audio_st->extra.out_i)
      audio_st->extra.out_i = (int16_t*)malloc(audio_st->extra.cap_out *
            (int16_path && channels == 1 ? 2 : channels) * sizeof(int16_t));
   /* PCM output is idle until all float pairs have been resampled.
    * Even one channel at cap_out >= 4 * cap_in fits a stereo float pair.
    * Recheck after output growth, which can discard the PCM allocation. */
   if (!int16_path && channels != 2 && !audio_st->extra.out_i &&
         !audio_st->extra.pair_in && audio_st->extra.cap_in)
      audio_st->extra.pair_in = (float*)malloc(audio_st->extra.cap_in * 2 * sizeof(float));
   if ((need_float_input && !audio_st->extra.in_f)
         || (need_pcm_input && !audio_st->extra.in_i)
         || (!int16_path && !audio_st->extra.out_f)
         || (need_pcm && !audio_st->extra.out_i)
         || (channels != 2 && (int16_path
            ? (!audio_st->extra.pair_in_i || (channels > 2 && !audio_st->extra.pair_out_i))
            : ((!audio_st->extra.pair_in && !audio_st->extra.out_i)
               || (channels > 2 && !audio_st->extra.pair_out)))))
   {
      audio_driver_extra_free(audio_st);
      return false;
   }
   audio_st->extra.is_float  = is_float;
   audio_st->extra.in_frames = frames;
   return true;
}

/* Consumer-owned, or called after the wrapper has parked the consumer. */
static void audio_driver_reset_resamplers(audio_driver_state_t *audio_st)
{
   unsigned i;
   if (audio_st->resampler && audio_st->resampler->reset)
   {
      if (audio_st->resampler_data)
         audio_st->resampler->reset(audio_st->resampler_data);
      if (!audio_st->extra.res_int16)
         for (i = 0; i < audio_st->extra.nres; i++)
            if (audio_st->extra.res[i])
               audio_st->resampler->reset(audio_st->extra.res[i]);
   }
   if (audio_st->resampler_int16_reset)
   {
      if (audio_st->resampler_data_int16)
         audio_st->resampler_int16_reset(audio_st->resampler_data_int16);
      if (audio_st->extra.res_int16)
         for (i = 0; i < audio_st->extra.nres; i++)
            if (audio_st->extra.res[i])
               audio_st->resampler_int16_reset(audio_st->extra.res[i]);
   }
   audio_st->resampler_bypassed = false;
   audio_st->extra.bypassed = false;
   audio_st->extra.pending = false;
   audio_st->extra.out_frames = 0;
}

/* Quad has no LFE filter to advance. Interleave the two supplied pairs
 * directly instead of generating rear samples that the merge replaces. */
static INLINE bool audio_driver_has_quad_pairs(const audio_driver_state_t *audio_st)
{
   return audio_st->out_layout == AUDIO_LAYOUT_QUAD && audio_st->out_channels == 4 &&
         audio_st->extra.channels == 2 &&
         audio_st->extra.positions == (AUDIO_LAYOUT_QUAD & ~AUDIO_LAYOUT_STEREO);
}

static unsigned audio_driver_extra_prefix(unsigned ch, unsigned och,
      uint32_t positions, uint32_t layout);

static INLINE bool audio_driver_has_full_layout(const audio_driver_state_t *st,
      uint32_t layout, unsigned channels)
{
   return (layout == AUDIO_LAYOUT_5POINT1 ||
           layout == AUDIO_LAYOUT_5POINT1_SURROUND ||
           layout == AUDIO_LAYOUT_7POINT1) &&
         st->upmix.layout == layout &&
         st->upmix.channels == channels &&
         audio_driver_extra_prefix(st->extra.channels, channels,
               st->extra.positions, layout) == 2;
}

#ifdef __SSE2__
static INLINE bool audio_driver_can_narrow_surround(const audio_driver_state_t *st)
{
   if (!audio_upmix_simd_enabled)
      return false;
   return audio_driver_has_full_layout(st, st->out_layout, st->out_channels) ||
         (audio_driver_has_quad_pairs(st) &&
          st->upmix.layout == AUDIO_LAYOUT_QUAD && st->upmix.channels == 4);
}

/* Each 32-bit lane is a stereo pair. Load four complete core frames
 * and keep their front or rear pairs in frame order. */
static INLINE __m128i audio_quad_pairs(const int16_t *frames, bool rear)
{
   __m128 a = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)frames));
   __m128 b = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)(frames + 8)));
   if (rear)
      return _mm_castps_si128(_mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1)));
   return _mm_castps_si128(_mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)));
}
#endif

static INLINE bool audio_driver_is_71_to_quad(unsigned ch, unsigned och,
      uint32_t pos, uint32_t layout)
{
   return layout == AUDIO_LAYOUT_QUAD && och == 4 && ch == 6 &&
         pos == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_LAYOUT_STEREO);
}

static INLINE bool audio_driver_is_51_to_quad(unsigned ch, unsigned och,
      uint32_t pos, uint32_t layout)
{
   return layout == AUDIO_LAYOUT_QUAD && och == 4 && ch == 4 &&
         (pos == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_LAYOUT_STEREO) ||
          pos == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_LAYOUT_STEREO));
}

/* In a 7.1 extras frame, FC/LFE precede the back and side pairs. */
static INLINE bool audio_driver_is_71_to_51(unsigned ch, unsigned och,
      uint32_t pos, uint32_t layout)
{
   return ch == 6 && och == 6 && pos == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_LAYOUT_STEREO)
         && (layout == AUDIO_LAYOUT_5POINT1 || layout == AUDIO_LAYOUT_5POINT1_SURROUND);
}

/* A 7.1 frame has distinct back and side pairs. Keep the upmixed pair
 * absent from the source, and replace centre, LFE and the supplied pair. */
static INLINE unsigned audio_driver_51_to_71_pair(unsigned ch, unsigned och,
      uint32_t positions, uint32_t layout)
{
   if (layout != AUDIO_LAYOUT_7POINT1 || och != 8 || ch != 4)
      return 0;
   if (positions == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_LAYOUT_STEREO))
      return 4;
   if (positions == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_LAYOUT_STEREO))
      return 6;
   return 0;
}

static bool audio_driver_standard_extras(const audio_driver_state_t *st)
{
   unsigned ch = st->extra.channels;
   uint32_t pos = st->extra.positions;
   return audio_driver_extra_prefix(ch, 6, pos, AUDIO_LAYOUT_5POINT1) != 0 ||
         audio_driver_is_71_to_51(ch, 6, pos, AUDIO_LAYOUT_5POINT1);
}

static INLINE bool audio_driver_can_borrow_extras(const audio_driver_state_t *st,
      bool floating, bool int16_path, const uint8_t *slots)
{
   if (floating && int16_path)
      return false;
   /* Headphones mix in float before the final device conversion. */
   if (st->virtualize && st->out_channels <= 2)
      return !slots || !audio_driver_standard_extras(st);
   if (floating && !(AUDIO_FLAGS_GET(st) & AUDIO_FLAG_USE_FLOAT))
   {
#ifdef __SSE2__
      return !slots && audio_driver_can_narrow_surround(st);
#else
      return false;
#endif
   }
   /* Only the generic map understands an explicit source slot table. */
   if (slots && audio_driver_standard_extras(st))
      return false;
   /* All remaps can read strided frames. Matching layouts need a
    * direct interleaver since the fallback copies packed channels. */
   if (!st->virtualize && st->out_channels > 2 &&
         audio_driver_extra_prefix(st->extra.channels, st->out_channels,
            st->extra.positions, st->out_layout) != 2)
      return true;
   return audio_driver_has_quad_pairs(st) ||
         audio_driver_has_full_layout(st, st->out_layout, st->out_channels);
}

/* Gather adjacent channels without reading past the last pair. */
static INLINE void audio_gather_pair_f32(float *dst, const float *src,
      unsigned stride, size_t frames)
{
   size_t f = 0;
#ifdef __SSE2__
   if (audio_upmix_simd_enabled && frames >= 16)
      for (; f + 3 < frames; f += 4)
      {
         const float *p = src + f * stride;
         __m128 a = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)p);
         __m128 b = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)(p + 2 * stride));
         _mm_storeu_ps(dst + 2 * f, _mm_loadh_pi(a, (const __m64*)(p + stride)));
         _mm_storeu_ps(dst + 2 * f + 4, _mm_loadh_pi(b, (const __m64*)(p + 3 * stride)));
      }
#endif
   for (; f < frames; f++)
   {
      dst[2 * f]     = src[f * stride];
      dst[2 * f + 1] = src[f * stride + 1];
   }
}

/* Duplicate mono samples or gather two selected PCM speakers. */
static INLINE void audio_gather_sparse_s16(int16_t *dst, const int16_t *src,
      unsigned stride, unsigned right, size_t frames)
{
   size_t f = 0;
#ifdef __SSE2__
   if (audio_upmix_simd_enabled && !right)
   {
      if (stride == 1)
         for (; f + 7 < frames; f += 8)
         {
            __m128i v = _mm_loadu_si128((const __m128i*)(src + f));
            _mm_storeu_si128((__m128i*)(dst + 2 * f), _mm_unpacklo_epi16(v, v));
            _mm_storeu_si128((__m128i*)(dst + 2 * f + 8), _mm_unpackhi_epi16(v, v));
         }
      else
         for (; f + 3 < frames; f += 4)
         {
            const int16_t *p = src + f * stride;
            __m128i v = _mm_setr_epi16(p[0], p[stride], p[2 * stride], p[3 * stride], 0, 0, 0, 0);
            _mm_storeu_si128((__m128i*)(dst + 2 * f), _mm_unpacklo_epi16(v, v));
         }
   }
   else if (audio_upmix_simd_enabled && frames >= 16)
      for (; f + 3 < frames; f += 4)
      {
         const int16_t *p = src + f * stride;
         __m128i v = _mm_setr_epi16(p[0], p[right], p[stride], p[stride + right],
               p[2 * stride], p[2 * stride + right], p[3 * stride], p[3 * stride + right]);
         _mm_storeu_si128((__m128i*)(dst + 2 * f), v);
      }
#endif
   for (; f < frames; f++)
   {
      dst[2 * f]     = src[f * stride];
      dst[2 * f + 1] = src[f * stride + right];
   }
}

/* A zero offset duplicates the final mono channel for stereo SRC. */
static INLINE void audio_gather_sparse_f32(float *dst, const float *src,
      unsigned stride, unsigned right, size_t frames)
{
   size_t f = 0;
#ifdef __SSE2__
   if (audio_upmix_simd_enabled && !right)
      for (; f + 3 < frames; f += 4)
      {
         const float *p = src + f * stride;
         __m128 v = _mm_setr_ps(p[0], p[stride], p[2 * stride], p[3 * stride]);
         _mm_storeu_ps(dst + 2 * f, _mm_unpacklo_ps(v, v));
         _mm_storeu_ps(dst + 2 * f + 4, _mm_unpackhi_ps(v, v));
      }
   else if (audio_upmix_simd_enabled && frames >= 16)
      for (; f + 1 < frames; f += 2)
      {
         const float *p = src + f * stride;
         _mm_storeu_ps(dst + 2 * f, _mm_setr_ps(p[0], p[right], p[stride], p[stride + right]));
      }
#endif
   for (; f < frames; f++)
   {
      dst[2 * f]     = src[f * stride];
      dst[2 * f + 1] = src[f * stride + right];
   }
}

/* Adjacent stereo pairs can be widened and mixed as they are read. */
static INLINE void audio_gather_pcm_pair_f32(float *dst, const int16_t *src,
      unsigned stride, size_t frames, float gain, const float *synth, bool mix)
{
   size_t f = 0;
#ifdef __SSE2__
   if (audio_upmix_simd_enabled)
   {
      const __m128 scale = _mm_set1_ps(gain / 2147483648.0f);
      for (; f + 1 < frames; f += 2)
      {
         const int16_t *p = src + f * stride;
         int32_t a, b;
         __m128i pairs;
         memcpy(&a, p, sizeof(a));
         memcpy(&b, p + stride, sizeof(b));
         pairs = _mm_unpacklo_epi32(_mm_cvtsi32_si128(a), _mm_cvtsi32_si128(b));
         /* Place each sample in the high half of a signed 32-bit lane. */
         pairs = _mm_unpacklo_epi16(_mm_setzero_si128(), pairs);
         {
            __m128 v = _mm_mul_ps(_mm_cvtepi32_ps(pairs), scale);
            if (mix)
               v = _mm_add_ps(v, _mm_mul_ps(_mm_loadu_ps(synth + 2 * f),
                        _mm_set1_ps(gain)));
            _mm_storeu_ps(dst + 2 * f, v);
         }
      }
   }
#endif
   for (; f < frames; f++)
   {
      float left  = src[f * stride] * (gain / 32768.0f);
      float right = src[f * stride + 1] * (gain / 32768.0f);
      if (mix)
      {
         left  += synth[2 * f] * gain;
         right += synth[2 * f + 1] * gain;
      }
      dst[2 * f]     = left;
      dst[2 * f + 1] = right;
   }
}

/* Gather PCM directly into the float resampler's stereo input.
 * A zero right offset duplicates an unpaired final channel. */
static INLINE void audio_gather_pcm_gain_f32(float *dst, const int16_t *src,
      unsigned stride, unsigned right, size_t frames, float gain)
{
   size_t f = 0;
   if (right == 1)
   {
      audio_gather_pcm_pair_f32(dst, src, stride, frames, gain, NULL, false);
      return;
   }
#ifdef __SSE2__
   if (audio_upmix_simd_enabled && !right)
   {
      /* Convert each mono sample once, then duplicate it for stereo SRC. */
      const __m128 scale = _mm_set1_ps(gain / 32768.0f);
      for (; f + 3 < frames; f += 4)
      {
         const int16_t *p = src + f * stride;
         __m128i mono = _mm_setr_epi32(p[0], p[stride], p[2 * stride], p[3 * stride]);
         __m128 v = _mm_mul_ps(_mm_cvtepi32_ps(mono), scale);
         _mm_storeu_ps(dst + 2 * f, _mm_unpacklo_ps(v, v));
         _mm_storeu_ps(dst + 2 * f + 4, _mm_unpackhi_ps(v, v));
      }
   }
   else if (audio_upmix_simd_enabled && frames >= 32)
   {
      const __m128 scale = _mm_set1_ps(gain / 32768.0f);
      for (; f + 1 < frames; f += 2)
      {
         const int16_t *p = src + f * stride;
         __m128i pairs = _mm_setr_epi32(p[0], p[right], p[stride], p[stride + right]);
         _mm_storeu_ps(dst + 2 * f, _mm_mul_ps(_mm_cvtepi32_ps(pairs), scale));
      }
   }
#endif
   for (; f < frames; f++)
   {
      dst[2 * f]     = src[f * stride] * (gain / 32768.0f);
      dst[2 * f + 1] = src[f * stride + right] * (gain / 32768.0f);
   }
}

static INLINE void audio_gather_pcm_f32(float *dst, const int16_t *src,
      unsigned stride, unsigned right, size_t frames)
{
   audio_gather_pcm_gain_f32(dst, src, stride, right, frames, 1.0f);
}

#ifdef __SSE2__
/* Load only the front pair of each frame, including at the end of a span. */
static INLINE void audio_gather_pcm_pairs_sse2(uint8_t *out, const uint8_t *in,
      size_t src_stride, size_t frames)
{
   size_t f = 0;
   for (; f + 3 < frames; f += 4)
   {
      int32_t a, b, c, d;
      memcpy(&a, in + f * src_stride, sizeof(a));
      memcpy(&b, in + (f + 1) * src_stride, sizeof(b));
      memcpy(&c, in + (f + 2) * src_stride, sizeof(c));
      memcpy(&d, in + (f + 3) * src_stride, sizeof(d));
      _mm_storeu_si128((__m128i*)(out + f * sizeof(int32_t)), _mm_set_epi32(d, c, b, a));
   }
   for (; f < frames; f++)
      memcpy(out + f * sizeof(int32_t), in + f * src_stride, sizeof(int32_t));
}
#endif

/* Gather or scatter complete stereo pairs. Strides and pair size are in bytes. */
static INLINE void audio_copy_strided_pair(void *dst, size_t dst_stride,
      const void *src, size_t src_stride, size_t pair_size, size_t frames)
{
   uint8_t *out = (uint8_t*)dst;
   const uint8_t *in = (const uint8_t*)src;
   size_t f = 0;
#ifdef __SSE2__
   /* Gather four PCM pairs without reading neighboring speakers. */
   if (pair_size == sizeof(int32_t) && dst_stride == pair_size &&
         audio_upmix_simd_enabled && frames >= 256)
   {
      audio_gather_pcm_pairs_sse2(out, in, src_stride, frames);
      return;
   }
#endif
   for (; f + 1 < frames; f += 2)
   {
      memcpy(out + f * dst_stride, in + f * src_stride, pair_size);
      memcpy(out + (f + 1) * dst_stride, in + (f + 1) * src_stride, pair_size);
   }
   if (f < frames)
      memcpy(out + f * dst_stride, in + f * src_stride, pair_size);
}

/* Scatter resampled stereo frames without touching neighboring speakers. */
static INLINE void audio_scatter_pair_f32(float *dst, const float *src,
      unsigned stride, size_t frames)
{
   size_t f = 0;
#ifdef __SSE2__
   if (audio_upmix_simd_enabled && frames >= 16)
      for (; f + 3 < frames; f += 4)
      {
         __m128 a = _mm_loadu_ps(src + 2 * f);
         __m128 b = _mm_loadu_ps(src + 2 * f + 4);
         _mm_storel_pi((__m64*)(dst + f * stride), a);
         _mm_storeh_pi((__m64*)(dst + (f + 1) * stride), a);
         _mm_storel_pi((__m64*)(dst + (f + 2) * stride), b);
         _mm_storeh_pi((__m64*)(dst + (f + 3) * stride), b);
      }
#endif
   if (f < frames)
      audio_copy_strided_pair(dst + f * stride, stride * sizeof(float),
            src + 2 * f, 2 * sizeof(float), 2 * sizeof(float), frames - f);
}

/* Scatter the left sample of each resampled mono frame into the last
 * speaker slot. The sample size is constant at both call sites. */
static INLINE void audio_scatter_mono(void *dst, const void *src,
      unsigned channels, size_t sample, size_t frames)
{
   uint8_t *out = (uint8_t*)dst;
   const uint8_t *in = (const uint8_t*)src;
   size_t stride = channels * sample;
   size_t f = 0;
   for (; f + 3 < frames; f += 4)
   {
      memcpy(out + f * stride, in + 2 * f * sample, sample);
      memcpy(out + (f + 1) * stride, in + (2 * f + 2) * sample, sample);
      memcpy(out + (f + 2) * stride, in + (2 * f + 4) * sample, sample);
      memcpy(out + (f + 3) * stride, in + (2 * f + 6) * sample, sample);
   }
   for (; f < frames; f++)
      memcpy(out + f * stride, in + 2 * f * sample, sample);
}

/* A lone extra is resampled as stereo. Load each block before writing
 * its left channels back to the start of the same allocation. */
static INLINE void audio_compact_mono_s16(int16_t *samples, size_t frames)
{
   size_t f = 0;
#ifdef __SSE2__
   if (audio_upmix_simd_enabled && frames >= 16)
      for (; f + 7 < frames; f += 8)
      {
         __m128i a = _mm_loadu_si128((const __m128i*)(samples + 2 * f));
         __m128i b = _mm_loadu_si128((const __m128i*)(samples + 2 * f + 8));
         /* Sign extend the low half of each stereo pair before packing. */
         a = _mm_srai_epi32(_mm_slli_epi32(a, 16), 16);
         b = _mm_srai_epi32(_mm_slli_epi32(b, 16), 16);
         _mm_storeu_si128((__m128i*)(samples + f), _mm_packs_epi32(a, b));
      }
#endif
   for (; f < frames; f++)
      samples[f] = samples[2 * f];
}

static INLINE void audio_compact_mono_f32(float *samples, size_t frames)
{
   size_t f = 0;
#ifdef __SSE2__
   if (audio_upmix_simd_enabled && frames >= 16)
      for (; f + 3 < frames; f += 4)
      {
         __m128 a = _mm_loadu_ps(samples + 2 * f);
         __m128 b = _mm_loadu_ps(samples + 2 * f + 4);
         _mm_storeu_ps(samples + f, _mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)));
      }
#endif
   for (; f < frames; f++)
      samples[f] = samples[2 * f];
}

/* The consumer owns its span independently of the producer's recorder. */
static INLINE struct audio_record_source *audio_driver_extra_source(
      audio_driver_state_t *st)
{
   return st->extra.render_source ? st->extra.render_source : st->record_source;
}

/* Canonical quad leaves the centre and LFE slots empty. */
static INLINE unsigned audio_driver_first_extra(const struct audio_record_source *source)
{
   return source->channels == AUDIO_PIPE_CANON_CHANNELS &&
         source->layout == AUDIO_LAYOUT_QUAD ? 4 : 2;
}

/* Canonical side speakers occupy slots 9 and 10 regardless of whether
 * the back pair is present. The extra view begins at slot 2. */
static INLINE unsigned audio_driver_last_pair(const struct audio_record_source *source,
      unsigned ch, unsigned stride)
{
   if (stride == AUDIO_PIPE_CANON_CHANNELS && source &&
         (source->layout == AUDIO_LAYOUT_5POINT1_SURROUND ||
          source->layout == AUDIO_LAYOUT_7POINT1))
      return 7;
   return ch - 2;
}

/* Reuse each speaker lookup across four frames. Width and sample are bytes. */
static INLINE void audio_pack_sparse(uint8_t *dst, const uint8_t *src,
      size_t frames, size_t width, size_t sample, unsigned ch, const uint8_t *slots)
{
   size_t f = 0;
   unsigned c;
   for (; f + 3 < frames; f += 4)
      for (c = 0; c < ch; c++)
      {
         const uint8_t *p = src + f * width + slots[c] * sample;
         uint8_t *out = dst + (f * ch + c) * sample;
         memcpy(out, p, sample);
         memcpy(out + ch * sample, p + width, sample);
         memcpy(out + 2 * ch * sample, p + 2 * width, sample);
         memcpy(out + 3 * ch * sample, p + 3 * width, sample);
      }
   for (; f < frames; f++)
      for (c = 0; c < ch; c++)
         memcpy(dst + (f * ch + c) * sample, src + f * width + slots[c] * sample, sample);
}

/* Canonical side speakers start seven slots after the first extra.
 * Pass constant channel counts and sample sizes for surround layouts. */
static INLINE void audio_pack_surround(uint8_t *dst, const uint8_t *src,
      size_t frames, size_t stride, size_t sample, unsigned ch, bool sides)
{
   size_t f;
   size_t width = ch * sample;
   if (sides)
   {
      size_t prefix = (ch - 2) * sample;
      for (f = 0; f < frames; f++)
      {
         memcpy(dst + f * width, src + f * stride, prefix);
         memcpy(dst + f * width + prefix, src + f * stride + 7 * sample, 2 * sample);
      }
   }
   else
      for (f = 0; f < frames; f++)
         memcpy(dst + f * width, src + f * stride, width);
}

static INLINE void audio_pack_wide_extras(uint8_t *dst, const uint8_t *src,
      size_t frames, size_t stride, size_t sample, unsigned ch, bool sides)
{
   if (ch == 4 && sample == sizeof(int16_t))
      audio_pack_surround(dst, src, frames, stride, sizeof(int16_t), 4, sides);
   else if (ch == 4)
      audio_pack_surround(dst, src, frames, stride, sizeof(float), 4, sides);
   else if (ch == 6 && sample == sizeof(int16_t))
      audio_pack_surround(dst, src, frames, stride, sizeof(int16_t), 6, sides);
   else if (ch == 6)
      audio_pack_surround(dst, src, frames, stride, sizeof(float), 6, sides);
   else
      audio_pack_surround(dst, src, frames, stride, sample, ch, sides);
}

/* The extras through their resamplers, in pairs, at the front pair's
 * ratio on the front pair's input count, just after the fronts went
 * through: the same kind of resampler on the same count at the same
 * ratio produces the same number of frames, which is what keeps the
 * channels aligned. bypass: the fronts were copied at unity. */
static void audio_driver_extra_resample(audio_driver_state_t *audio_st,
      double ratio, size_t input_frames, bool bypass)
{
   bool int16_path = audio_st->extra.res_int16;
   unsigned i, ch = audio_st->extra.channels;
   size_t f, out_frames = 0;
   struct audio_record_source *source = audio_driver_extra_source(audio_st);
   /* A single float pair may use idle PCM storage for input. On
    * bypass keep PCM storage free for narrowing the packed floats. */
   float *packed_f = audio_st->extra.in_f ? audio_st->extra.in_f
         : (!bypass && ch == 2 ? (float*)audio_st->extra.out_i : audio_st->extra.out_f);
   int16_t *packed_i = audio_st->extra.in_i
         ? audio_st->extra.in_i : audio_st->extra.out_i;
   const float *input_f = packed_f;
   const int16_t *input_i = packed_i;
   unsigned stride = ch;
   const uint8_t *slots = NULL;
   if (!audio_st->extra.pending)
      return;
   /* With no PCM output, the larger malloc-backed float output is
    * idle throughout bypass. Only read_i consumes these packed samples. */
   if (bypass && !audio_st->extra.is_float && !packed_i)
      packed_i = (int16_t*)audio_st->extra.out_f;
   audio_st->extra.read_int16 = int16_path;
   audio_st->extra.read_f = audio_st->extra.out_f;
   audio_st->extra.read_i = audio_st->extra.out_i;
   if (input_frames > audio_st->extra.in_frames)
      input_frames = audio_st->extra.in_frames;
   /* The synchronous batch keeps the core frame alive through this
    * flush. Gather pairs straight from it unless a contiguous input
    * is required by bypass or bulk narrowing. */
   if (source && (source == audio_st->extra.render_source || source->channels == ch + 2) &&
         source->floating == audio_st->extra.is_float)
   {
      unsigned first_extra = audio_driver_first_extra(source);
      if (input_frames > source->frames)
         input_frames = source->frames;
      if (source == audio_st->extra.render_source && source->slots[0])
      {
         slots = source->slots;
         first_extra = 0;
      }
      source->borrow_extras = bypass && audio_driver_can_borrow_extras(
            audio_st, source->floating, int16_path, slots);
      if ((bypass && !source->borrow_extras) || (int16_path && source->floating))
      {
         size_t sample = source->floating ? sizeof(float) : sizeof(int16_t);
         uint8_t *dst = source->floating ? (uint8_t*)packed_f
                                        : (uint8_t*)packed_i;
         /* For one or two speakers resolve the slot map once per block. */
         if (ch <= 2)
         {
            unsigned left = slots ? slots[0] : first_extra;
            unsigned right = slots && ch == 2 ? slots[1] - left : 1;
            unsigned width = source->channels;
            if (source->floating)
            {
               const float *src = (const float*)source->data + left;
               if (ch == 1)
                  for (f = 0; f < input_frames; f++)
                     packed_f[f] = src[f * width];
               else if (right == 1)
                  audio_gather_pair_f32(packed_f, src, width, input_frames);
               else
                  audio_gather_sparse_f32(packed_f, src, width, right, input_frames);
            }
            else
            {
               const int16_t *src = (const int16_t*)source->data + left;
               if (ch == 1)
                  for (f = 0; f < input_frames; f++)
                     packed_i[f] = src[f * width];
               else if (right == 1)
                  audio_copy_strided_pair(packed_i, 2 * sizeof(*src),
                        src, width * sizeof(*src), 2 * sizeof(*src), input_frames);
               else
                  audio_gather_sparse_s16(packed_i, src, width, right, input_frames);
            }
            slots = NULL;
         }
         else if (slots)
         {
            const uint8_t *src = (const uint8_t*)source->data;
            size_t width = source->channels * sample;
            if (source->floating)
               audio_pack_sparse(dst, src, input_frames, width, sizeof(float), ch, slots);
            else
               audio_pack_sparse(dst, src, input_frames, width, sizeof(int16_t), ch, slots);
            slots = NULL;
         }
         else if (input_frames)
            audio_pack_wide_extras(dst, (const uint8_t*)source->data + first_extra * sample,
                  input_frames, source->channels * sample, sample, ch,
                  audio_driver_last_pair(source, ch, source->channels) == 7);
      }
      else
      {
         stride = source->channels;
         if (source->floating)
            input_f = (const float*)source->data + first_extra;
         else
            input_i = (const int16_t*)source->data + first_extra;
      }
   }
   /* Keep the extra histories fresh while the front pair bypasses SRC.
    *
    * Only where there is a front resampler to borrow the entry point
    * from. A bit-stream pass does not resample the front pair, so
    * audio_driver_init_internal() never made one - and this reached
    * through it for reset without asking, which is a null dereference
    * the moment a core with more than two channels is bitstreamed.
    *
    * The process() call further down is not exposed the same way: it
    * only runs when the front pair did resample, which is exactly
    * when a resampler exists. Bailing out of the whole function would
    * be wrong - the extras still have to be resampled on that path,
    * because they are what the encoder is handed. */
   if (bypass && !audio_st->extra.bypassed)
   {
      if (!int16_path && audio_st->resampler && audio_st->resampler->reset)
         for (i = 0; i < audio_st->extra.nres; i++)
            audio_st->resampler->reset(audio_st->extra.res[i]);
      else if (int16_path && audio_st->resampler_int16_reset)
         for (i = 0; i < audio_st->extra.nres; i++)
            audio_st->resampler_int16_reset(audio_st->extra.res[i]);
   }
   audio_st->extra.bypassed = bypass;
   if (bypass)
   {
      size_t n = input_frames < audio_st->extra.cap_out
         ? input_frames : audio_st->extra.cap_out;
      /* Output stages can consume PCM directly, even with a float
       * resampler configured. Borrow the input until this flush ends. */
      if (!audio_st->extra.is_float)
      {
         audio_st->extra.read_int16 = true;
         audio_st->extra.read_i = packed_i;
      }
      else if (int16_path)
         convert_float_to_s16(audio_st->extra.out_i, audio_st->extra.in_f, n * ch);
      else
         audio_st->extra.read_f = packed_f;
      audio_st->extra.out_frames = n;
      audio_st->extra.pending    = false;
      return;
   }
   /* the front path decided its format; the extras follow it */
   if (int16_path && audio_st->extra.is_float)
      convert_float_to_s16(audio_st->extra.in_i, audio_st->extra.in_f, input_frames * ch);
   /* A single pair needs only the resampler's own stereo input.
    * For borrowed quad frames gather the rears directly into it. */
   if (ch == 2)
   {
      if (int16_path)
      {
         struct resampler_data_int16 d;
         if (slots)
            audio_gather_sparse_s16(audio_st->extra.in_i, input_i + slots[0],
                  stride, slots[1] - slots[0], input_frames);
         else if (stride == 4)
         {
            f = 0;
#ifdef __SSE2__
            for (; audio_upmix_simd_enabled && f + 3 < input_frames; f += 4)
               _mm_storeu_si128((__m128i*)(audio_st->extra.in_i + 2 * f),
                     audio_quad_pairs(input_i - 2 + 4 * f, true));
#endif
            for (; f < input_frames; f++)
               memcpy(audio_st->extra.in_i + 2 * f, input_i + 4 * f, 2 * sizeof(int16_t));
         }
         else if (stride == AUDIO_PIPE_CANON_CHANNELS)
            audio_copy_strided_pair(audio_st->extra.in_i, 2 * sizeof(int16_t),
                  input_i, stride * sizeof(int16_t), 2 * sizeof(int16_t), input_frames);
         d.data_in       = audio_st->extra.in_i;
         d.data_out      = audio_st->extra.out_i;
         d.input_frames  = (unsigned)input_frames;
         d.output_frames = 0;
         d.ratio         = ratio;
         audio_st->resampler_int16_process(audio_st->extra.res[0], &d);
         out_frames = d.output_frames;
      }
      else
      {
         struct resampler_data d;
         /* Gather sparse slots directly into the stereo SRC input. */
         if (slots && audio_st->extra.is_float)
            audio_gather_sparse_f32(packed_f, input_f + slots[0],
                  stride, slots[1] - slots[0], input_frames);
         else if (slots)
            audio_gather_pcm_f32(packed_f, input_i + slots[0],
                  stride, slots[1] - slots[0], input_frames);
         else if (stride == 4 && !audio_st->extra.is_float)
         {
            const float scale = 1.0f / 32768.0f;
            f = 0;
#ifdef __SSE2__
            /* Putting each sample in the high half of a signed lane
             * shifts it by 16 bits, so normalize by 2^31. */
            for (; audio_upmix_simd_enabled && f + 3 < input_frames; f += 4)
            {
               __m128i rear = audio_quad_pairs(input_i - 2 + 4 * f, true);
               __m128i lo = _mm_unpacklo_epi16(_mm_setzero_si128(), rear);
               __m128i hi = _mm_unpackhi_epi16(_mm_setzero_si128(), rear);
               __m128 gain = _mm_set1_ps(1.0f / 2147483648.0f);
               _mm_storeu_ps(packed_f + 2 * f,
                     _mm_mul_ps(_mm_cvtepi32_ps(lo), gain));
               _mm_storeu_ps(packed_f + 2 * f + 4,
                     _mm_mul_ps(_mm_cvtepi32_ps(hi), gain));
            }
#endif
            for (; f < input_frames; f++)
            {
               packed_f[2 * f]     = input_i[4 * f] * scale;
               packed_f[2 * f + 1] = input_i[4 * f + 1] * scale;
            }
         }
         else if (stride == AUDIO_PIPE_CANON_CHANNELS && !audio_st->extra.is_float)
            audio_gather_pcm_f32(packed_f, input_i, stride, 1, input_frames);
         else if (stride != ch)
            audio_gather_pair_f32(packed_f, input_f, stride, input_frames);
         else if (!audio_st->extra.is_float)
            convert_s16_to_float(packed_f, audio_st->extra.in_i,
                  input_frames * 2, 1.0f);
         d.data_in       = packed_f;
         d.data_out      = audio_st->extra.out_f;
         d.input_frames  = input_frames;
         d.output_frames = 0;
         d.ratio         = ratio;
         audio_st->resampler->process(audio_st->extra.res[0], &d);
         out_frames = d.output_frames;
      }
      audio_st->extra.out_frames = out_frames < audio_st->extra.cap_out
         ? out_frames : audio_st->extra.cap_out;
      audio_st->extra.pending = false;
      return;
   }
   for (i = 0; i < audio_st->extra.nres; i++)
   {
      unsigned c0 = 2 * i, c1 = 2 * i + 1 < ch ? 2 * i + 1 : 2 * i;
      unsigned offset = slots ? slots[c0] : c0 + 2 == ch
            ? audio_driver_last_pair(source, ch, stride) : c0;
      unsigned right = slots ? slots[c1] - offset : c1 - c0;
      size_t n;
      if (int16_path)
      {
         struct resampler_data_int16 d;
         if (right == 1)
            audio_copy_strided_pair(audio_st->extra.pair_in_i, 2 * sizeof(int16_t),
                  input_i + offset, stride * sizeof(int16_t), 2 * sizeof(int16_t), input_frames);
         else
            audio_gather_sparse_s16(audio_st->extra.pair_in_i,
                  input_i + offset, stride, right, input_frames);
         d.data_in       = audio_st->extra.pair_in_i;
         d.data_out      = ch == 1 ? audio_st->extra.out_i : audio_st->extra.pair_out_i;
         d.input_frames  = (unsigned)input_frames;
         d.output_frames = 0;
         d.ratio         = ratio;
         audio_st->resampler_int16_process(audio_st->extra.res[i], &d);
         n = d.output_frames;
         if (n > audio_st->extra.cap_out) n = audio_st->extra.cap_out;
         if (c1 != c0)
            audio_copy_strided_pair(audio_st->extra.out_i + c0, ch * sizeof(int16_t),
                  audio_st->extra.pair_out_i, 2 * sizeof(int16_t), 2 * sizeof(int16_t), n);
         else if (ch == 1)
            audio_compact_mono_s16(audio_st->extra.out_i, n);
         else
            audio_scatter_mono(audio_st->extra.out_i + c0, d.data_out,
                  ch, sizeof(int16_t), n);
      }
      else
      {
         struct resampler_data d;
         float *pair_in = audio_st->extra.pair_in
               ? audio_st->extra.pair_in : (float*)audio_st->extra.out_i;
         if (audio_st->extra.is_float)
         {
            if (right == 1)
               audio_gather_pair_f32(pair_in,
                     input_f + offset, stride, input_frames);
            else
               audio_gather_sparse_f32(pair_in, input_f + offset,
                     stride, right, input_frames);
         }
         else
            audio_gather_pcm_f32(pair_in, input_i + offset,
                  stride, right, input_frames);
         d.data_in       = pair_in;
         d.data_out      = ch == 1 ? audio_st->extra.out_f : audio_st->extra.pair_out;
         d.input_frames  = input_frames;
         d.output_frames = 0;
         d.ratio         = ratio;
         audio_st->resampler->process(audio_st->extra.res[i], &d);
         n = d.output_frames;
         if (n > audio_st->extra.cap_out) n = audio_st->extra.cap_out;
         if (c1 != c0)
            audio_scatter_pair_f32(audio_st->extra.out_f + c0,
                  audio_st->extra.pair_out, ch, n);
         else if (ch == 1)
            audio_compact_mono_f32(audio_st->extra.out_f, n);
         else
            audio_scatter_mono(audio_st->extra.out_f + c0, d.data_out,
                  ch, sizeof(float), n);
      }
      out_frames = n;
   }
   audio_st->extra.out_frames = out_frames;
   audio_st->extra.pending    = false;
}

static void audio_driver_inline_reset(audio_driver_state_t *audio_st)
{
   struct audio_inline_transport *t = audio_st->inline_transport;
   if (!t) return;
   audio_stretch_stream_reset(t->stream);
   audio_speed_lpf_reset(&t->lpf);
   t->bypassed = false;
}

static void audio_driver_inline_free(audio_driver_state_t *audio_st)
{
   struct audio_inline_transport *t = audio_st->inline_transport;
   if (!t) return;
   audio_stretch_stream_free(t->stream);
   memalign_free(t);
   audio_st->inline_transport = NULL;
}

#ifdef HAVE_THREADS
/* Whether ring position 'at' lies ahead of 'from': the wrap-safe test
 * the layout queue uses, since the ring holds at most one capacity. */
static INLINE bool audio_driver_pipe_ahead(const audio_driver_state_t *audio_st,
      size_t from, size_t at)
{
   size_t d = at - from;
   return d && d <= audio_st->pipe_ring.capacity;
}

#ifdef HAVE_MENU
static size_t audio_driver_menu_discard_bytes(const audio_driver_state_t *st)
{
   size_t tail = retro_atomic_load_relaxed_size(&st->pipe_ring.tail);
   size_t at = retro_atomic_load_acquire_size(&st->pipe_menu_to);
   size_t available = retro_spsc_read_avail(&st->pipe_ring);
   size_t bytes = at - tail;
   if (!audio_driver_pipe_ahead(st, tail, at)) return 0;
   return bytes < available ? bytes : available;
}
#endif

/* The main thread's side of the resume mark: a new sequence, armed at
 * @at or not armed at all. The main thread is the mark's only writer. */
static void audio_driver_pipe_fade_publish(audio_driver_state_t *audio_st,
      bool armed, size_t at)
{
   unsigned seq = ((unsigned)retro_atomic_load_relaxed_int(
            &audio_st->pipe_fade_in_mark) >> 1) + 1;
   if (armed)
      retro_atomic_store_release_size(&audio_st->pipe_fade_in_at, at);
   retro_atomic_store_release_int(&audio_st->pipe_fade_in_mark,
         (int)((seq << 1) | (armed ? 1u : 0u)));
}

/* The consumer's side: the resume point a mark still asks for, and the
 * mark's sequence to record once it is acted on. The position is taken
 * between two reads of the mark that agree, so it is that mark's. */
static bool audio_driver_pipe_fade_pending(audio_driver_state_t *audio_st,
      size_t *at, unsigned *seq)
{
   for (;;)
   {
      unsigned mark = (unsigned)retro_atomic_load_acquire_int(
            &audio_st->pipe_fade_in_mark);
      if (!(mark & 1u) || (mark >> 1) == audio_st->pipe_fade_in_seen)
         return false;
      *at = retro_atomic_load_acquire_size(&audio_st->pipe_fade_in_at);
      if ((unsigned)retro_atomic_load_acquire_int(
               &audio_st->pipe_fade_in_mark) == mark)
      {
         *seq = mark >> 1;
         return true;
      }
   }
}

/* The ring's positions restart with it; so do the marks in them. Both
 * owners are parked. */
static void audio_driver_pipe_marks_clear(audio_driver_state_t *audio_st)
{
   audio_st->pipe_discard_seen =
         retro_atomic_load_acquire_int(&audio_st->pipe_discard_gen);
   audio_st->pipe_fade_in_seen =
         (unsigned)retro_atomic_load_acquire_int(
               &audio_st->pipe_fade_in_mark) >> 1;
   audio_st->pipe_arm_fade     = false;
}
#endif

void audio_driver_keep_device(bool keep)
{
   audio_driver_kept.requested = keep;
}

void audio_driver_drop_kept(void)
{
   if (!audio_driver_kept.driver)
      return;
   if (audio_driver_kept.data && audio_driver_kept.driver->free)
      audio_driver_kept.driver->free(audio_driver_kept.data);
   audio_driver_kept.driver = NULL;
   audio_driver_kept.data   = NULL;
}

/* At teardown: sets the device aside if asked to and it can be. */
static bool audio_driver_set_aside(audio_driver_state_t *audio_st,
      const audio_driver_t *audio)
{
   settings_t *settings = config_get_ptr();
   const char *env      = getenv("RETROARCH_AUDIO_KEEP");
   bool keep            = audio_driver_kept.requested;

   audio_driver_kept.requested = false;
   if (     !keep
         || audio_driver_presentation_request
         || audio_driver_presentation_changed
         || (env && env[0] == '0')
         || !audio->stop
         || !audio->start
#ifdef HAVE_THREADS
         || retro_atomic_load_acquire_int(&audio_st->pipe_consumer_gone)
#endif
         )
      return false;
   if (!audio->stop(audio_st->context_audio_data))
      return false;

   audio_driver_kept.driver                = audio;
   audio_driver_kept.data                  = audio_st->context_audio_data;
   audio_driver_kept.device_latency_frames = audio_st->device_latency_frames;
   audio_driver_kept.device_period_frames  = audio_st->device_period_frames;
   audio_driver_kept.rate       = settings->uints.audio_output_sample_rate;
   audio_driver_kept.latency    = audio_driver_open_latency;
   audio_driver_kept.wrapper    = audio_driver_open_wrapper;
   audio_driver_kept.priority   = settings->bools.audio_thread_priority;
   audio_driver_kept.fast_cores = settings->bools.thread_prefer_fast_cores;
   strlcpy(audio_driver_kept.ident, settings->arrays.audio_driver,
         sizeof(audio_driver_kept.ident));
   strlcpy(audio_driver_kept.device, settings->arrays.audio_device,
         sizeof(audio_driver_kept.device));
   RARCH_LOG("[Audio] Driver \"%s\" kept across the content switch.\n",
         audio->ident);
   return true;
}

/* At init, before anything the kept device was opened with is rebuilt:
 * one that will not be taken back is closed now. It may hold the very
 * device the next one opens, and a wrapper's thread is joined while the
 * pipeline it consumed is still down. */
static void audio_driver_drop_kept_unless(const settings_t *settings,
      unsigned latency, bool wrapper)
{
   if (!audio_driver_kept.driver)
      return;
   if (     !audio_driver_presentation_request
         && !audio_driver_presentation_changed
         && wrapper == audio_driver_kept.wrapper
         && latency == audio_driver_kept.latency
         && settings->uints.audio_output_sample_rate == audio_driver_kept.rate
         && string_is_equal(settings->arrays.audio_driver, audio_driver_kept.ident)
         && string_is_equal(settings->arrays.audio_device, audio_driver_kept.device)
         && (!wrapper
            || (     settings->bools.audio_thread_priority    == audio_driver_kept.priority
                  && settings->bools.thread_prefer_fast_cores == audio_driver_kept.fast_cores)))
      return;
   RARCH_LOG("[Audio] The kept driver does not match the new settings; opening another.\n");
   audio_driver_drop_kept();
}

/* In place of opening one: the kept device, which init has already
 * dropped unless it is what would be opened. A synchronous device comes
 * back running, as from its init; the wrapper parked, as from its own,
 * for init's start. */
static bool audio_driver_take_kept(audio_driver_state_t *audio_st,
      bool wrapper)
{
   if (!audio_driver_kept.driver)
      return false;

   audio_st->current_audio         = audio_driver_kept.driver;
   audio_st->context_audio_data    = audio_driver_kept.data;
   audio_st->device_latency_frames = audio_driver_kept.device_latency_frames;
   audio_st->device_period_frames  = audio_driver_kept.device_period_frames;
   audio_driver_kept.driver        = NULL;
   audio_driver_kept.data          = NULL;
   /* A synchronous device that will not run again is closed here, so
    * init opens it afresh. The wrapper starts from init, which checks. */
   if (     !wrapper
         && !audio_st->current_audio->start(audio_st->context_audio_data, false))
   {
      RARCH_WARN("[Audio] Kept driver \"%s\" did not restart; opening it again.\n",
            audio_st->current_audio->ident);
      if (audio_st->current_audio->free)
         audio_st->current_audio->free(audio_st->context_audio_data);
      audio_st->context_audio_data    = NULL;
      audio_st->device_latency_frames = 0;
      audio_st->device_period_frames  = 0;
      return false;
   }
   RARCH_LOG("[Audio] Kept driver \"%s\" taken back; the device stays open.\n",
         audio_st->current_audio->ident);
   return true;
}

/* The pause tail continues the waveform, and across a core swap or a
 * driver change there is no waveform to continue. */
static void audio_driver_core_stream_reset(audio_driver_state_t *audio_st)
{
   audio_st->last_out[0]              = 0.0f;
   audio_st->last_out[1]              = 0.0f;
   audio_st->fade_in_frames           = 0;
   retro_atomic_store_release_int(&audio_st->fade_in_pending, 0);
   audio_st->pause_mute_frames        = 0;
   audio_st->pause_hist_pos           = 0;
   audio_st->pause_hist_fill          = 0;
   audio_st->resume_topup_pending     = false;
   retro_atomic_store_release_int(&audio_st->core_silenced, 0);
   retro_atomic_store_release_int(&audio_st->ff_drain_frames, 0);
   retro_atomic_store_release_int(&audio_st->underruns_based, 0);
}

bool audio_driver_session_carry_ok(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   const audio_driver_t *audio    = audio_st->current_audio;
   settings_t *settings           = config_get_ptr();
   const char *env                = getenv("RETROARCH_AUDIO_KEEP");
   unsigned setting_latency       = settings->uints.audio_latency;
   unsigned core_latency          = runloop_state_get_ptr()->audio_latency;
   unsigned latency               = (core_latency > setting_latency)
         ? core_latency : setting_latency;

   if (     audio_driver_presentation_request
         || audio_driver_presentation_changed
         || (env && env[0] == '0')
         || !audio
         || !audio_st->context_audio_data
         || !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
         || !settings->bools.audio_enable
#ifdef HAVE_THREADS
         || (     audio_st->pipe_threaded
               && retro_atomic_load_acquire_int(
                     &audio_st->pipe_consumer_gone))
#endif
         /* What the next core brings that the open stream was not
          * set up for */
         || audio_st->callback.callback
         || audio_driver_opened.callback
         || audio_st->core_float != audio_driver_opened.core_float
         || audio_st->core_multi != audio_driver_opened.core_multi
#ifdef HAVE_DSP_FILTER
         || *settings->paths.path_audio_dsp_plugin
         || retro_atomic_load_acquire_int(&audio_st->dsp_caps)
#endif
         || settings->bools.audio_time_stretch
         || settings->bools.audio_time_stretch_lowpass
         /* What its override may have changed */
         || latency != audio_driver_open_latency
         || settings->uints.audio_output_sample_rate
               != audio_driver_opened.out_rate
         || settings->uints.audio_resampler_quality
               != audio_driver_opened.resampler_quality
         || settings->bools.audio_resampler_hq_oversampling
               != audio_driver_opened.hq_oversampling
         || settings->bools.audio_headphone_virtual_surround
               != audio_driver_opened.virtual_surround
         || settings->bools.audio_threaded_pipeline
               != audio_driver_opened.threaded_pipeline
         || settings->bools.audio_thread_priority
               != audio_driver_opened.priority
         || settings->bools.thread_prefer_fast_cores
               != audio_driver_opened.fast_cores
         || !string_is_equal(settings->arrays.audio_driver,
               audio_driver_opened.ident)
         || !string_is_equal(settings->arrays.audio_device,
               audio_driver_opened.device)
         || !string_is_equal(settings->arrays.audio_resampler,
               audio_driver_opened.resampler))
      return false;
   return true;
}

bool audio_driver_session_carry(double input)
{
   audio_driver_state_t *audio_st = &audio_driver_st;

   if (!audio_driver_set_input_rate(input))
      return false;
   audio_driver_core_stream_reset(audio_st);
   audio_st->core_layout = AUDIO_LAYOUT_STEREO;
#ifdef HAVE_REWIND
   audio_st->rewind_ptr  = audio_st->rewind_size;
#endif
   RARCH_LOG("[Audio] Driver \"%s\" carried across the content switch; the device keeps running.\n",
         audio_driver_get_ident());
   return true;
}

static bool audio_driver_deinit_internal(bool audio_enable)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   const audio_driver_t *audio    = audio_st->current_audio;

   /* One set aside before and not taken back is not wanted. */
   audio_driver_drop_kept();

   /* Drop the flags that observers gate on before the context and the
    * scratch buffers go away, so a flush that races this teardown bails
    * at its gate instead of dereferencing a half-torn state. Init
    * re-establishes both flags. */
   AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_ACTIVE | AUDIO_FLAG_CONTROL);

   if (audio && audio->free)
   {
      /* The session's silence, said once, here: the device is being
       * torn down and nothing is disturbed. Never logged live - a
       * line at the minimum setting costs a fraction of its margin.
       * The overlay has the count meanwhile. */
      size_t n = (audio->underruns && audio_st->context_audio_data)
            ? audio->underruns(audio_st->context_audio_data) : 0;
      if (n)
         RARCH_DBG("[Audio] Driver \"%s\": %u period%s of silence for want of audio this session.\n",
               audio_driver_get_ident(), (unsigned)n, n == 1 ? "" : "s");
      if (     audio_st->context_audio_data
            && !audio_driver_set_aside(audio_st, audio))
         audio->free(audio_st->context_audio_data);
      audio_st->context_audio_data = NULL;
   }
   audio_driver_kept.requested = false;

   audio_st->pipe_pending = NULL;
   audio_st->pipe_pending_bytes = 0;
   audio_driver_inline_free(audio_st);
#if defined(HAVE_RECORD_MEDIACODEC) || defined(HAVE_PYROWAVE) || defined(RECORD_AUDIO_TAP_TEST)
   {
      struct record_audio_tap *tap = (struct record_audio_tap*)
         AUDIO_DRIVER_PTR_GET(&audio_st->record_tap);
      AUDIO_DRIVER_PTR_SET(&audio_st->record_tap, NULL);
      if (tap)
         record_audio_tap_retire(tap, true);
      audio_st->record_tap_detached = NULL;
   }
#endif
   audio_st->transport_lpf_only = false;

   audio_driver_core_stream_reset(audio_st);

#ifdef HAVE_THREADS
   audio_pipeline_stretch_free(audio_st->pipe_transport);
   audio_st->pipe_transport = NULL;
   audio_pipeline_stretch_free(audio_st->pipe_transport_suspended);
   audio_st->pipe_transport_suspended = NULL;
   if (audio_st->pipe_transport_output)
      memalign_free(audio_st->pipe_transport_output);
   audio_st->pipe_transport_output = NULL;
   audio_st->pipe_transport_serial = audio_st->pipe_transport_search = 0;
   audio_st->pipe_transport_rate = 0;
   audio_st->pipe_transport_follow = 0;
   audio_st->pipe_transport_mode = AUDIO_TRANSPORT_NONE;
   audio_driver_transport_drop(audio_st);
   audio_driver_format_drop(audio_st);
#endif

   /* All scratch buffers live in the two arenas, one block owned through
    * arena_int16; the named pointers are views into them. */
   if (audio_st->arena_int16)
      memalign_free(audio_st->arena_int16);
   audio_st->arena_int16              = NULL;
   audio_st->output_samples_int16     = NULL;
   audio_st->sample_accum             = NULL;
   audio_st->sample_out               = NULL;
   audio_st->sample_lent              = false;
   audio_st->pipe_scratch             = NULL;
   if (audio_st->pipe_arena)
      memalign_free(audio_st->pipe_arena);
   audio_st->pipe_arena               = NULL;
   audio_st->pipe_channels            = 2;
   /* multi_fold is a region of arena_float, freed with it below. */
   audio_st->multi_fold               = NULL;
   audio_st->multi_fold_frames        = 0;
   /* record_remap is a region of arena_int16, freed with it above. */
   audio_st->record_remap             = NULL;
   audio_st->record_remap_frames      = 0;
   audio_st->core_layout              = AUDIO_LAYOUT_STEREO;
   audio_driver_extra_free(audio_st);
   /* The wrapper thread was joined by audio->free() above, so nothing
    * reads the ring any more. */
   retro_spsc_free(&audio_st->pipe_ring);
#ifdef HAVE_THREADS
   audio_driver_rate_drop(audio_st);
#endif
   AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_PIPELINE_THREADED
                             | AUDIO_FLAG_STARTED);
#ifdef HAVE_THREADS
   audio_st->pipe_park_ready          = false;
   retro_eventcount_free(&audio_st->pipe_space);
   retro_eventcount_free(&audio_st->pipe_data);
   /* Mixer tasks outlive a core. */
#ifdef HAVE_AUDIOMIXER
   if (!(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_MIXER_INITED))
#endif
   {
      if (audio_st->state_lock)
         slock_free(audio_st->state_lock);
      audio_st->state_lock            = NULL;
   }
#endif
   audio_st->pipe_threaded            = false;
   audio_st->input_data_int16         = NULL;
   audio_st->data_ptr                 = 0;
#ifdef HAVE_REWIND
   audio_st->rewind_buf               = NULL;
   audio_st->rewind_buf_f             = NULL;
   audio_st->rewind_size              = 0;
   audio_st->rewind_ptr               = 0;
#endif

   audio_st->arena_float              = NULL;
   free(audio_st->upmix_buf);
   audio_st->upmix_buf                = NULL;
   audio_st->upmix_i16                = NULL;
   audio_st->virtualize               = false;
   audio_st->upmix_frames             = 0;
   audio_st->out_layout               = AUDIO_LAYOUT_STEREO;
   audio_st->out_channels             = 2;
   audio_st->input_data               = NULL;
   audio_st->synth_buf                = NULL;
   audio_st->output_samples_buf       = NULL;

   if (!audio_enable)
   {
      AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_ACTIVE);
      return false;
   }

   audio_driver_deinit_resampler();

#ifdef HAVE_DSP_FILTER
   audio_driver_dsp_filter_free();
#endif
#ifdef DEBUG
   audio_driver_report_audio_buffer_statistics();
#endif

   return true;
}

#ifdef HAVE_AUDIOMIXER
static void audio_driver_mixer_hold(void);
static void audio_driver_mixer_release(void);
static void audio_driver_mixer_remove_stream_held(unsigned i);

void audio_driver_mixer_shutdown(void)
{
   unsigned i;

   audio_driver_mixer_hold();
   AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_MIXER_ACTIVE
                                      | AUDIO_FLAG_MIXER_INITED);
   for (i = 0; i < AUDIO_MIXER_MAX_SYSTEM_STREAMS; i++)
      audio_driver_mixer_remove_stream_held(i);
   audio_driver_mixer_release();
}

static void audio_driver_mixer_deinit(void)
{
   audio_driver_mixer_shutdown();
   audio_mixer_done();
}
#endif

bool audio_driver_deinit(void)
{
#ifdef HAVE_AUDIOMIXER
   audio_driver_mixer_deinit();
#endif
   return audio_driver_deinit_for_reinit();
}

bool audio_driver_deinit_for_reinit(void)
{
   audio_driver_free_devices_list();
   return audio_driver_deinit_internal(config_get_ptr()->bools.audio_enable);
}

bool audio_driver_find_driver(const char *audio_drv,
      const char *prefix, bool verbosity_enabled)
{
   int i;

#ifdef HAVE_ALSA
   /* "alsathread" was a second ALSA playback driver, removed once the
    * threaded pipeline covered what it did; a config that still names it
    * means ALSA, not the first entry in the table. Aliased for a
    * release, then to go. The microphone driver of the same name is
    * unaffected - it is a separate list. */
   if (string_is_equal(audio_drv, "alsathread"))
      audio_drv = "alsa";
   /* The menu label and its help text stay in msg_hash: fifteen packed
    * translation headers carry the entry with byte counts and a
    * contiguity check, and rewriting those to delete a string nothing
    * can now reach is a larger and riskier change than removing the
    * driver was. The driver is not in the list, so the label is never
    * shown and the help lookup never matches. */
#endif
#ifdef HAVE_COREAUDIO
   /* "coreaudio3" was a second Apple driver, merged into "coreaudio";
    * a config that still names it means the driver, not the first
    * entry in the table. Aliased for a release, then to go. */
   if (string_is_equal(audio_drv, "coreaudio3"))
      audio_drv = "coreaudio";
#endif

   i = (int)driver_find_index("audio_driver", audio_drv);

   if (i >= 0)
      audio_driver_st.current_audio = (const audio_driver_t*)
         audio_drivers[i];
   else
   {
      const audio_driver_t *tmp = NULL;
      if (verbosity_enabled)
      {
         unsigned d;
         RARCH_ERR("Couldn't find any %s named \"%s\"\n", prefix, audio_drv);
         RARCH_LOG_OUTPUT("Available %ss are:\n", prefix);
         for (d = 0; audio_drivers[d]; d++)
         {
            if (audio_drivers[d])
               RARCH_LOG_OUTPUT("\t%s\n", audio_drivers[d]->ident);
         }
         RARCH_WARN("Going to default to first %s...\n", prefix);
      }

      tmp = (const audio_driver_t*)audio_drivers[0];

      if (!tmp)
         return false;
      audio_driver_st.current_audio = tmp;
   }

   return true;
}

/**
 * Writes audio samples to audio driver's output.
 * Will first perform DSP processing (if enabled) and resampling.
 *
 * @param audio_st The overall state of the audio driver.
 * @param slowmotion_ratio The factor by which slow motion extends the core's runtime
 * (e.g. a value of 2 means the core is running at half speed).
 * @param data Audio output data that was most recently provided by the core.
 * @param samples The size of \c data, in samples.
 * @param is_slowmotion True if the core is currently running in slow motion.
 * @param is_fastmotion True if the core is currently running in fast-forward.
 **/
/**
 * audio_driver_compute_rate_adjust:
 *
 * Compute the rate-control adjustment factor used to nudge the
 * resampler ratio for A/V sync, by sampling the audio driver's
 * FIFO write-available count and comparing it to the half-full
 * mark. Records the sampled value in the rolling history at
 * free_samples_buf[] for diagnostics, and ticks free_samples_count.
 *
 * Caller is responsible for checking that AUDIO_FLAG_CONTROL is set
 * before calling this, and for sample-count rate-limiting (we don't
 * want to call audio->write_avail more often than the DRC time
 * constant warrants - see audio_driver_state_t::drc_threshold_int16s).
 *
 * Used by both the write_raw fast path (which applies the result
 * as rate_adjust) and the resampler slow path (which multiplies
 * src_ratio_orig by the result to produce src_ratio_curr). The two
 * sites previously duplicated this body verbatim.
 *
 * Returns the rate-adjust factor (typically very near 1.0, within
 * rate_control_delta) and also stores it in audio_st->cached_rate_adjust
 * so callers that skip the recompute can read the most recent value
 * without re-running the DRC.
 **/
/* The bias as the resampling thread reads it; see sink_bias_q. */
static INLINE double audio_driver_sink_bias(audio_driver_state_t *audio_st)
{
   return 1.0 + (double)retro_atomic_load_acquire_int(&audio_st->sink_bias_q) / 1e8;
}

static double audio_driver_compute_rate_adjust(audio_driver_state_t *audio_st,
      size_t samples)
{
   unsigned write_idx;
   int avail;
   int half_size;
   int delta_mid;
   double direction;
   double effective_delta;
   double rate_adjust;

   /* The device context can go away under us mid-frame (deinit nulls it
    * before the observer gates clear) - degrade to no rate control for
    * this batch instead of calling write_avail(NULL). The writability
    * helper above already guards its write_avail() call the same way. */
   if (!audio_st->context_audio_data)
   {
      audio_st->cached_rate_adjust = 1.0;
      audio_st->samples_since_drc  = 0;
      return 1.0;
   }

   write_idx              =
         audio_st->free_samples_count++ & (AUDIO_BUFFER_FREE_SAMPLES_COUNT - 1);
   /* On the threaded pipeline the producer sampled the fill; see
    * pipe_ctrl_avail. Until it has, the device's own. */
   avail                  = audio_st->pipe_threaded
         ? retro_atomic_load_acquire_int(&audio_st->pipe_ctrl_avail) : -1;
   if (avail < 0)
      avail               = (int)audio_st->current_audio->write_avail(
            audio_st->context_audio_data);
   /* Never above the buffer: a driver that counts a stage in
    * write_avail() it left out of buffer_size() would otherwise push
    * the direction term past +1, and the controller with it. The
    * contract forbids it; the clamp is for the driver that has not
    * caught up with the contract. */
   if (avail > (int)audio_st->buffer_size)
      avail               = (int)audio_st->buffer_size;
   half_size              = (int)(audio_st->buffer_size / 2);
   /* half_size is the setpoint's denominator. A driver may report a zero
    * buffer size at runtime as well as at init - pulse pushes its size
    * through audio_driver_set_buffer_size() from write_avail() on every
    * sample, and notes there that it "can change spuriously" - so guard
    * the division here too rather than relying only on the init-time
    * gate. Returning 1.0 leaves the ratio untouched, which degrades to
    * "no rate control" instead of feeding inf/NaN into src_ratio_curr. */
   if (half_size <= 0)
   {
      audio_st->free_samples_buf[write_idx] = avail;
      audio_st->cached_rate_adjust          = 1.0;
      audio_st->samples_since_drc           = 0;
      return 1.0;
   }

   delta_mid              = avail - half_size;
   direction              = (double)delta_mid / half_size;
   /* Held by audio alone, the device sits full because the write waits
    * for room in it: one clock, and the overfill the controller reads
    * is the blocking write working, not a rate to correct. Corrected,
    * it ran the core up to the whole delta fast and the audio as much
    * sharp. Only once the write is seen waiting - a present that blocks
    * whatever the vsync setting says is a second clock, and there the
    * controller holds the fill at its setpoint, short of any wait - and
    * only that side: a device running emptier than the setpoint is
    * still a core falling behind. Inline, the write waits when the
    * room is less than this batch will need; on the threaded pipeline
    * the publish says so itself. */
   if (     direction < 0.0
         && (retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
            & AUDIO_SNAP_AUDIO_PACED))
   {
      bool held = audio_st->pipe_threaded
         ? (retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
               & AUDIO_SNAP_WRITER_HELD) != 0
         : (double)avail < (double)(samples / 2) * audio_st->src_ratio_orig
               * audio_driver_dev_frame_bytes(audio_st);
      if (held)
         direction = 0.0;
   }
   /* Scale rate_control_delta inversely with the resampling ratio
    * so the effective loop gain stays constant regardless of output
    * sample rate (e.g. 96 kHz+).  Without this, high ratios amplify
    * the correction and the controller oscillates, causing audible
    * volume pumping.
    *
    * Only scale down (ratio > 1.0).  At sub-unity ratios the original
    * delta is already well-tuned and dividing by a fraction would
    * over-amplify corrections. */
   effective_delta        = (audio_st->src_ratio_orig > 1.0)
         ? audio_st->rate_control_delta / audio_st->src_ratio_orig
         : audio_st->rate_control_delta;
   rate_adjust            = 1.0 + effective_delta * direction;

   /* The sink estimate sees rate control's own corrections, so that a
    * constant one migrates into the bias and the fill re-centres. */
   rate_adjust *= audio_driver_sink_bias(audio_st);

   audio_st->free_samples_buf[write_idx] = avail;
   audio_st->cached_rate_adjust          = rate_adjust;
   audio_st->samples_since_drc           = 0;
   return rate_adjust;
}

/* The sink rate estimate.
 *
 * Two counts against the host clock: frames the device consumed, and
 * frames the frontend offered with the resampling ratio divided out,
 * so that sum is what the source produced at the nominal rate. Their
 * ratio over enough time is the two clocks' offset - a crystal is off
 * by tens of parts per million, a bad one by a few hundred - and is
 * applied as a bias on resampling: the slow, integral term beside rate
 * control's fast, proportional one, and the only correction with rate
 * control off.
 *
 * The counts are read in windows of AUDIO_SINK_WINDOW_USEC. A window
 * measures the clocks only if both sides were at rate over it: the
 * device within two percent (a pause, a stall, a driver that stopped
 * consuming), the source within the band a bias could correct (a core
 * warming up after load, or the main thread held for some tens of
 * milliseconds, is a source a percent slow with the device at rate),
 * and nothing dropped before it could be offered. Other windows are
 * left out. The kept windows are summed for the whole session, so a
 * device that counts in whole periods - 480 frames on a shared WASAPI
 * engine, 2500 ppm of noise in one window - averages out; the sums
 * open on the second kept window in a row, so a slow start is not in
 * them. Every AUDIO_SINK_BASELINE_USEC of summed time the bias is set
 * from the ratio; a ratio past AUDIO_SINK_BIAS_PLAUSIBLE - five times
 * the worst plausible crystal - is not a clock and is refused, said once
 * with both sides so the line explains which one moved. With a
 * blocking writer the source follows the device and no bias applies.
 *
 * The windows close on the thread that counts the source: after each
 * write on the frame-synchronous path, after each publish on the
 * threaded pipeline, where the count is what entered the ring - whole
 * publishes, less the change in what the ring holds - what it holds
 * is offered but still ahead of the device - and with nothing it
 * refused in the measure. Closed on the consumer instead, a window
 * held a fraction of a burst either way, thousands of parts per
 * million of phase noise against a band of five hundred. */
#define AUDIO_SINK_BIAS_PLAUSIBLE   0.0005

/* How far the bias may go where the pipe steers it - the threaded
 * pipeline with rate control off - and nothing else can hold the fill.
 * There the difference is not only two crystals: a core whose audio
 * keeps its own clock, such as an NTSC game's 59.94 Hz timing in a
 * 60 or 120 fps mode, is a thousand parts per million off the device,
 * and refused at the crystal bound the pipe ran dry every eight
 * seconds for good. Rate control's default delta: half a percent,
 * under nine cents of pitch at the most, under two at a thousand. */
#define AUDIO_SINK_STEER_MAX        0.005

/* The least drift, as a fraction of the rate, that says an underrun on
 * the steered pipe was the clocks and not a late core: a late core
 * leaves the fill level until the frame that is late, and two crystals
 * are a few tens of parts per million at the most. */
#define AUDIO_SINK_DRIFT_MIN        0.0001

/* A drift no crystal makes: with the steered pipe's first bias not yet
 * set, the core's thread sets it from the line as soon as it reads
 * this much, rather than waiting for the cushion to run out first. At
 * a thousand parts per million that was one silence, eight seconds in,
 * every session. */
#define AUDIO_SINK_DRIFT_EARLY      0.0002
#define AUDIO_SINK_DEVICE_BAND      0.02
/* A window's own source band - a few milliseconds of the closing
 * publish's lateness in a window of seconds - and the windows before
 * the current one over which the band a bias could correct is judged. */
#ifndef AUDIO_SINK_WINDOW_BAND
#define AUDIO_SINK_WINDOW_BAND      0.002
#endif
#define AUDIO_SINK_BAND_WINDOWS     4
/* Overridable so a harness running in real time can run them short. */
#ifndef AUDIO_SINK_BASELINE_USEC
#define AUDIO_SINK_BASELINE_USEC    30000000
#endif
#ifndef AUDIO_SINK_WINDOW_USEC
#define AUDIO_SINK_WINDOW_USEC      4000000
#endif

/* A publish, on the thread that makes it: what entered the ring, and what
 * a full one refused, in core frames */
static INLINE void audio_driver_sink_count(audio_driver_state_t *audio_st,
      size_t entered, size_t refused)
{
   audio_st->sink_offered += (double)entered * audio_st->src_ratio_orig;
   if (refused)
      audio_st->sink_refused += (double)refused * audio_st->src_ratio_orig;
}

/* Whether the bias follows the pipe's fill: the pipe is between the two
 * clocks and nothing else holds it (audio_driver_sink_steer()) */
static INLINE bool audio_driver_sink_steered(audio_driver_state_t *audio_st)
{
#ifdef HAVE_THREADS
   return   audio_st->pipe_threaded
         && (AUDIO_FLAGS_GET(audio_st)
            & (AUDIO_FLAG_CONTROL | AUDIO_FLAG_NONBLOCK)) == AUDIO_FLAG_NONBLOCK;
#else
   return false;
#endif
}

/* What the pipe ring holds, in nominal device frames; 0 off the
 * threaded pipeline. Read on the producer's side of the ring. */
static double audio_driver_sink_pipe_frames(audio_driver_state_t *audio_st)
{
#ifdef HAVE_THREADS
   if (audio_st->pipe_threaded && audio_st->pipe_frame_bytes)
      return (double)retro_spsc_read_avail(&audio_st->pipe_ring)
            / audio_st->pipe_frame_bytes * audio_st->src_ratio_orig;
#endif
   return 0.0;
}

/* What the device's buffer holds, in device frames: its size less its
 * free space; 0 where the driver reports neither. */
static double audio_driver_sink_device_frames(audio_driver_state_t *audio_st)
{
   const audio_driver_t *audio = audio_st->current_audio;
   if (audio && audio->write_avail && audio_st->buffer_size && audio_st->context_audio_data)
   {
      size_t frame_bytes = audio_driver_dev_frame_bytes(audio_st);
      size_t avail       = audio->write_avail(audio_st->context_audio_data);
      if (avail > audio_st->buffer_size)
         avail = audio_st->buffer_size;
      return (double)(audio_st->buffer_size - avail) / (double)frame_bytes;
   }
   return 0.0;
}

static void audio_driver_sink_mark(audio_driver_state_t *audio_st,
      audio_sink_mark_t *m, uint64_t consumed, uint64_t consumed_alt)
{
   m->offered      = audio_st->sink_offered;
   m->refused      = audio_st->sink_refused;
   m->consumed     = consumed;
   m->consumed_alt = consumed_alt;
   m->pipe         = audio_driver_sink_pipe_frames(audio_st);
   m->device       = audio_driver_sink_device_frames(audio_st);
}

static INLINE double audio_driver_sink_ppm(double count, double nominal)
{
   return (count / nominal - 1.0) * 1e6;
}

static void audio_driver_sink_log_refused(audio_driver_state_t *audio_st,
      unsigned rate, double dev_ppm, double src_ppm, double ratio_ppm, unsigned flag)
{
   const char *why;
   double band = AUDIO_SINK_BIAS_PLAUSIBLE * 1e6;
   if (audio_st->sink_warned & flag)
      return;
   audio_st->sink_warned |= flag;
   if (fabs(dev_ppm) <= band && fabs(src_ppm) > band)
      why = "The source rate is outside the expected range";
   else if (fabs(src_ppm) <= band && fabs(dev_ppm) > band)
      why = "The device rate is outside the expected range";
   else
      why = "The source and device rates differ too much for clock drift alone";
   RARCH_WARN("[Audio] Sink rate: %s. Skipping resampling adjustment for this measurement. "
         "Driver \"%s\", expected %u Hz, device %+.0f ppm, source %+.0f ppm, device/source ratio %+.0f ppm.\n",
         why, audio_driver_get_ident(), rate, dev_ppm, src_ppm, ratio_ppm);
}

/* Closes the window that has just ended. */
static void audio_driver_sink_window(audio_driver_state_t *audio_st,
      int64_t now_usec, uint64_t consumed, uint64_t consumed_alt,
      unsigned rate)
{
   audio_sink_mark_t *at = &audio_st->sink_at_window;
   int64_t  wdt      = now_usec - (audio_st->sink_window_at - AUDIO_SINK_WINDOW_USEC);
   double   nominal  = (double)rate * (double)wdt / 1e6;
   /* The source's count is what was offered less what the pipe and
    * the device's buffer took in over the window: what they hold now
    * was offered but is not yet consumed, and what they gave up was
    * offered earlier. Otherwise the pipe primed to its target and the
    * device filled from empty read as a source slow by that much for
    * the whole baseline - a 64 ms buffer, 2000 ppm over thirty
    * seconds, refused. */
   double   pipe_now = audio_driver_sink_pipe_frames(audio_st);
   double   dev_now  = audio_driver_sink_device_frames(audio_st);
   /* What left the pipe left it at the bias in force: where the pipe's
    * fill steers it, that is up to half a percent, and it has to be taken
    * back for the count to be a clock's. Left in, a bias past
    * AUDIO_SINK_WINDOW_BAND put every window out of its own band, and
    * nothing corrected it again. */
   bool     steered  = audio_driver_sink_steered(audio_st);
   double   entered  = audio_st->sink_offered - at->offered;
   double   offered  = (entered - (pipe_now - at->pipe))
         * (steered ? audio_st->sink_bias : 1.0) - (dev_now - at->device);
   /* The source's own rate, for the overlay: with the pipe between the
    * clocks what leaves it follows the device, so it is what was
    * published, taken or not */
   double   produced = steered
         ? entered + (audio_st->sink_refused - at->refused) : offered;
   double   taken    = consumed >= at->consumed ? (double)(consumed - at->consumed) : 0.0;
   bool     kept, device_ok, window_ok;

   /* What the driver's own approximation would have said over the
    * same window, where it has one. Nothing is decided from it; it is
    * reported, so that what the approximation costs on real hardware
    * is a number someone can read rather than an argument. */
   if (consumed_alt || at->consumed_alt)
   {
      double taken_alt = consumed_alt >= at->consumed_alt
            ? (double)(consumed_alt - at->consumed_alt) : 0.0;
      if (taken > 0.0)
         audio_st->sink_alt_ppm = (taken_alt / taken - 1.0) * 1e6;
   }

   audio_st->sink_window_at = now_usec + AUDIO_SINK_WINDOW_USEC;
   audio_driver_sink_mark(audio_st, at, consumed, consumed_alt);
   if (nominal <= 0.0)
      return;

   /* The source's band, in two parts. The window on its own must be
    * within AUDIO_SINK_WINDOW_BAND: a stall of tens of milliseconds
    * is a percent or more of a window and is out, while the lateness
    * of the closing publish - a few milliseconds of the core's run
    * time, which the next window carries back - is not. Windows that
    * pass are then judged together with the last few: the sum must be
    * within the band a bias could correct, the lateness having
    * cancelled over them. */
   device_ok = fabs(taken / nominal - 1.0) <= AUDIO_SINK_DEVICE_BAND;
   kept      = device_ok && fabs(offered / nominal - 1.0) <= AUDIO_SINK_WINDOW_BAND;
   window_ok = kept;
   if (kept)
   {
      /* The last few windows within their own bands, kept or not by
       * the sum test, tile the time before this one: a publish a
       * stall pushed across a window boundary is short in one window
       * and long in the next, and only the pair sums to the clock. A
       * window outside its own band - a pause, a dry spell - is not
       * in the ring: it would fail every sum for the next few windows
       * whatever they measured. */
      int64_t  span = wdt;
      double   sum  = offered;
      double   took = taken;
      unsigned i;
      for (i = 0; i < AUDIO_SINK_BAND_WINDOWS; i++)
      {
         span += audio_st->sink_recent_usec[i];
         sum  += audio_st->sink_recent_offered[i];
         took += audio_st->sink_recent_consumed[i];
      }
      audio_st->sink_recent_usec[audio_st->sink_recent_head]     = wdt;
      audio_st->sink_recent_offered[audio_st->sink_recent_head]  = offered;
      audio_st->sink_recent_consumed[audio_st->sink_recent_head] = taken;
      audio_st->sink_recent_head = (audio_st->sink_recent_head + 1) % AUDIO_SINK_BAND_WINDOWS;
      /* The source within the band a bias could correct, and the
       * ratio itself within it: the ratio carries rate control's
       * adjustment, which is the point - a steady one migrates into
       * the bias - but a window in which rate control sat at its
       * bound, filling a buffer or a pipe, is not a clock. */
      if (kept)
         kept = fabs(sum / ((double)rate * (double)span / 1e6) - 1.0) <= AUDIO_SINK_BIAS_PLAUSIBLE
             && sum > 0.0
             && fabs(took / sum - 1.0) <= AUDIO_SINK_BIAS_PLAUSIBLE;
   }
   else if (!device_ok)
   {
      /* A dry spell or a stalled device: the time before it cannot be
       * bridged, and its own window is no measure of either clock. */
      memset(audio_st->sink_recent_usec,     0, sizeof(audio_st->sink_recent_usec));
      memset(audio_st->sink_recent_offered,  0, sizeof(audio_st->sink_recent_offered));
      memset(audio_st->sink_recent_consumed, 0, sizeof(audio_st->sink_recent_consumed));
      audio_st->sink_recent_head = 0;
   }

   if (kept)
   {
      audio_st->sink_discarded = 0;
      if (audio_st->sink_settled < 2)
         audio_st->sink_settled++;
      /* The windows left out since the last kept one come in with
       * this one when, taken together with it, they read as the clock
       * - a publish a stall pushed across a boundary is short in one
       * window and long in the next, and only the pair sums to the
       * rate; leaving out the short half alone biased the sums by the
       * shift. A pause, a stall the source did not make up, or a slow
       * start read as a slow source over the pending span, and stay
       * out: the device steady through them is not enough, the
       * source has to have been too. */
      audio_st->sink_kept.usec     += wdt;
      audio_st->sink_kept.offered  += offered;
      audio_st->sink_kept.consumed += taken;
      audio_st->sink_kept.produced += produced;
      if (!audio_st->sink_pending_broken && audio_st->sink_pending.usec > 0)
      {
         double span = (double)(audio_st->sink_pending.usec + wdt);
         double sum  = audio_st->sink_pending.offered + offered;
         double took = audio_st->sink_pending.consumed + taken;
         if (   fabs(sum / ((double)rate * span / 1e6) - 1.0) <= AUDIO_SINK_BIAS_PLAUSIBLE
             && sum > 0.0
             && fabs(took / sum - 1.0) <= AUDIO_SINK_BIAS_PLAUSIBLE)
         {
            audio_st->sink_kept.usec     += audio_st->sink_pending.usec;
            audio_st->sink_kept.offered  += audio_st->sink_pending.offered;
            audio_st->sink_kept.consumed += audio_st->sink_pending.consumed;
            audio_st->sink_kept.produced += audio_st->sink_pending.produced;
         }
      }
      memset(&audio_st->sink_pending, 0, sizeof(audio_st->sink_pending));
      audio_st->sink_pending_broken = false;
   }
   else
   {
      audio_st->sink_discarded++;
      /* Before the sums stand, a left-out window restarts them: a slow
       * start is not to be in them. After, it is just left out. */
      if (audio_st->sink_settled < 2)
      {
         audio_st->sink_settled = 0;
         memset(&audio_st->sink_kept, 0, sizeof(audio_st->sink_kept));
      }
      if (device_ok)
      {
         audio_st->sink_pending.usec     += wdt;
         audio_st->sink_pending.offered  += offered;
         audio_st->sink_pending.consumed += taken;
         audio_st->sink_pending.produced += produced;
      }
      else
      {
         /* Nothing before a dry spell is carried past it, and nothing
          * after it merges into the sums: the pending sum from here
          * is for the rates shown only, until the next kept window
          * drops it. */
         audio_st->sink_pending.usec     = wdt;
         audio_st->sink_pending.offered  = offered;
         audio_st->sink_pending.consumed = taken;
         audio_st->sink_pending.produced = produced;
         audio_st->sink_pending_broken   = true;
      }
   }

   /* The pipe's fill over this window, for the line the bias is
    * steered by. A window outside its own bands - a pause, a stall - or
    * one the device ran dry in, after which the pipe primes again,
    * starts the line over. The sums' test of the ratio is not asked:
    * that ratio is the bias itself here, at its bound included. */
   if (audio_st->sink_fill.n)
   {
      audio_sink_fill_t *fill = &audio_st->sink_fill;
      const audio_driver_t *audio = audio_st->current_audio;
      size_t underruns = (audio && audio->underruns && audio_st->context_audio_data)
            ? audio->underruns(audio_st->context_audio_data) : 0;
      /* With what a full ring refused on top, the line goes on where the
       * ring no longer can */
      double held      = fill->sum / (double)fill->n;
      double ring      = fill->sum_ring / (double)fill->n;
#ifdef HAVE_THREADS
      int    slack     = retro_atomic_load_acquire_int(&audio_st->pipe_late_slack_passes);
      if (slack != fill->slack_seen)
      {
         /* A cushion grown since: a new fill to hold, and a new line */
         fill->slack_seen = slack;
         fill->ref        = 0.0;
         fill->points     = 0;
      }
#endif
      if (!window_ok || underruns != fill->underruns)
         fill->points  = 0;
      else
      {
         double t;
         if (!fill->points)
         {
            fill->t0 = now_usec;
            fill->st = fill->sy = fill->stt = fill->sty = 0.0;
         }
         t          = (double)(now_usec - fill->t0) / 1e6;
         fill->st  += t;
         fill->sy  += held;
         fill->stt += t * t;
         fill->sty += t * held;
         fill->last = ring;
         fill->points++;
         if (!(fill->ref > 0.0))
            fill->ref = ring;
      }
      fill->underruns = underruns;
      fill->sum       = 0.0;
      fill->sum_ring  = 0.0;
      fill->n         = 0;
   }

   /* The rates shown: the sums where they stand, the windows left out
    * meanwhile where they do not, so the overlay has them from the
    * first window and shows a source off the band while it is. */
   {
      const audio_sink_sum_t *sum = audio_st->sink_kept.usec > 0
            ? &audio_st->sink_kept : &audio_st->sink_pending;
      if (sum->usec > 0)
      {
         audio_st->sink_rate_hz   = sum->consumed * 1e6 / (double)sum->usec;
         audio_st->sink_source_hz = sum->produced * 1e6 / (double)sum->usec;
      }
   }

   /* A source off the band for a baseline's worth with nothing summed
    * is said so once: with audio sync off that is its clock. */
   if (     audio_st->sink_kept.usec == 0
         && audio_st->sink_pending.usec >= AUDIO_SINK_BASELINE_USEC)
   {
      double dev_ppm = audio_driver_sink_ppm(audio_st->sink_rate_hz, (double)rate);
      audio_driver_sink_log_refused(audio_st, rate, dev_ppm,
            audio_driver_sink_ppm(audio_st->sink_source_hz, (double)rate),
            audio_driver_sink_ppm(audio_st->sink_rate_hz, audio_st->sink_source_hz),
            fabs(dev_ppm) > AUDIO_SINK_BIAS_PLAUSIBLE * 1e6
               ? AUDIO_SINK_WARNED_IMPLAUSIBLE : AUDIO_SINK_WARNED_UNSETTLED);
   }
}

#ifdef HAVE_THREADS
/* The bias on the threaded pipeline with rate control off, from what
 * the pipe holds.
 *
 * The pipe takes up whatever the two clocks differ by: frames the core
 * published and the device has not yet asked for stay in it, so over
 * any window what leaves it is what the device consumed, and the two
 * counts agree whatever the clocks do. The difference is the fill's
 * slope. With rate control on, that slope is rate control's to remove
 * and its adjustment is what the counts show; with it off nothing
 * removes it, the pipe runs down to an underrun or up to a full ring,
 * and the counts never say so.
 *
 * So the bias is moved by the slope of the line through the fills of
 * the windows since it was last set, which is the clocks' difference
 * as the present bias leaves it, and by half of what the newest fill
 * is off the fill the pipe started with, over a baseline, so that what
 * ran down before the slope was known is put back. A difference past
 * AUDIO_SINK_STEER_MAX is not one a bias should take up, and is
 * refused; the pull on top stays inside it.
 *
 * False for too short a line: three windows at least. */
static bool audio_driver_sink_steer(audio_driver_state_t *audio_st,
      unsigned rate, double *bias)
{
   audio_sink_fill_t *fill = &audio_st->sink_fill;
   double n, d, slope, r;

   if (fill->points < 3 || !(fill->ref > 0.0))
      return false;
   n     = (double)fill->points;
   d     = n * fill->stt - fill->st * fill->st;
   if (!(d > 0.0))
      return false;
   slope = (n * fill->sty - fill->st * fill->sy) / d;
   r     = audio_st->sink_bias * (1.0 - slope / (double)rate);
   if (fabs(r - 1.0) > AUDIO_SINK_STEER_MAX)
   {
      *bias = r;
      return true;
   }
   r    *= 1.0 - 0.5 * (fill->last - fill->ref)
         / ((double)rate * (double)AUDIO_SINK_BASELINE_USEC / 1e6);
   if (r > 1.0 + AUDIO_SINK_STEER_MAX)
      r  = 1.0 + AUDIO_SINK_STEER_MAX;
   else if (r < 1.0 - AUDIO_SINK_STEER_MAX)
      r  = 1.0 - AUDIO_SINK_STEER_MAX;
   *bias = r;
   return true;
}
#endif

/* Sets the bias from the sums, every baseline's worth of summed time. */
static void audio_driver_sink_apply(audio_driver_state_t *audio_st,
      int64_t now_usec, unsigned rate)
{
   double r;
   bool steered = false;
#ifdef HAVE_THREADS
   /* With the pipe between the clocks and nothing else steering it,
    * the bias follows the pipe's fill. The first setting does not wait
    * out a baseline: what the pipe holds is what there is to lose
    * before it, and four windows already say which way it is going. */
   steered = audio_driver_sink_steered(audio_st);
   if (steered && !audio_st->sink_applied && audio_st->sink_fill.points >= 4)
      audio_st->sink_apply_at = now_usec;
#endif
   if (!steered && audio_st->sink_kept.usec < AUDIO_SINK_BASELINE_USEC)
      return;
   if (now_usec < audio_st->sink_apply_at)
      return;
   audio_st->sink_apply_at = now_usec + AUDIO_SINK_BASELINE_USEC;

   if (!(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK))
   {
      if (!audio_st->sink_applied++)
         RARCH_LOG("[Audio] Sink rate: the device takes %.1f Hz against the host clock (%+.0f ppm of %u); the writer blocks, so the source follows the device and resampling is not biased.\n",
               audio_st->sink_rate_hz,
               audio_driver_sink_ppm(audio_st->sink_rate_hz, (double)rate), rate);
      return;
   }

   r = audio_st->sink_kept.offered > 0.0
         ? audio_st->sink_kept.consumed / audio_st->sink_kept.offered
         : audio_st->sink_bias;
#ifdef HAVE_THREADS
   /* The line starts again from each setting, and a line too short
    * yet is asked for a window on. */
   if (steered)
   {
      if (!audio_driver_sink_steer(audio_st, rate, &r))
      {
         audio_st->sink_apply_at = now_usec + AUDIO_SINK_WINDOW_USEC;
         return;
      }
      if (audio_st->sink_fill.points > 4)
         audio_st->sink_fill.settled = true;
      audio_st->sink_fill.points = 0;
   }
#endif
   /* Steered by the pipe, to the steering's bound; from the sums,
    * the crystals' */
   if (fabs(r - 1.0) > (steered ? AUDIO_SINK_STEER_MAX : AUDIO_SINK_BIAS_PLAUSIBLE))
   {
      audio_driver_sink_log_refused(audio_st, rate,
            audio_driver_sink_ppm(audio_st->sink_rate_hz, (double)rate),
            audio_driver_sink_ppm(audio_st->sink_source_hz, (double)rate),
            (r - 1.0) * 1e6, AUDIO_SINK_WARNED_IMPLAUSIBLE);
      return;
   }
   /* A correction every thirty seconds holds only a buffer that lasts
    * thirty seconds of the mismatch it corrects. Steered by the pipe,
    * the pipe is that buffer. */
   if (     !steered
         && !(audio_st->sink_warned & AUDIO_SINK_WARNED_TOO_SLOW)
         && audio_st->buffer_size > 0 && fabs(r - 1.0) > 0.0)
   {
      size_t frame_bytes = audio_driver_dev_frame_bytes(audio_st);
      double buffer_sec  = (double)audio_st->buffer_size / (double)frame_bytes / (double)rate;
      double drain_sec   = (buffer_sec * 0.5) / fabs(r - 1.0);
      if (drain_sec < (double)AUDIO_SINK_BASELINE_USEC / 1e6)
      {
         audio_st->sink_warned |= AUDIO_SINK_WARNED_TOO_SLOW;
         RARCH_WARN("[Audio] Sink rate: the device and the source differ by %+.0f ppm, which empties half of this driver's %.1f ms buffer in %.0f s - sooner than the %.0f s it takes to measure and apply a correction. The correction cannot hold a buffer this small: turn on Audio Rate Control, which works every frame, or raise Audio Latency.\n",
               (r - 1.0) * 1e6, buffer_sec * 1000.0, drain_sec,
               (double)AUDIO_SINK_BASELINE_USEC / 1e6);
      }
   }

   audio_st->sink_bias = r;
   retro_atomic_store_release_int(&audio_st->sink_bias_q, (int)((r - 1.0) * 1e8));
   audio_st->sink_applied++;
   /* The first application is logged; the rest are on the overlay. A
    * line every thirty seconds of play is a stall the loop does not
    * need. */
   if (audio_st->sink_applied == 1)
      RARCH_LOG("[Audio] Sink rate: the device takes %.1f Hz against the host clock (%+.0f ppm of %u) and the source produces %.1f Hz (%+.0f ppm) over %.0f s summed, %.0f s in; resampling biased by %+.0f ppm.\n",
         audio_st->sink_rate_hz, audio_driver_sink_ppm(audio_st->sink_rate_hz, (double)rate), rate,
         audio_st->sink_source_hz, audio_driver_sink_ppm(audio_st->sink_source_hz, (double)rate),
         (double)audio_st->sink_kept.usec / 1e6,
         (double)(now_usec - audio_st->sink_started) / 1e6,
         (audio_st->sink_bias - 1.0) * 1e6);
}

/* Refused frames: the driver took less than was offered. Said once, on
 * the thread that writes, whose counts these are and whose warn-once
 * word sink_warned_flush is. The estimator keeps the other one: on the
 * threaded pipeline it runs on the core's thread, and this runs on the
 * audio thread. */
static void audio_driver_sink_refused(audio_driver_state_t *audio_st)
{
   uint64_t offered  = audio_st->sink_offered_raw;
   uint64_t accepted = audio_st->sink_accepted;
   bool     took     = accepted > audio_st->sink_accepted_seen;
   audio_st->sink_accepted_seen = accepted;
   if (took && !retro_atomic_load_acquire_int(&audio_st->underruns_based))
   {
      /* The first frames the device took since the stream was reset:
       * the overlay's figures start here */
      const audio_driver_t *audio  = audio_st->current_audio;
      audio_st->underruns_base     = audio->underruns
            ? audio->underruns(audio_st->context_audio_data) : 0;
      audio_st->free_samples_count = 0;
      retro_atomic_store_release_int(&audio_st->underruns_based, 1);
   }
   if (     (audio_st->sink_warned_flush & AUDIO_SINK_WARNED_DROPPED)
         || !(retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
            & AUDIO_SNAP_SINK_EST))
      return;
   if (audio_st->pipe_pending_bytes)
   {
      size_t fb = audio_driver_dev_frame_bytes(audio_st);
      accepted += (audio_st->pipe_pending_bytes + fb - 1) / fb;
   }
   if (offered > 48000 * 30 && accepted < offered && (offered - accepted) * 1000 > offered)
   {
      audio_st->sink_warned_flush |= AUDIO_SINK_WARNED_DROPPED;
      RARCH_WARN("[Audio] The driver refused %.2f%% of the audio offered: it is being dropped, most likely a buffer smaller than what the core delivers per frame with audio sync off.\n",
            100.0 * (double)(offered - accepted) / (double)offered);
   }
}

/**
 * audio_driver_sink_update:
 *
 * Runs on the thread that flushes, after each write; see the note at
 * AUDIO_SINK_BIAS_PLAUSIBLE. now_usec is a parameter so the harness can
 * drive the clock.
 */
static void audio_driver_sink_update(audio_driver_state_t *audio_st,
      int64_t now_usec)
{
   uint64_t consumed;
   uint64_t consumed_alt;
   const audio_driver_t *audio = audio_st->current_audio;
   unsigned rate = audio_st->out_rate;

   if (!(retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
         & AUDIO_SNAP_SINK_EST))
   {
      /* Off means no bias, and no baseline: turning it back on
       * measures afresh. The overlay draws the rates while one is
       * known; with the option off there is none. */
      audio_st->sink_bias = 1.0;
      retro_atomic_store_release_int(&audio_st->sink_bias_q, 0);
      audio_st->sink_started   = 0;
      audio_st->sink_applied   = 0;
      audio_st->sink_rate_hz   = 0.0;
      audio_st->sink_source_hz = 0.0;
      return;
   }

   if (!audio || !audio->frames_consumed || !rate)
      return;

   /* Once a window: this runs after every write, and frames_consumed()
    * is not always a cheap read. */
   if (audio_st->sink_started && now_usec < audio_st->sink_window_at)
      return;

   consumed     = audio->frames_consumed(audio_st->context_audio_data);
   consumed_alt = audio->frames_consumed_fallback
         ? audio->frames_consumed_fallback(audio_st->context_audio_data) : 0;

   if (!audio_st->sink_started)
   {
      audio_st->sink_started   = now_usec;
      audio_st->sink_window_at = now_usec + AUDIO_SINK_WINDOW_USEC;
      audio_st->sink_apply_at  = now_usec + AUDIO_SINK_BASELINE_USEC;
      audio_st->sink_settled   = 0;
      audio_st->sink_discarded = 0;
      memset(&audio_st->sink_kept,    0, sizeof(audio_st->sink_kept));
      memset(&audio_st->sink_pending, 0, sizeof(audio_st->sink_pending));
      memset(&audio_st->sink_fill,    0, sizeof(audio_st->sink_fill));
      audio_st->sink_pending_broken = false;
      memset(audio_st->sink_recent_usec,     0, sizeof(audio_st->sink_recent_usec));
      memset(audio_st->sink_recent_offered,  0, sizeof(audio_st->sink_recent_offered));
      memset(audio_st->sink_recent_consumed, 0, sizeof(audio_st->sink_recent_consumed));
      audio_st->sink_recent_head = 0;
      audio_driver_sink_mark(audio_st, &audio_st->sink_at_window,
            consumed, consumed_alt);
      return;
   }

   audio_driver_sink_window(audio_st, now_usec, consumed, consumed_alt, rate);

   audio_driver_sink_apply(audio_st, now_usec, rate);
}

/* audio_driver_sink_update() from the write paths, without a clock
 * read while the open window has time left: that is told from a mark,
 * and the clock is read for the update that closes the window. With
 * the estimate off there is no window and no reading. */
#ifdef HAVE_THREADS
/* The steered pipe's drift after this publish, for the consumer to read
 * at an underrun, and the bias set from it where the consumer asked.
 * The line through the windows so far, with the window under way as one
 * more point once it holds a quarter of a second of fills: at a
 * thousand parts per million the cushion runs out a little past two
 * windows in, and the first is priming, so the finished windows alone
 * hold one point when it does. Fills are taken at the same point of
 * every frame, so a partial window's mean is no noisier than a whole
 * one's, only shorter. A finished window stands at its close and its
 * mean half a window before it; the partial one is put where its mean
 * is, plus that half, so the line sees the two alike. Core's thread,
 * which owns the estimate. */
static void audio_driver_sink_drift(audio_driver_state_t *audio_st,
      int64_t since)
{
   audio_sink_fill_t *fill = &audio_st->sink_fill;
   int64_t start     = audio_st->sink_window_at - AUDIO_SINK_WINDOW_USEC;
   double  drift     = 0.0;
   int     q         = 0;
   if (     (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_CONTROL)
         || !audio_st->out_rate)
      return;
   /* Once a whole baseline has set the bias the two clocks are known, and
    * they do not change: a line of a window and a bit that moves then is
    * frames the core lost or was late with. An underrun is a late core's
    * from here on, and what the clocks still differ by the steering's. */
   if (!fill->settled && fill->points >= 1 && since >= 250000 && fill->n)
   {
      double t  = (double)(start + since / 2 + AUDIO_SINK_WINDOW_USEC / 2
            - fill->t0) / 1e6;
      double y  = fill->sum / (double)fill->n;
      double n  = (double)fill->points + 1.0;
      double st = fill->st + t, sy = fill->sy + y;
      double d  = n * (fill->stt + t * t) - st * st;
      if (d > 0.0)
      {
         drift = ((n * (fill->sty + t * y) - st * sy) / d)
               / (double)audio_st->out_rate;
         if (drift >  0.05) drift =  0.05;
         if (drift < -0.05) drift = -0.05;
         q     = (int)(drift * 1e8);
      }
   }
   retro_atomic_store_release_int(&audio_st->sink_drift_q, q);

   /* The consumer found the pipe dry with the line moving: the clocks.
    * Or, before the first bias, the line already reads a drift no
    * crystal makes. The bias from the drift, now, and a new line from
    * here; the steering refines it from the next one. */
   /* Past the steering's bound it is refused here too, as
    * audio_driver_sink_apply() refuses it - not clamped to the bound
    * and set. */
   if (fabs(drift) > AUDIO_SINK_STEER_MAX)
      q = 0;
   if (    (   retro_atomic_load_acquire_int(&audio_st->sink_drift_take)
            && retro_atomic_fetch_and_int(&audio_st->sink_drift_take, 0)
            && q)
        || (   !audio_st->sink_applied
            && (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK)
            /* before any underrun: a pipe primed again after one jumps,
             * and a line across the jumps reads the drift low */
            && !retro_atomic_load_acquire_int(&audio_st->sink_drift_underruns)
            && (q >= (int)(AUDIO_SINK_DRIFT_EARLY * 1e8)
             || q <= -(int)(AUDIO_SINK_DRIFT_EARLY * 1e8))
            /* A short line reads a steep slope a little low: well inside
             * the bound only, so a drift past it is not taken early at
             * the low reading. The steering takes the rest, or refuses
             * it. */
            && fabs(drift) <= AUDIO_SINK_STEER_MAX * 0.8))
   {
      double r = audio_st->sink_bias * (1.0 - drift);
      if (r > 1.0 + AUDIO_SINK_STEER_MAX)
         r = 1.0 + AUDIO_SINK_STEER_MAX;
      else if (r < 1.0 - AUDIO_SINK_STEER_MAX)
         r = 1.0 - AUDIO_SINK_STEER_MAX;
      audio_st->sink_bias = r;
      retro_atomic_store_release_int(&audio_st->sink_bias_q, (int)((r - 1.0) * 1e8));
      audio_st->sink_applied++;
      audio_st->sink_apply_at = 0;
      fill->points = 0;
      retro_atomic_store_release_int(&audio_st->sink_drift_q, 0);
   }
}
#endif

static void audio_driver_sink_poll(audio_driver_state_t *audio_st)
{
   int64_t now_usec;

   if (!(retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
         & AUDIO_SNAP_SINK_EST))
   {
      audio_driver_sink_update(audio_st, 0);
      return;
   }
   if (audio_st->sink_started)
   {
      /* 0 for a span that is not: the mark's rate is not known yet,
       * and the clock decides */
      int64_t since = CPU_FEATURES_MARK_TO_USEC(
            CPU_FEATURES_MARK() - audio_st->sink_poll_mark);
#ifdef HAVE_THREADS
      /* What the pipe holds after this publish: the same point of every
       * frame, so the window's mean moves only as the clocks move it */
      if (audio_st->pipe_threaded)
      {
         double ring = audio_driver_sink_pipe_frames(audio_st);
         audio_st->sink_fill.sum_ring += ring;
         audio_st->sink_fill.sum      += ring + audio_st->sink_refused;
         audio_st->sink_fill.n++;
         audio_driver_sink_drift(audio_st, since);
      }
#endif
      if (since > 0 && since < audio_st->sink_poll_span)
         return;
   }
   now_usec = cpu_features_get_time_usec();
   audio_driver_sink_update(audio_st, now_usec);
   audio_st->sink_poll_mark = CPU_FEATURES_MARK_WITH(now_usec);
   audio_st->sink_poll_span = audio_st->sink_window_at - now_usec;
}

/* Parts per million by which the driver's own approximation of the
 * device's consumption differs from the clock it actually reads, over
 * the last window. Zero where a driver has only the one number. */
double audio_driver_get_sink_alt_ppm(void)
{
   return audio_driver_st.sink_alt_ppm;
}

/* The device's own clock against the rate the driver asked for, in
 * parts per million, where the driver can measure one. False until
 * there is an estimate, and for every driver that has no clock to
 * read. Nothing acts on this; it is shown beside the sink estimate so
 * the two can be compared on real hardware. */
bool audio_driver_get_device_clock_ppm(double *ppm)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   if (     !audio_st->current_audio
         || !audio_st->current_audio->device_clock_ppm
         || !audio_st->context_audio_data)
      return false;
   return audio_st->current_audio->device_clock_ppm(
         audio_st->context_audio_data, ppm);
}

double audio_driver_get_sink_rate_hz(double *bias, double *source_hz)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   if (bias)
      *bias = audio_st->sink_bias > 0.0 ? audio_st->sink_bias : 1.0;
   if (source_hz)
      *source_hz = audio_st->sink_source_hz;
   return audio_st->sink_rate_hz;
}

/**
 * audio_driver_update_drc_threshold:
 *
 * Recompute drc_threshold_int16s for the current sample rate / fps.
 * The threshold is one game-frame's worth of stereo int16 samples at
 * the core's input rate: (input_rate / fps) * 2.
 *
 * Called by audio_driver_init_internal once input rate is set, and
 * implicitly re-runs through it on every SET_SYSTEM_AV_INFO since
 * that envcall forces an audio driver reinit. So rate/fps changes
 * mid-session are picked up automatically.
 *
 * Uses video_state's av_info for fps. If fps is unset or implausibly
 * small (cold start before core load), falls back to
 * AUDIO_DRC_FALLBACK_FPS (60 Hz) so the menu audio path still has a
 * sensible threshold. The minimum threshold is floored at
 * AUDIO_DRC_MIN_THRESHOLD_INT16S to handle pathological rate/fps
 * combinations.
 **/
void audio_driver_update_drc_threshold(audio_driver_state_t *audio_st)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   double fps                     = (video_st->av_info.timing.fps > 1.0)
         ? video_st->av_info.timing.fps
         : AUDIO_DRC_FALLBACK_FPS;
   double input_rate              = (audio_st->input > 0.0f)
         ? audio_st->input
         : (double)config_get_ptr()->uints.audio_output_sample_rate;
   /* (samples per frame at the core's submission rate) * 2 channels.
    * Floor at AUDIO_DRC_MIN_THRESHOLD_INT16S so pathological inputs
    * don't push the threshold below ~10 ms worth of audio. */
   size_t threshold               = (size_t)floor(input_rate / fps) * 2;

   if (threshold < AUDIO_DRC_MIN_THRESHOLD_INT16S)
      threshold                   = AUDIO_DRC_MIN_THRESHOLD_INT16S;
   audio_st->drc_threshold_int16s = threshold;
}

/* Fast-forward "speedup" pitch tracking, shared by the float and the
 * deterministic s16 paths.  Measures the real wall-clock time between
 * flushes, keeps an exponential moving average of it over the last
 * AUDIO_FF_EXP_AVG_SAMPLES flushes, and returns a multiplier for the
 * resampler ratio so the audio time-stretches to track the actual output
 * speed rather than crackling or being muted.  The EMA smooths the estimate
 * so pitches stay recognizable and avoids time compression/decompression
 * every frame. The 1.0x interval is averaged too: batch sizes vary, and a
 * per-batch figure leaves pitch-preserving playback short of real time; see
 * https://en.wikipedia.org/wiki/Moving_average#Exponential_moving_average.
 *
 * The state (last_flush_time, avg_flush_delta, avg_expected_delta) lives on
 * audio_st and the arithmetic is identical regardless of caller, so it is
 * float/int16 agnostic: a session may move between the two paths
 * mid-fast-forward and the wall-clock series stays continuous.  The first
 * flush of a fast-forward seeds the averages at the configured fast-forward
 * ratio and returns its multiplier, and the measured speed takes over from
 * there; audio_driver_ff_mult_reset() arms that seed again once
 * fast-forward is released and at every pause, resume or jump fade, and
 * an interval past the average's window seeds it too, so idle time is
 * never read as one enormous flush interval.
 *
 * With the threaded pipeline the flush runs on the audio thread, whose
 * cadence is set by the device draining, not by the core: a flush
 * interval there is the previous ratio played back, and measuring it
 * would only confirm whatever the last multiplier was. The producer
 * measures instead, at frame boundaries on the core's thread,
 * and hands the result to the consumer in pipe_ff_mult_q16. */
/* Bound a resampler ratio against the capacity of the output scratch.
 *
 * Neither struct resampler_data nor struct resampler_data_int16 carries an
 * output-capacity field: every driver emits frames until its phase
 * accumulator runs out of input and writes them straight to data_out (see
 * the unbounded `while (resamp->time < phases)` loop in the sinc driver).
 * The caller therefore owns the bound.
 *
 * audio_driver_init_internal sizes both output scratches at
 * max_buffer_samples * AUDIO_MAX_RATIO * slowmotion_ratio samples, i.e. it
 * assumes the effective ratio never exceeds AUDIO_MAX_RATIO relative to a
 * full input batch.  But the effective ratio is a product -
 * src_ratio_orig (output rate / core rate) * the rate-control adjustment *
 * slowmotion_ratio * the fast-forward pitch multiplier - and only the last
 * factor is clamped to AUDIO_MAX_RATIO.  src_ratio_orig is taken straight
 * from the core's reported sample rate with no upper limit, so a core
 * declaring a low rate against a high output rate overruns the headroom on
 * its own; the fast-forward multiplier (which exceeds 1.0 whenever the core
 * runs slower than realtime with fast-forward held) multiplies on top.
 *
 * Clamping rather than asserting keeps the failure mode proportionate: an
 * over-range ratio only mistunes the output for as long as the condition
 * lasts, whereas letting it through writes past the end of a heap block.
 *
 * The worst-case output count is not ceil(input_frames * ratio).  The drivers
 * carry a phase accumulator between calls, and a call that begins with the
 * accumulator already below `phases` emits before it consumes, so a single
 * call can run ahead of the steady-state rate.  Measured across the sinc
 * float, sinc int16, CC int16 and nearest drivers, the overshoot is about one
 * input frame's worth of output at moderate ratios and grows with
 * accumulator drift at extreme ones (~64 frames at a ratio of 1177).
 *
 * Rather than model that, reserve 16 input frames' worth of output, which is
 * an order of magnitude more than any overshoot measured over the full ratio
 * range.  The reservation is proportional, so the absolute margin scales with
 * the buffer: ~470 frames at the default sizing, ~4700 at slowmotion_ratio
 * 10.  It still admits every ratio the buffer can physically hold - the
 * allocation supports 32 and this permits 31.5 - so a legitimate extreme such
 * as an 8 kHz core against 192 kHz output (ratio 24) passes unclamped. */
static double audio_driver_bound_ratio(double ratio,
      size_t input_frames, size_t capacity_frames)
{
   double max_ratio;

   if (input_frames == 0 || capacity_frames == 0)
      return ratio;

   max_ratio = (double)capacity_frames / (double)(input_frames + 16);

   return (ratio > max_ratio) ? max_ratio : ratio;
}

/* The ratio a flush resamples at, composed in one place: the current
 * ratio - rate control's adjustment and the sink bias in it - times
 * slow motion, times fast-forward's speedup multiplier where the
 * caller has one. The consumer's preflight and the flush itself use
 * this, so what is reserved is what is produced. The resampler bound
 * for that ratio is the same sixteen input frames' worth of overshoot
 * audio_driver_bound_ratio() reserves. */
/* The slowmotion ratio the main thread last published; the audio
 * side's counterpart to the setting, safe on any thread. */
static INLINE float audio_driver_snapshot_slowmotion(
      audio_driver_state_t *audio_st)
{
   float ratio;
   int   bits = retro_atomic_load_acquire_int(
         &audio_st->runloop_slowmotion_bits);
   memcpy(&ratio, &bits, sizeof(ratio));
   return ratio;
}

/* The fast-forward ratio the main thread last published, the
 * override's when one is active. Safe on any thread; the estimate's
 * seed must not read the runloop or the settings mid-submit. */
static INLINE float audio_driver_snapshot_ffratio(
      audio_driver_state_t *audio_st)
{
   float ratio;
   int   bits = retro_atomic_load_acquire_int(
         &audio_st->runloop_ffratio_bits);
   memcpy(&ratio, &bits, sizeof(ratio));
   return ratio;
}

static INLINE double audio_driver_effective_ratio(
      const audio_driver_state_t *audio_st, bool is_slowmotion,
      float slowmotion_ratio, double ff_mult)
{
   double ratio = audio_st->src_ratio_curr;
   if (is_slowmotion)
      ratio *= slowmotion_ratio;
   return ratio * ff_mult;
}

/* The most a flush of @input_frames can produce: what the inline
 * pipeline borrows from the driver, and the threaded pipe's room */
static INLINE size_t audio_driver_output_bound(double ratio, size_t input_frames)
{
   return (size_t)((double)(input_frames + 16) * ratio) + 1;
}

/* The inverse, for the threaded pipe and the span a lend cut short */

/* The inverse: the largest input frame count whose bound still fits in
 * output_frames. Not output_frames/ratio - the bound adds a resampler
 * margin of sixteen frames and a rounding frame on top of the ratio, so
 * the plain division overshoots it by that margin, and a caller that
 * waits for output_frames of room and then writes the bound has written
 * more than it waited for. Solved, then walked down until the bound
 * itself agrees, so the two can never disagree by a rounding step. */
static INLINE size_t audio_driver_input_bound(double ratio, size_t output_frames)
{
   double n;
   size_t input_frames;
   if (ratio <= 0.0 || output_frames < 2)
      return 0;
   n = (double)(output_frames - 1) / ratio - 16.0;
   if (n <= 0.0)
      return 0;
   input_frames = (size_t)n;
   while (     input_frames
         && audio_driver_output_bound(ratio, input_frames) > output_frames)
      input_frames--;
   return input_frames;
}

/* A harness may define this to count a flush that produced more than
 * its bound; the shipping build has no check on the audio thread. */
#ifndef AUDIO_OUTPUT_BOUND_CHECK
#define AUDIO_OUTPUT_BOUND_CHECK(produced, bound) do {} while (0)
#endif

/* The fast-forward measurement (last_flush_time and the two averages)
 * belongs to the one thread that takes it: the submitter on the inline
 * pipeline, the main thread's frame end on the threaded one and for a
 * callback core. That thread resets it outright; any other - the main
 * thread's frame end, pause and stop inline, a callback core's audio
 * thread, a producer submitting from a core's thread of its own - asks,
 * and the measuring thread carries the reset out before it next
 * measures. The ask is one flag, stored only when not already up, so an
 * idle frame costs one load. */
static INLINE void audio_driver_ff_mult_reset(audio_driver_state_t *audio_st)
{
   audio_st->last_flush_time = 0;
}

static INLINE void audio_driver_ff_mult_invalidate(audio_driver_state_t *audio_st)
{
#ifdef HAVE_THREADS
   /* What the producer counted towards the next measurement goes too,
    * taken by what is there: it may be adding beside this. */
   size_t counted = retro_atomic_load_acquire_size(&audio_st->pipe_ff_frames);
   if (counted)
      retro_atomic_fetch_sub_size(&audio_st->pipe_ff_frames, counted);
#endif
   if (!retro_atomic_load_relaxed_int(&audio_st->ff_reset_req))
      retro_atomic_store_release_int(&audio_st->ff_reset_req, 1);
}

/* A flush outside fast-forward. Inline it runs on the thread that
 * measures, which resets outright - and the inline transport, whose
 * render flushes with fast-forward off, puts its source stamp back over
 * that reset afterwards. A callback core flushes on the audio thread,
 * which only asks. */
static INLINE void audio_driver_flush_ff_release(audio_driver_state_t *audio_st)
{
   if (audio_st->callback.callback)
      audio_driver_ff_mult_invalidate(audio_st);
   else
      audio_driver_ff_mult_reset(audio_st);
}

/* fetch-and with zero takes the flag: exchange is not on every backend
 * of retro_atomic.h (see audio_driver_take_reinit_request()). */
static INLINE void audio_driver_ff_mult_sync(audio_driver_state_t *audio_st)
{
   if (     retro_atomic_load_acquire_int(&audio_st->ff_reset_req)
         && retro_atomic_fetch_and_int(&audio_st->ff_reset_req, 0))
      audio_driver_ff_mult_reset(audio_st);
}

static double audio_driver_fastforward_ratio_mult(
      audio_driver_state_t *audio_st, size_t input_frames)
{
   const retro_time_t flush_time = cpu_features_get_time_usec();
   double mult                   = 1.0;
   /* What we should see if the speed was 1.0x, converted to microsecs. */
   const double expected_flush_delta =
         (input_frames / audio_st->input * 1000000);

   audio_driver_ff_mult_sync(audio_st);

   /* An interval past the average's whole window at 1x is a stall,
    * not a speed: seed again, as after a pause. */
   if (     audio_st->last_flush_time > 0
         && flush_time - audio_st->last_flush_time
            <= audio_st->avg_expected_delta * AUDIO_FF_EXP_AVG_SAMPLES)
   {
      const retro_time_t n      = AUDIO_FF_EXP_AVG_SAMPLES;
      audio_st->avg_flush_delta = audio_st->avg_flush_delta * (n - 1) / n +
            (double)(flush_time - audio_st->last_flush_time) / n;
      audio_st->avg_expected_delta = audio_st->avg_expected_delta * (n - 1) / n
            + expected_flush_delta / n;

      /* How much does avg_flush_delta deviate from the 1.0x delta? */
      mult = MAX(AUDIO_MIN_RATIO,
            MIN(AUDIO_MAX_RATIO,
               audio_st->avg_flush_delta / audio_st->avg_expected_delta));
   }
   else
   {
      /* Seed at the configured ratio. The limiter has the core there
       * within a frame, and the average would take some fifty flushes
       * to follow it, overfilling the non-blocking device meanwhile.
       * The ratio comes published: this runs mid-submit, on the audio
       * thread when the core owns its audio callback. */
      double ratio = audio_driver_snapshot_ffratio(audio_st);
      if (ratio > 1.0)
         mult = 1.0 / ratio;
      else
         ratio = 1.0;
      audio_st->avg_flush_delta    = expected_flush_delta / ratio;
      audio_st->avg_expected_delta = expected_flush_delta;
   }

   audio_st->last_flush_time = flush_time;
   return mult;
}

/* The inline flush's multiplier. The first flush of a hold spans the
 * frame before the limiter lifted, so it plays at 1.0: at the seeded
 * ratio the device is a frame short at the edge. */
static double audio_driver_inline_ff_mult(audio_driver_state_t *audio_st,
      size_t input_frames)
{
   bool seed;
   double mult;
   audio_driver_ff_mult_sync(audio_st);
   seed = !audio_st->last_flush_time;
   mult = audio_driver_fastforward_ratio_mult(audio_st, input_frames);
   return seed ? 1.0 : mult;
}

#ifdef HAVE_THREADS
#define AUDIO_PIPE_FF_TRIM_MAX  0.08
#define AUDIO_PIPE_FF_TRIM_GAIN 0.5

/* The pull rate the multiplier sets and the core's rate never agree
 * exactly, and a core that waits on a full ring runs at the pull rate.
 * Steer the ring toward half full: above it the consumer pulls faster,
 * so the core it holds back speeds up and is measured faster; below it
 * slower, so the ring is not run dry. */
static double audio_driver_pipe_ff_trim(audio_driver_state_t *audio_st)
{
   double cap = (double)audio_st->pipe_ring.capacity;
   double err;
   if (!(cap > 0.0))
      return 1.0;
   err = AUDIO_PIPE_FF_TRIM_GAIN
      * ((double)retro_spsc_read_avail(&audio_st->pipe_ring) - cap * 0.5) / cap;
   if (err > AUDIO_PIPE_FF_TRIM_MAX)
      err = AUDIO_PIPE_FF_TRIM_MAX;
   else if (err < -AUDIO_PIPE_FF_TRIM_MAX)
      err = -AUDIO_PIPE_FF_TRIM_MAX;
   return 1.0 + err;
}
#endif

static void audio_driver_ff_frame_end(audio_driver_state_t *audio_st)
{
#ifdef HAVE_THREADS
   if (audio_st->pipe_threaded)
   {
      /* Taken by what was there, not stored to zero: the submitter
       * may add beside this, from a thread of its own. */
      size_t frames = retro_atomic_load_acquire_size(&audio_st->pipe_ff_frames);
      if (audio_st->pipe_transport_follow)
         audio_st->pipe_transport_follow |= AUDIO_TRANSPORT_UPDATE;
      if (frames)
      {
         double mult;
         retro_atomic_fetch_sub_size(&audio_st->pipe_ff_frames, frames);
         mult = audio_driver_fastforward_ratio_mult(audio_st, frames);
         if (audio_driver_pipe_ff_waits(audio_st))
            mult = MIN(AUDIO_MAX_RATIO, MAX(AUDIO_MIN_RATIO,
                     mult / audio_driver_pipe_ff_trim(audio_st)));
         retro_atomic_store_release_int(&audio_st->pipe_ff_mult_q16,
               (int)(mult * 65536.0));
         return;
      }
   }
#endif
   /* Keep intervals across batched audio, but exclude released/paused
    * gaps. Inline the submitter measures, perhaps on a thread of its
    * own, so this only asks. */
   {
      int snap = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
      if (!(snap & AUDIO_SNAP_FASTMOTION) || (snap & AUDIO_SNAP_PAUSED)
            || ((snap & AUDIO_SNAP_MENU_ALIVE) && (snap & AUDIO_SNAP_MENU_PAUSES)
               && (snap & AUDIO_SNAP_ALLOW_PAUSE)))
         audio_driver_ff_mult_invalidate(audio_st);
   }
}

/* The callback-core variant of the producer measurement above. A
 * callback core delivers no frames on the main thread, so there is
 * nothing to count - but what fast-forward changes for it is
 * retro_run cadence, so that is what gets measured: one video frame's
 * worth of audio at the core's input rate is the expected interval,
 * the wall clock between frame ends is the achieved one, and the EMA
 * turns the pair into the achieved-speed multiplier exactly as the
 * threaded pipeline's producer does. Published in pipe_ff_mult_q16
 * for the audio thread, whose flush reads it and never runs the
 * cadence measurement itself - on that thread the cadence is the
 * device draining, and measuring it would only read back the
 * multiplier last applied (see audio_driver_ff_mult()).
 *
 * Runs only when the snapshot carries the fastmotion bit, which
 * publish withholds for callback cores unless the person opted in
 * (audio_fastforward_callback), so the off state costs one load. The
 * measurement is this thread's: the audio thread's idle reset at a
 * fast-forward boundary only asks for it (audio_driver_ff_mult_invalidate()),
 * and the next measurement here carries it out. */
static void audio_driver_ff_callback_frame_end(audio_driver_state_t *audio_st)
{
   int snap = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
   if ((snap & AUDIO_SNAP_FASTMOTION) && !(snap & AUDIO_SNAP_PAUSED))
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      double fps        = (video_st->av_info.timing.fps > 1.0)
            ? video_st->av_info.timing.fps
            : AUDIO_DRC_FALLBACK_FPS;
      double input_rate = (audio_st->input > 0.0f)
            ? audio_st->input
            : (double)config_get_ptr()->uints.audio_output_sample_rate;
      size_t frames     = (size_t)(input_rate / fps);
      if (frames < 1)
         frames         = 1;
      retro_atomic_store_release_int(&audio_st->pipe_ff_mult_q16,
            (int)(audio_driver_fastforward_ratio_mult(audio_st, frames)
               * 65536.0));
   }
   else
   {
      /* This thread measures: it resets, taking the audio thread's ask
       * with it, and publishes unity once on the way out. */
      if (audio_st->last_flush_time)
      {
         audio_driver_ff_mult_sync(audio_st);
         audio_driver_ff_mult_reset(audio_st);
         retro_atomic_store_release_int(&audio_st->pipe_ff_mult_q16, 65536);
      }
   }
}

/* Whether fast-forward audio follows the measured speed: Speedup asks
 * for it outright, and pitch preservation needs it to hold pitch. The
 * filter-only transport keeps the ordinary Speedup or discard handling. */
static INLINE bool audio_driver_ff_follows(const audio_driver_state_t *audio_st,
      bool speedup)
{
   if (speedup)
      return true;
#ifdef HAVE_THREADS
   if (audio_st->pipe_threaded)
      return audio_st->pipe_transport_mode == AUDIO_TRANSPORT_RUNNING
         && !audio_st->transport_lpf_only;
#endif
   return audio_st->inline_transport && !audio_st->transport_lpf_only;
}

#ifdef HAVE_THREADS
/* Whether a fast-forward producer waits on a full ring rather than
 * dropping: when the consumer pulls at the core's speed and a limiter
 * bounds that speed. Unlimited, or limited past the fastest tempo the
 * audio can play (AUDIO_MIN_RATIO), waiting would hold the core to that
 * tempo instead of the limit. */
static bool audio_driver_pipe_ff_waits(audio_driver_state_t *audio_st)
{
   int snap     = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
   double ratio = audio_driver_snapshot_ffratio(audio_st);
   return (snap & AUDIO_SNAP_SYNC)
      && audio_driver_ff_follows(audio_st, (snap & AUDIO_SNAP_FF_SPEEDUP) != 0)
      && ratio > 1.0
      && ratio * AUDIO_MIN_RATIO <= 1.0;
}
#endif

/* The speedup multiplier for a flush: measured here on the inline
 * pipeline, where the flush runs at the core's cadence; taken from the
 * producer's measurement on the threaded one. */
static double audio_driver_ff_mult(audio_driver_state_t *audio_st,
      size_t input_frames)
{
#ifdef HAVE_THREADS
   if (audio_st->pipe_threaded)
      return (double)retro_atomic_load_acquire_int(
            &audio_st->pipe_ff_mult_q16) / 65536.0;
#endif
   /* A callback core's flush runs on the audio thread, where cadence
    * is the device draining: measuring it here would read back the
    * multiplier last applied. Take the frame-end measurement instead
    * (see audio_driver_ff_callback_frame_end()). */
   if (audio_st->callback.callback)
      return (double)retro_atomic_load_acquire_int(
            &audio_st->pipe_ff_mult_q16) / 65536.0;
   return audio_driver_inline_ff_mult(audio_st, input_frames);
}

/* Frames of headroom deliberately resampled beyond what the device
 * reports writable.  Covers the drain between the write_avail() sample
 * below and the write itself (a fast-forward flush interval is a few
 * hundred microseconds, i.e. some tens of frames at typical output
 * rates), plus any avail rounding inside the driver.  Overfilling by
 * this margin reproduces today's behaviour exactly - the driver's
 * non-blocking write drops the excess - while underfilling would starve
 * the device and open audible gaps, so the margin errs on the side of
 * a little discarded work: at 16 taps the slack costs ~1 us per flush. */
#define AUDIO_FF_DISCARD_SLACK_FRAMES 64

/**
 * audio_driver_ff_discard_bound:
 *
 * During fast-forward without "speedup" pitch tracking, the driver is
 * non-blocking and its buffer is pinned close to full - it drains at
 * real-time rate while flushes arrive at fast-forward rate - so almost
 * every frame the resampler produces is dropped by the write below.
 * At high multipliers that is >90% of the convolution (and of the
 * conversion/clamp/write stages after it) spent on frames that are
 * never heard.
 *
 * Bound the resampler's *input* so it only produces what the device
 * can accept (plus slack): frames the write would have dropped from
 * the tail of the chunk are instead never resampled.  The audible
 * result is unchanged - the same head-of-chunk fragments reach the
 * device either way - only the discard moves from after the resampler
 * to before it.
 *
 * Deliberately input capping and not ratio bounding: shrinking the
 * ratio would time-compress the chunk into the writable space, which
 * is exactly the pitch-raising "speedup" behaviour the user declined
 * by leaving that option off.
 *
 * write_avail() returns bytes (see wasapi/alsa/dsound implementations);
 * under threaded audio it is the same locked accessor the rate-control
 * path already calls once per DRC interval.  Drivers without
 * write_avail() keep the old behaviour.
 *
 * Returns: capped input frame count (<= in_frames, never 0 while the
 * slack is non-zero, so the resampler ring stays warm).
 **/
static size_t audio_driver_ff_discard_bound(audio_driver_state_t *audio_st,
      double ratio, size_t in_frames)
{
   size_t avail_bytes;
   size_t out_frame_bytes;
   size_t max_out_frames;
   size_t max_in_frames;
   const audio_driver_t *audio = audio_st->current_audio;

   if (!audio || !audio->write_avail || !audio_st->context_audio_data)
      return in_frames;
   /* Also rejects NaN. */
   if (!(ratio > 0.0))
      return in_frames;

   avail_bytes     = audio->write_avail(audio_st->context_audio_data);
   if (audio_st->buffer_size && avail_bytes > audio_st->buffer_size)
      avail_bytes  = audio_st->buffer_size;
   out_frame_bytes = audio_driver_dev_frame_bytes(audio_st);
   max_out_frames  = avail_bytes / out_frame_bytes
         + AUDIO_FF_DISCARD_SLACK_FRAMES;
   max_in_frames   = (size_t)((double)max_out_frames / ratio);

   return (in_frames < max_in_frames) ? in_frames : max_in_frames;
}

/* Whether the deterministic integer (s16) game path would run for a core
 * delivering samples in format is_float.  Mirrors the use_i16 gate in
 * audio_driver_flush; also used at mixer play() time to choose the voice
 * format so mixer sounds decode/resample/mix in the same domain as the game
 * audio, avoiding the s16<->float voice fold on the int16 path. */
static bool audio_driver_mixer_use_s16(bool is_float)
{
   return    (audio_driver_st.resampler_data_int16 != NULL)
          && (retro_atomic_load_acquire_int(
                &audio_driver_st.runloop_snapshot) & AUDIO_SNAP_FASTPATH_S16)
          && !is_float
#ifdef HAVE_DSP_FILTER
          && retro_atomic_load_acquire_int(&audio_driver_st.dsp_caps) != 1
#endif
          ;
}


#ifdef HAVE_AUDIOMIXER
/* Cross-format voice folds.  A voice's format is fixed at play() time but the
 * game pipeline picks int16-vs-float per flush, so a voice can occasionally
 * land on the other path (e.g. a float-only DSP loaded while an s16 voice was
 * sounding).  These sum the "foreign" voices via their native mixer into a
 * scratch, then fold onto the active buffer so nothing is ever dropped.  They
 * are gated by audio_mixer_has_{float,s16}_voices() so the common single-
 * format case skips them entirely. */
static void audio_mixer_fold_float_voices_into_s16(int16_t *dst,
      float *scratch, unsigned frames, float gain, bool override)
{
   unsigned total = frames * 2;
   if (override && gain == 0.0f)
   {
      /* Keep the voices running without clearing or converting silence. */
      audio_mixer_mix_unclipped(scratch, frames, 0.0f, true);
      return;
   }
   memset(scratch, 0, total * sizeof(float));
#if defined(AUDIO_MIX_HAVE_SSE2) || (defined(AUDIO_HAVE_NEON) \
      && !defined(HAVE_ARM_NEON_ASM_OPTIMIZATIONS))
   /* The converter saturates the voice sum before adding it to dst. */
   audio_mixer_mix_unclipped(scratch, frames, gain, override);
   convert_float_to_s16_add(dst, scratch, total);
#else
   {
      unsigned k;
      audio_mixer_mix(scratch, frames, gain, override);
      for (k = 0; k < total; k++)
      {
         int32_t s  = (int32_t)dst[k] + audio_float_to_s16_sat(scratch[k]);
         if      (s >  32767) s =  32767;
         else if (s < -32768) s = -32768;
         dst[k]     = (int16_t)s;
      }
   }
#endif
}
#endif

/* The bytes of one frame as the device takes them: its channels at
 * its sample size. */
/* Hands frames of the stereo mix to the driver. On a stereo device
 * the buffer goes as it is, float or int16 as the driver takes it -
 * this is the write as it always was. On a wider device the stereo
 * is widened into upmix_buf, narrowed to int16 there if the driver
 * wants that, and the wider frames go. Returns the bytes the driver
 * accepted, in frames of the device's own size for the caller's
 * accounting. */
/* The device frame from the fronts, the core's extras where the device
 * has their positions, and the upmix's fill for the rest. A pair the
 * core sent at the back goes to a device with only a side pair, and
 * the reverse; a position the device lacks that the core sent is
 * folded into the fronts at -3 dB (LFE dropped, as the device has no
 * speaker for it). The upmix has already filled every slot from the
 * fronts; the core's channels replace what they cover. */
static int audio_driver_extra_slot(uint32_t layout, uint32_t position)
{
   uint32_t below;
   if (!(layout & position))
      return -1;
   below = layout & (position - 1);
   return (int)audio_layout_channels(below);
}

/* Copy consecutive source channels into the same slots of each device frame. */
static INLINE void audio_driver_copy_extra(uint8_t *dev, const uint8_t *src,
      size_t frames, size_t stride, size_t prefix_bytes, size_t extra_bytes)
{
   size_t f;
   for (f = 0; f < frames; f++, dev += stride, src += extra_bytes)
      memcpy(dev + prefix_bytes, src, extra_bytes);
}

/* Number of device channels before a directly copyable run, or zero
 * when the extras need individual speaker mapping. */
static unsigned audio_driver_extra_prefix(unsigned ch, unsigned och,
      uint32_t positions, uint32_t layout)
{
   if (och != ch + 2)
   {
      /* Quad rears occupy slots 4 and 5 in both 5.1 variants and 7.1.
       * The upmixer has already supplied centre and LFE. */
      if (ch != 2 || positions != (AUDIO_LAYOUT_QUAD & ~AUDIO_LAYOUT_STEREO)
            || !((och == 6 && (layout == AUDIO_LAYOUT_5POINT1 || layout == AUDIO_LAYOUT_5POINT1_SURROUND))
                  || (och == 8 && layout == AUDIO_LAYOUT_7POINT1)))
         return 0;
      return 4;
   }
   if (positions != (layout & ~AUDIO_LAYOUT_STEREO))
   {
      /* Both 5.1 variants store centre, LFE, then the surround pair.
       * Substituting sides for backs (or vice versa) preserves that order. */
      uint32_t source_layout = positions | AUDIO_LAYOUT_STEREO;
      if (!(source_layout == AUDIO_LAYOUT_5POINT1 && layout == AUDIO_LAYOUT_5POINT1_SURROUND)
            && !(source_layout == AUDIO_LAYOUT_5POINT1_SURROUND && layout == AUDIO_LAYOUT_5POINT1))
         return 0;
   }
   return 2;
}

static INLINE bool audio_driver_copy_matching_extra(void *dev, audio_driver_state_t *st,
      size_t first, size_t frames, size_t sample, unsigned ch, unsigned och,
      uint32_t positions, uint32_t layout)
{
   const uint8_t *src;
   unsigned prefix = audio_driver_extra_prefix(ch, och, positions, layout);
   if (!prefix)
      return false;
   if (!frames)
      return true;
   if (prefix == 4)
   {
      const struct audio_record_source *core = audio_driver_extra_source(st);
      if (core && core->borrow_extras)
      {
         /* Quad supplies only the rear pair. Leave generated speakers intact. */
         src = (const uint8_t*)core->data +
               (first * core->channels + audio_driver_first_extra(core)) * sample;
         audio_copy_strided_pair((uint8_t*)dev + prefix * sample, och * sample,
               src, core->channels * sample, 2 * sample, frames);
         return true;
      }
   }
   src = sample == sizeof(float) ? (const uint8_t*)st->extra.read_f
                                 : (const uint8_t*)st->extra.read_i;
   src += first * ch * sample;
   /* Keep memcpy widths constant even when this helper is not inlined. */
   switch (ch * sample)
   {
      case 4:  audio_driver_copy_extra((uint8_t*)dev, src, frames, och * sample, prefix * sample, 4); break;
      case 8:  audio_driver_copy_extra((uint8_t*)dev, src, frames, och * sample, prefix * sample, 8); break;
      case 12: audio_driver_copy_extra((uint8_t*)dev, src, frames, och * sample, prefix * sample, 12); break;
      case 16: audio_driver_copy_extra((uint8_t*)dev, src, frames, och * sample, prefix * sample, 16); break;
      case 24: audio_driver_copy_extra((uint8_t*)dev, src, frames, och * sample, prefix * sample, 24); break;
      default: return false;
   }
   return true;
}

/* Quad starts at its rear pair, other surround layouts at FC/LFE.
 * The last pair may be separated by unused canonical speaker slots. */
struct audio_surround_view
{
   const int16_t *pcm;
   const float *samples;
   unsigned stride;
   unsigned last;
};

static INLINE struct audio_surround_view audio_driver_surround_view(audio_driver_state_t *st)
{
   const struct audio_record_source *core = audio_driver_extra_source(st);
   struct audio_surround_view v;
   v.pcm     = st->extra.read_i;
   v.samples = st->extra.read_f;
   v.stride  = st->extra.channels;
   if (core && core->borrow_extras)
   {
      unsigned start = audio_driver_first_extra(core);
      v.stride = core->channels;
      if (core->floating)
         v.samples = (const float*)core->data + start;
      else
         v.pcm = (const int16_t*)core->data + start;
   }
   v.last = audio_driver_last_pair(core, st->extra.channels, v.stride);
   return v;
}

static INLINE bool audio_driver_copy_51_to_71(void *dev, audio_driver_state_t *st,
      size_t first, size_t frames, size_t sample, unsigned ch, unsigned och,
      uint32_t positions, uint32_t layout)
{
   struct audio_surround_view vsrc;
   const uint8_t *src;
   size_t f;
   unsigned pair = audio_driver_51_to_71_pair(ch, och, positions, layout);
   if (!pair)
      return false;
   vsrc = audio_driver_surround_view(st);
   src = sample == sizeof(float) ? (const uint8_t*)vsrc.samples : (const uint8_t*)vsrc.pcm;
   for (f = 0; f < frames; f++)
   {
      const uint8_t *in = src + (first + f) * vsrc.stride * sample;
      uint8_t *out = (uint8_t*)dev + f * 8 * sample;
      if (pair == 6)
      {
         memcpy(out + 2 * sample, in, 2 * sample);
         memcpy(out + 6 * sample, in + vsrc.last * sample, 2 * sample);
      }
      else
         memcpy(out + 2 * sample, in, 4 * sample);
   }
   return true;
}

struct audio_extra_map
{
   const float *samples;
   const int16_t *pcm;
   unsigned stride;
   unsigned count;
   uint8_t src[AUDIO_PIPE_CANON_CHANNELS];
   int8_t dst[AUDIO_PIPE_CANON_CHANNELS];
};

static void audio_driver_map_extras(audio_driver_state_t *audio_st,
      struct audio_extra_map *map, uint32_t dev_layout, bool read_pcm)
{
   const struct audio_record_source *core = audio_driver_extra_source(audio_st);
   uint32_t pos = audio_st->extra.positions;
   bool canonical = false;
   unsigned start = 0, n = 0, bit;
   /* Mapped outputs can read the original frame through the last
    * span. Packed frames start with two fronts, canonical slots use bits. */
   map->pcm = audio_st->extra.read_i;
   map->samples = audio_st->extra.read_f;
   map->stride = audio_st->extra.channels;
   if (core && core->borrow_extras)
   {
      map->stride = core->channels;
      start = 2;
      canonical = core == audio_st->extra.render_source && core->slots[0];
      if (core->floating)
         map->samples = (const float*)core->data;
      else
         map->pcm = (const int16_t*)core->data;
   }
   /* each extra: its slot in the extras frame, and where it goes */
   for (bit = 2; bit < AUDIO_PIPE_CANON_CHANNELS; bit++)
   {
      uint32_t p = 1u << bit, to = p;
      if (!(pos & p))
         continue;
      map->src[n] = canonical ? bit : start + n;
      if (!(dev_layout & to))
      {
         /* a back pair for a side-only device and the reverse */
         if (p == AUDIO_SPEAKER_BACK_LEFT)  to = AUDIO_SPEAKER_SIDE_LEFT;
         if (p == AUDIO_SPEAKER_BACK_RIGHT) to = AUDIO_SPEAKER_SIDE_RIGHT;
         if (p == AUDIO_SPEAKER_SIDE_LEFT)  to = AUDIO_SPEAKER_BACK_LEFT;
         if (p == AUDIO_SPEAKER_SIDE_RIGHT) to = AUDIO_SPEAKER_BACK_RIGHT;
         /* Reserve the alternate slot for its exact source when present. */
         if (pos & to)
            to = p;
      }
      map->dst[n] = (dev_layout & to) ? audio_driver_extra_slot(dev_layout, to) : -(int)bit - 1;
      n++;
   }
   if (!read_pcm)
      map->pcm = NULL;
   map->count = n;
}

/* Merge into either an interleaved output frame or the current delay tap. */
static INLINE void audio_driver_merge_mapped_frame(const struct audio_extra_map *map,
      size_t frame, float *dev, audio_binaural_t *ears)
{
   unsigned k;
   size_t base = frame * map->stride;
   for (k = 0; k < map->count; k++)
   {
      size_t index = base + map->src[k];
      int slot = map->dst[k];
      float sample = map->pcm ? map->pcm[index] * (1.0f / 32768.0f)
                              : map->samples[index];
      if (slot >= 0)
      {
         if (ears)
            ears->delay[slot][ears->at] = sample;
         else
            dev[slot] = sample;
      }
      else
      {
         /* No speaker for it. Fold into the fronts, dropping LFE. */
         unsigned b = (unsigned)(-slot - 1);
         float v = sample * 0.70710678f;
         float *left = ears ? &ears->delay[0][ears->at] : dev;
         float *right = ears ? &ears->delay[1][ears->at] : dev + 1;
         if (b == 3) continue;
         if (b == 2 || b == 8) { *left += v; *right += v; }
         else if (b == 4 || b == 6 || b == 9) *left += v;
         else *right += v;
      }
   }
}

/* @dev holds frames [@first, @first + @frames) of the flush */
static void audio_driver_extra_merge_layout_f32(audio_driver_state_t *audio_st,
      float *dev, size_t first, size_t frames, uint32_t into_layout,
      unsigned into_channels)
{
   const unsigned ch  = audio_st->extra.channels;
   const unsigned och = into_channels;
   const uint32_t pos = audio_st->extra.positions;
   const uint32_t dev_layout = into_layout;
   struct audio_extra_map map;
   unsigned k;
   size_t f;
   if (audio_st->extra.read_int16)
   {
      unsigned pair;
      unsigned prefix = audio_driver_extra_prefix(ch, och, pos, dev_layout);
      if (prefix)
      {
         struct audio_surround_view vsrc = audio_driver_surround_view(audio_st);
         for (f = 0; f < frames; f++)
         {
            const int16_t *src = vsrc.pcm + (first + f) * vsrc.stride;
            float *out = dev + f * och + prefix;
            for (k = 0; k < ch; k++)
               out[k] = src[k] * (1.0f / 32768.0f);
         }
         return;
      }
      pair = audio_driver_51_to_71_pair(ch, och, pos, dev_layout);
      if (pair)
      {
         struct audio_surround_view vsrc = audio_driver_surround_view(audio_st);
         const float scale = 1.0f / 32768.0f;
         for (f = 0; f < frames; f++, dev += 8)
         {
            const int16_t *src = vsrc.pcm + (first + f) * vsrc.stride;
            dev[2] = src[0] * scale;
            dev[3] = src[1] * scale;
            dev[pair] = src[vsrc.last] * scale;
            dev[pair + 1] = src[vsrc.last + 1] * scale;
         }
         return;
      }
   }
   if (!audio_st->extra.read_int16 && (audio_driver_copy_matching_extra(dev,
            audio_st, first, frames, sizeof(float), ch, och, pos, dev_layout)
         || audio_driver_copy_51_to_71(dev, audio_st,
            first, frames, sizeof(float), ch, och, pos, dev_layout)))
      return;
   if (audio_driver_is_51_to_quad(ch, och, pos, dev_layout))
   {
      struct audio_surround_view vsrc = audio_driver_surround_view(audio_st);
      for (f = 0; f < frames; f++, dev += 4)
      {
         size_t base = (first + f) * vsrc.stride;
         float center;
         if (audio_st->extra.read_int16)
         {
            const int16_t *src = vsrc.pcm + base;
            const float scale = 1.0f / 32768.0f;
            center = src[0] * scale;
            dev[2] = src[vsrc.last] * scale;
            dev[3] = src[vsrc.last + 1] * scale;
         }
         else
         {
            const float *src = vsrc.samples + base;
            center = src[0];
            memcpy(dev + 2, src + vsrc.last, 2 * sizeof(*dev));
         }
         center *= 0.70710678f;
         dev[0] += center;
         dev[1] += center;
      }
      return;
   }
   if (audio_driver_is_71_to_quad(ch, och, pos, dev_layout))
   {
      struct audio_surround_view vsrc = audio_driver_surround_view(audio_st);
      for (f = 0; f < frames; f++, dev += 4)
      {
         size_t base = (first + f) * vsrc.stride;
         float center, left, right;
         if (audio_st->extra.read_int16)
         {
            const int16_t *src = vsrc.pcm + base;
            const float scale = 1.0f / 32768.0f;
            center = src[0] * scale;
            left = src[vsrc.last] * scale;
            right = src[vsrc.last + 1] * scale;
            dev[2] = src[2] * scale;
            dev[3] = src[3] * scale;
         }
         else
         {
            const float *src = vsrc.samples + base;
            center = src[0];
            left = src[vsrc.last];
            right = src[vsrc.last + 1];
            memcpy(dev + 2, src + 2, 2 * sizeof(*dev));
         }
         center *= 0.70710678f;
         dev[0] = (dev[0] + center) + left * 0.70710678f;
         dev[1] = (dev[1] + center) + right * 0.70710678f;
      }
      return;
   }
   if (audio_driver_is_71_to_51(ch, och, pos, dev_layout))
   {
      struct audio_surround_view vsrc = audio_driver_surround_view(audio_st);
      unsigned side = vsrc.last;
      unsigned keep = dev_layout == AUDIO_LAYOUT_5POINT1 ? 2 : side;
      unsigned fold = dev_layout == AUDIO_LAYOUT_5POINT1 ? side : 2;
      if (audio_st->extra.read_int16)
      {
         const float scale = 1.0f / 32768.0f;
         for (f = 0; f < frames; f++, dev += 6)
         {
            const int16_t *e = vsrc.pcm + (first + f) * vsrc.stride;
            dev[0] += (e[fold] * scale) * 0.70710678f;
            dev[1] += (e[fold + 1] * scale) * 0.70710678f;
            dev[2] = e[0] * scale;
            dev[3] = e[1] * scale;
            dev[4] = e[keep] * scale;
            dev[5] = e[keep + 1] * scale;
         }
         return;
      }
      for (f = 0; f < frames; f++, dev += 6)
      {
         const float *e = vsrc.samples + (first + f) * vsrc.stride;
         dev[0] += e[fold] * 0.70710678f;
         dev[1] += e[fold + 1] * 0.70710678f;
         memcpy(dev + 2, e, 2 * sizeof(*dev));
         memcpy(dev + 4, e + keep, 2 * sizeof(*dev));
      }
      return;
   }
   audio_driver_map_extras(audio_st, &map, dev_layout, audio_st->extra.read_int16);
   for (f = 0; f < frames; f++)
      audio_driver_merge_mapped_frame(&map, first + f, dev + f * och, NULL);
}

static void audio_driver_extra_merge_s16(audio_driver_state_t *audio_st,
      int16_t *dev, size_t first, size_t frames)
{
   const unsigned ch  = audio_st->extra.channels;
   const unsigned och = audio_st->out_channels;
   const uint32_t pos = audio_st->extra.positions;
   const uint32_t dev_layout = audio_st->out_layout;
   struct audio_extra_map map;
   unsigned k;
   size_t f;
   if (audio_driver_copy_matching_extra(dev, audio_st,
            first, frames, sizeof(int16_t), ch, och, pos, dev_layout)
         || audio_driver_copy_51_to_71(dev, audio_st,
            first, frames, sizeof(int16_t), ch, och, pos, dev_layout))
      return;
   if (audio_driver_is_51_to_quad(ch, och, pos, dev_layout))
   {
      struct audio_surround_view vsrc = audio_driver_surround_view(audio_st);
      for (f = 0; f < frames; f++, dev += 4)
      {
         const int16_t *e = vsrc.pcm + (first + f) * vsrc.stride;
         int32_t center = ((int32_t)e[0] * 23170 + 16384) >> 15;
         for (k = 0; k < 2; k++)
         {
            int32_t v = dev[k] + center;
            dev[k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
         }
         memcpy(dev + 2, e + vsrc.last, 2 * sizeof(*dev));
      }
      return;
   }
   if (audio_driver_is_71_to_quad(ch, och, pos, dev_layout))
   {
      struct audio_surround_view vsrc = audio_driver_surround_view(audio_st);
      for (f = 0; f < frames; f++, dev += 4)
      {
         const int16_t *e = vsrc.pcm + (first + f) * vsrc.stride;
         int32_t center = ((int32_t)e[0] * 23170 + 16384) >> 15;
         for (k = 0; k < 2; k++)
         {
            /* The center contribution clips before the side is added. */
            int32_t v = dev[k] + center;
            v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
            v += ((int32_t)e[vsrc.last + k] * 23170 + 16384) >> 15;
            dev[k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
         }
         memcpy(dev + 2, e + 2, 2 * sizeof(*dev));
      }
      return;
   }
   if (audio_driver_is_71_to_51(ch, och, pos, dev_layout))
   {
      struct audio_surround_view vsrc = audio_driver_surround_view(audio_st);
      unsigned side = vsrc.last;
      unsigned keep = dev_layout == AUDIO_LAYOUT_5POINT1 ? 2 : side;
      unsigned fold = dev_layout == AUDIO_LAYOUT_5POINT1 ? side : 2;
      for (f = 0; f < frames; f++, dev += 6)
      {
         const int16_t *e = vsrc.pcm + (first + f) * vsrc.stride;
         unsigned k;
         for (k = 0; k < 2; k++)
         {
            int32_t v = dev[k] + (((int32_t)e[fold + k] * 23170 + 16384) >> 15);
            dev[k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
         }
         memcpy(dev + 2, e, 2 * sizeof(*dev));
         memcpy(dev + 4, e + keep, 2 * sizeof(*dev));
      }
      return;
   }
   /* A float resampler may already have narrowed into read_i here. */
   audio_driver_map_extras(audio_st, &map, dev_layout, true);
   for (f = 0; f < frames; f++)
   {
      const int16_t *e = map.pcm + (first + f) * map.stride;
      int16_t *d = dev + f * och;
      for (k = 0; k < map.count; k++)
      {
         if (map.dst[k] >= 0)
            d[map.dst[k]] = e[map.src[k]];
         else
         {
            unsigned b = (unsigned)(-map.dst[k] - 1);
            int32_t v = ((int32_t)e[map.src[k]] * 23170 + 16384) >> 15;
            int32_t l = d[0], r = d[1];
            if (b == 3) continue;
            if (b == 2 || b == 8) { l += v; r += v; }
            else if (b == 4 || b == 6 || b == 9) l += v;
            else r += v;
            d[0] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
            d[1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
         }
      }
   }
}

/* A non-blocking write the ring cannot take is cut short. The discard
 * path means to lose that; the pitch-preserving stream is continuous, and
 * its first output after a press meets the ring the 1x blocking writes
 * left full. Wait for the room instead: the ring frees it within a period.
 * Never for the menu's own feed, which is clocked: it would owe the wait
 * on its next frame and stay held to it. */
static ssize_t audio_driver_dev_write(audio_driver_state_t *audio_st,
      const audio_driver_t *audio, const void *buf, size_t bytes,
      bool wait_room)
{
   ssize_t w = audio->write(audio_st->context_audio_data, buf, bytes);
   if (     wait_room
         && w >= 0 && (size_t)w < bytes
         && (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK)
         && !audio_st->pipe_threaded
         && audio_st->inline_transport
         && !audio_st->inline_transport->bypassed
         && !audio_st->transport_lpf_only
         && audio->set_nonblock_state
         && (retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
            & (AUDIO_SNAP_FASTMOTION | AUDIO_SNAP_MENU_FEEDS))
               == AUDIO_SNAP_FASTMOTION)
   {
      ssize_t rest;
      audio->set_nonblock_state(audio_st->context_audio_data, false);
      rest = audio->write(audio_st->context_audio_data,
            (const uint8_t*)buf + w, bytes - (size_t)w);
      audio->set_nonblock_state(audio_st->context_audio_data,
            (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK) != 0);
      if (rest > 0)
         w += rest;
   }
   return w;
}

/* a float stereo mix narrowed for an int16 stereo device */
static const float *audio_stage_narrow(audio_driver_state_t *audio_st, void *dst,
      size_t first, size_t n, const void *src)
{
   (void)audio_st;
   convert_float_to_s16((int16_t*)dst, (const float*)src + first * 2, n * 2);
   return (const float*)src + first * 2;
}

typedef struct audio_resume_mix
{
   const float *mix;
   size_t muted;
   const float *fade;
   size_t fade_end;
} audio_resume_mix_t;

/* The borrowed mix may still contain audio under the mute. Replay
 * from the first incomplete frame on a short commit so those samples
 * stay silent even when the device splits a PCM16 sample. */
static const float *audio_stage_narrow_resume(audio_driver_state_t *audio_st,
      void *dst, size_t first, size_t n, const void *src)
{
   const audio_resume_mix_t *block = (const audio_resume_mix_t*)src;
   size_t skip = first < block->muted ? MIN(n, block->muted - first) : 0;
   if (skip)
      memset(dst, 0, skip * 2 * sizeof(int16_t));
   first += skip;
   n -= skip;
   if (n && first < block->fade_end)
   {
      size_t count = MIN(n, block->fade_end - first);
      audio_stage_narrow(audio_st, (int16_t*)dst + skip * 2,
            first, count, block->fade);
      first += count;
      skip  += count;
      n     -= count;
   }
   if (n)
      audio_stage_narrow(audio_st, (int16_t*)dst + skip * 2,
            first, n, block->mix);
   return NULL;
}

/* Keep a whole conversion span live through write_end so a short commit
 * can recover even a partially written PCM sample without rendering twice. */
#define AUDIO_UPMIX_SCRATCH_FRAMES 1024
static const float *audio_stage_upmix_f32_s16(audio_driver_state_t *audio_st,
      void *dst, size_t first, size_t n, const void *src);

static const float *audio_stage_canonical_s16(audio_driver_state_t *st,
      void *dst, size_t first, size_t n, const void *src);

static const float *audio_stage_binaural_f32(audio_driver_state_t *audio_st,
      void *dst, size_t first, size_t n, const void *src);

enum audio_stage_retry
{
   AUDIO_STAGE_PRESERVE,
   AUDIO_STAGE_REPLAY,
   AUDIO_STAGE_REPLAY_BASS,
   AUDIO_STAGE_REPLAY_EARS
};

static INLINE enum audio_stage_retry audio_driver_stage_retry(const audio_driver_state_t *st,
      audio_stage_t stage);

/* @frames of @stage into the driver's own buffer, in as many spans as
 * it lends - two where its ring wraps - rather than produced in the
 * stage's buffer and copied in by write(). Each span takes whole
 * frames; a frame the wrap would cut, and whatever has no room, is left
 * to the caller. Inline and blocking, the device is waited on first for
 * all of it, as write() would have waited for it piece by piece.
 * With no stage, own already contains the finished frames. Returns the
 * bytes published and records how many frames are ready to write. */
static size_t audio_driver_stage_spans(audio_driver_state_t *audio_st,
      const audio_driver_t *audio, audio_stage_t stage, const void *src,
      size_t frames, size_t fb, uint8_t *own, size_t *staged, size_t span_limit)
{
   size_t done = 0;
   enum audio_stage_retry mode = AUDIO_STAGE_PRESERVE;
   if (!audio->write_begin || !audio->write_end || !frames || !fb)
      return 0;
#ifdef HAVE_PYROWAVE
   /* A partial commit returns the lent suffix to its owner. Keep clocked
    * output in owned staging unless complete commits are guaranteed. */
   if (audio_driver_pyrowave_output && !audio_driver_pyrowave_lend) return 0;
#endif
   if (     !audio_st->pipe_threaded
         && !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK)
         && audio->wait_writable)
      audio->wait_writable(audio_st->context_audio_data, frames * fb);
   if (!audio->lend_complete && !audio->lend_tail_readable)
   {
      mode = audio_driver_stage_retry(audio_st, stage);
      if (stage == audio_stage_binaural_f32)
      {
         const audio_stage_upmix_src_t *u = (const audio_stage_upmix_src_t*)src;
         uintptr_t input = (uintptr_t)u->in, output = (uintptr_t)own;
         /* The idle stereo arena can hold the renderer state only when
          * it is disjoint from the input needed for a retry. */
         if ((input < output ? output - input : input - output) >= frames * fb)
            mode = AUDIO_STAGE_REPLAY_EARS;
      }
   }
   while (done < frames)
   {
      void  *region = NULL;
      size_t request = frames - done;
      size_t got    = audio->write_begin(audio_st->context_audio_data,
            (request < span_limit ? request : span_limit) * fb, &region);
      size_t n      = got / fb;
      enum audio_stage_retry retry = mode;
      float bass = 0.0f;
      int64_t bass_q30 = 0;
      const float *narrow_src;
      ssize_t written;
      if (!region || !n)
      {
         if (region)
            audio->write_end(audio_st->context_audio_data, 0);
         break;
      }
      if (retry == AUDIO_STAGE_REPLAY_EARS)
      {
         if (n * fb > sizeof(audio_st->binaural))
            memcpy(own + done * fb, &audio_st->binaural, sizeof(audio_st->binaural));
         else
            retry = AUDIO_STAGE_PRESERVE;
      }
      if (retry == AUDIO_STAGE_REPLAY_BASS || retry == AUDIO_STAGE_REPLAY_EARS)
      {
         bass = audio_st->upmix.lfe_state;
         bass_q30 = audio_st->upmix.lfe_state_q30;
      }
      narrow_src = NULL;
      if (stage)
         narrow_src = stage(audio_st, region, done, n, src);
      else
         memcpy(region, own + done * fb, n * fb);
      /* Preserve stateful output before commit only when the driver
       * can revoke access to rejected bytes. */
      if (stage && !audio->lend_complete && !audio->lend_tail_readable &&
            !narrow_src && retry == AUDIO_STAGE_PRESERVE)
         memcpy(own + done * fb, region, n * fb);
      written = audio->write_end(audio_st->context_audio_data, n * fb);
      if (written < (ssize_t)(n * fb))
      {
         size_t accepted = written > 0 ? (size_t)written : 0;
         /* A byte-granular commit may split an int16 sample. Rebuild
          * that sample too, then retry from its first unwritten byte. */
         if (stage && audio->lend_tail_readable)
            memcpy(own + done * fb + accepted, (const uint8_t*)region + accepted,
                  n * fb - accepted);
         else if (narrow_src)
         {
            size_t skip = accepted / sizeof(int16_t);
            convert_float_to_s16((int16_t*)(own + done * fb) + skip,
                  narrow_src + skip, n * fb / sizeof(int16_t) - skip);
         }
         else if (retry == AUDIO_STAGE_REPLAY_BASS || retry == AUDIO_STAGE_REPLAY_EARS)
         {
            /* Recreate this span with its original filter history. The
             * next span must see exactly one advance through these frames. */
            if (retry == AUDIO_STAGE_REPLAY_EARS)
               memcpy(&audio_st->binaural, own + done * fb, sizeof(audio_st->binaural));
            audio_st->upmix.lfe_state = bass;
            audio_st->upmix.lfe_state_q30 = bass_q30;
            stage(audio_st, own + done * fb, done, n, src);
         }
         /* Stateless stages can start at the first incomplete frame. */
         if (retry == AUDIO_STAGE_REPLAY)
            *staged = done + accepted / fb;
         else
            *staged = done + n;
         return done * fb + accepted;
      }
      done += n;
   }
   *staged = done;
   return done * fb;
}

/* @frames of @stage: lent where the driver lends, the rest produced in
 * @own - at the offset the whole would have had there, so a short
 * threaded write's tail is where audio_driver_retain_output() looks -
 * and written. Returns the bytes taken, both together. */
static ssize_t audio_driver_stage_write(audio_driver_state_t *audio_st,
      const audio_driver_t *audio, audio_stage_t stage, const void *src,
      size_t frames, size_t fb, uint8_t *own, bool wait_room)
{
   size_t staged = 0;
   size_t span_limit = stage == audio_stage_upmix_f32_s16
         ? AUDIO_UPMIX_SCRATCH_FRAMES : frames;
   size_t done = audio_driver_stage_spans(audio_st, audio, stage, src,
         frames, fb, own, &staged, span_limit);
   size_t bytes = frames * fb;
   ssize_t w;
   if (done == bytes)
      return (ssize_t)bytes;
   while (stage && staged < frames)
   {
      size_t count = frames - staged;
      if (count > span_limit)
         count = span_limit;
      stage(audio_st, own + staged * fb, staged, count, src);
      staged += count;
   }
   w = audio_driver_dev_write(audio_st, audio, own + done,
         bytes - done, wait_room);
   if (w < 0)
      return done ? (ssize_t)done : w;
   return (ssize_t)done + w;
}

#ifdef __SSE2__
static const float *audio_stage_pack_discrete(audio_driver_state_t *st,
      void *dst, size_t first, size_t n, const void *src)
{
   const audio_stage_upmix_src_t *u = (const audio_stage_upmix_src_t*)src;
   const struct audio_record_source *core = audio_driver_extra_source(st);
   bool borrowed = core && core->borrow_extras;
   unsigned stride = borrowed ? core->channels : st->extra.channels;
   size_t offset = first * stride + (borrowed ? audio_driver_first_extra(core) : 0);
   const float *extras = NULL;
   const int16_t *pcm = NULL;
   if (st->extra.read_int16)
      pcm = (borrowed ? (const int16_t*)core->data : st->extra.read_i) + offset;
   else
      extras = (borrowed ? (const float*)core->data : st->extra.read_f) + offset;
   audio_upmix_pack_discrete(&st->upmix, (int16_t*)dst,
         (const float*)u->in + first * 2, extras, pcm, stride,
         audio_driver_last_pair(core, st->extra.channels, stride), n);
   return NULL;
}

static const float *audio_stage_narrow_surround(audio_driver_state_t *audio_st, void *dst,
      size_t first, size_t n, const void *src)
{
   const audio_stage_upmix_src_t *u = (const audio_stage_upmix_src_t*)src;
   const struct audio_record_source *core = audio_driver_extra_source(audio_st);
   bool borrowed = core && core->borrow_extras;
   unsigned stride = borrowed ? core->channels : audio_st->extra.channels;
   const float *extras = borrowed
         ? (const float*)core->data + audio_driver_first_extra(core) : audio_st->extra.read_f;
   audio_upmix_narrow_surround(&audio_st->upmix, (int16_t*)dst,
         (const int16_t*)u->in + first * 2, extras + first * stride, stride,
            audio_driver_last_pair(core, audio_st->extra.channels, stride), n);
   return NULL;
}
#endif

/* The stages. @src is the stereo, or what the stage reads in its place. */
static const float *audio_stage_upmix_s16(audio_driver_state_t *audio_st, void *dst,
      size_t first, size_t n, const void *src)
{
   const audio_stage_upmix_src_t *u = (const audio_stage_upmix_src_t*)src;
   if (u->merge && audio_driver_has_quad_pairs(audio_st))
   {
      int16_t *out = (int16_t*)dst;
      const struct audio_record_source *core = audio_driver_extra_source(audio_st);
      bool borrowed = core && core->borrow_extras;
      const int16_t *rear = borrowed
            ? (const int16_t*)core->data + audio_driver_first_extra(core) : audio_st->extra.read_i;
      size_t stride = borrowed ? core->channels : 2;
      size_t f;
      for (f = 0; f < n; f++, out += 4)
      {
         size_t i = (first + f) * 2;
         memcpy(out, (const int16_t*)u->in + i, 2 * sizeof(*out));
         memcpy(out + 2, rear + (first + f) * stride, 2 * sizeof(*out));
      }
      return NULL;
   }
   if (u->merge && audio_driver_has_full_layout(audio_st, audio_st->out_layout, audio_st->out_channels))
   {
      const struct audio_record_source *core = audio_driver_extra_source(audio_st);
      bool borrowed = core && core->borrow_extras;
      unsigned stride = borrowed ? core->channels : audio_st->extra.channels;
      const int16_t *extras = borrowed ? (const int16_t*)core->data + 2 : audio_st->extra.read_i;
      audio_upmix_discrete_s16(&audio_st->upmix, (int16_t*)dst,
            (const int16_t*)u->in + first * 2,
            extras + first * stride, stride,
            audio_driver_last_pair(core, audio_st->extra.channels, stride), n);
      return NULL;
   }
   audio_upmix_process_s16(&audio_st->upmix, (int16_t*)dst,
         (const int16_t*)u->in + first * 2, n);
   if (u->merge)
      audio_driver_extra_merge_s16(audio_st, (int16_t*)dst, first, n);
   return NULL;
}

/* The headphone renderer consumes virtual 5.1 even on a stereo device. */
static void audio_driver_render_surround_f32(audio_driver_state_t *audio_st,
      float *dst, size_t first, size_t n, const audio_stage_upmix_src_t *u,
      uint32_t layout, unsigned channels)
{
   if (u->merge && audio_driver_has_full_layout(audio_st, layout, channels))
   {
      const struct audio_record_source *core = audio_driver_extra_source(audio_st);
      bool borrowed = core && core->borrow_extras;
      unsigned stride = borrowed ? core->channels : audio_st->extra.channels;
      size_t offset = first * stride;
      const float *extras = borrowed && core->floating
            ? (const float*)core->data + 2 : audio_st->extra.read_f;
      const int16_t *pcm = borrowed && !core->floating
            ? (const int16_t*)core->data + 2 : audio_st->extra.read_i;
      audio_upmix_discrete_f32(&audio_st->upmix, dst,
            u->floating ? (const float*)u->in + first * 2 : NULL,
            u->floating ? NULL : (const int16_t*)u->in + first * u->front_stride,
            audio_st->extra.read_int16 ? NULL : extras + offset,
            audio_st->extra.read_int16 ? pcm + offset : NULL, stride,
            audio_driver_last_pair(core, audio_st->extra.channels, stride), u->front_stride, n);
      return;
   }
   if (u->floating)
      audio_upmix_process(&audio_st->upmix, dst,
            (const float*)u->in + first * 2, n);
   else
      audio_upmix_process_s16_to_float(&audio_st->upmix, dst,
            (const int16_t*)u->in + first * 2, n);
   if (u->merge)
      audio_driver_extra_merge_layout_f32(audio_st, dst, first, n, layout, channels);
}

static const float *audio_stage_upmix_f32(audio_driver_state_t *audio_st, void *dst,
      size_t first, size_t n, const void *src)
{
   const audio_stage_upmix_src_t *u = (const audio_stage_upmix_src_t*)src;
   if (u->merge && audio_driver_has_quad_pairs(audio_st))
   {
      float *out = (float*)dst;
      const struct audio_record_source *core = audio_driver_extra_source(audio_st);
      bool borrowed = core && core->borrow_extras;
      const int16_t *rear_i = borrowed && !core->floating
            ? (const int16_t*)core->data + audio_driver_first_extra(core) : audio_st->extra.read_i;
      const float *rear_f = borrowed && core->floating
            ? (const float*)core->data + audio_driver_first_extra(core) : audio_st->extra.read_f;
      size_t stride = borrowed ? core->channels : 2;
      size_t f;
      for (f = 0; f < n; f++, out += 4)
      {
         size_t i = (first + f) * u->front_stride;
         unsigned k;
         for (k = 0; k < 2; k++)
         {
            out[k] = u->floating ? ((const float*)u->in)[i + k]
                  : ((const int16_t*)u->in)[i + k] * (1.0f / 32768.0f);
            out[2 + k] = audio_st->extra.read_int16
                  ? rear_i[(first + f) * stride + k] * (1.0f / 32768.0f)
                  : rear_f[(first + f) * stride + k];
         }
      }
      return NULL;
   }
   audio_driver_render_surround_f32(audio_st, (float*)dst, first, n, u,
         audio_st->out_layout, audio_st->out_channels);
   return NULL;
}

/* Generate missing speakers directly from the wide source. The merge
 * then reads the same frames for source speakers and front folds. */
static const float *audio_stage_remap_pcm(audio_driver_state_t *st,
      void *dst, size_t first, size_t n, const void *src)
{
   const struct audio_record_source *core = (const struct audio_record_source*)src;
   bool floating = (AUDIO_FLAGS_GET(st) & AUDIO_FLAG_USE_FLOAT) != 0;
   audio_upmix_strided_pcm(&st->upmix, dst,
         (const int16_t*)core->data + first * core->channels, core->channels, n, floating);
   if (floating)
      audio_driver_extra_merge_layout_f32(st, (float*)dst, first, n, st->out_layout, st->out_channels);
   else
      audio_driver_extra_merge_s16(st, (int16_t*)dst, first, n);
   return NULL;
}

/* Only the speaker stages below have at most one filter to restore.
 * Headphone rendering also advances a delay line. */
static INLINE enum audio_stage_retry audio_driver_stage_retry(const audio_driver_state_t *st,
      audio_stage_t stage)
{
   if (stage == audio_stage_canonical_s16 || stage == audio_stage_narrow_resume)
      return AUDIO_STAGE_REPLAY;
   if (stage != audio_stage_remap_pcm && stage != audio_stage_upmix_s16 && stage != audio_stage_upmix_f32
#ifdef __SSE2__
         && stage != audio_stage_narrow_surround && stage != audio_stage_pack_discrete
#endif
      )
      return AUDIO_STAGE_PRESERVE;
   return st->out_layout == AUDIO_LAYOUT_QUAD && st->out_channels == 4
         ? AUDIO_STAGE_REPLAY : AUDIO_STAGE_REPLAY_BASS;
}

/* a float mix into an int16 device: upmixed in upmix_buf, narrowed */
static const float *audio_stage_upmix_f32_s16(audio_driver_state_t *audio_st,
      void *dst, size_t first, size_t n, const void *src)
{
   float *wide = audio_st->upmix_buf;
   audio_stage_upmix_f32(audio_st, wide, first, n, src);
   convert_float_to_s16((int16_t*)dst, wide, n * audio_st->out_channels);
   return wide;
}

static INLINE float audio_driver_headphone_extra(const struct audio_surround_view *v,
      size_t i)
{
   return v->pcm ? v->pcm[i] * (1.0f / 32768.0f) : v->samples[i];
}

static void audio_driver_render_ears(audio_driver_state_t *st, float *out,
      size_t first, size_t n, const audio_stage_upmix_src_t *u)
{
   audio_binaural_t *b = &st->binaural;
   unsigned extras = u->merge ? st->extra.channels : 0;
   struct audio_surround_view vsrc = {0};
   struct audio_extra_map map;
   bool mapped = extras && !audio_driver_standard_extras(st);
   size_t f;
   float bass = st->upmix.lfe_state;
   if (mapped)
      audio_driver_map_extras(st, &map, AUDIO_LAYOUT_5POINT1, st->extra.read_int16);
   else if (extras)
   {
      vsrc = audio_driver_surround_view(st);
      if (!st->extra.read_int16)
         vsrc.pcm = NULL;
   }
   for (f = 0; f < n; f++)
   {
      unsigned k, at = b->at;
      size_t front = (first + f) * u->front_stride;
      float center;
      for (k = 0; k < 2; k++)
         b->delay[k][at] = u->floating ? ((const float*)u->in)[front + k]
               : ((const int16_t*)u->in)[front + k] * (1.0f / 32768.0f);
      center = (b->delay[0][at] + b->delay[1][at]) * UPMIX_CENTRE_GAIN;
      bass = audio_upmix_bass_step(bass, st->upmix.lfe_coeff, center);
      if (mapped || extras < 4)
      {
         b->delay[2][at] = center;
         b->delay[3][at] = bass;
      }
      if (extras && !mapped)
      {
         size_t base = (first + f) * vsrc.stride;
         unsigned rear = extras == 6 ? 2 : vsrc.last;
         for (k = 0; k < 2; k++)
         {
            if (extras >= 4)
               b->delay[2 + k][at] = audio_driver_headphone_extra(&vsrc, base + k);
            b->delay[4 + k][at] = audio_driver_headphone_extra(&vsrc, base + rear + k);
         }
         /* Fold sides after advancing the filter from the original fronts. */
         if (extras == 6)
            for (k = 0; k < 2; k++)
               b->delay[k][at] += audio_driver_headphone_extra(&vsrc, base + vsrc.last + k) * 0.70710678f;
      }
      else
      {
         b->delay[4][at] = b->delay[0][at] * UPMIX_REAR_GAIN;
         b->delay[5][at] = b->delay[1][at] * UPMIX_REAR_GAIN;
         if (mapped)
            audio_driver_merge_mapped_frame(&map, first + f, NULL, b);
      }
      audio_binaural_render_frame(b, out + 2 * f);
   }
   st->upmix.lfe_state = bass;
}

static const float *audio_stage_binaural_f32(audio_driver_state_t *audio_st,
      void *dst, size_t first, size_t n, const void *src)
{
   audio_driver_render_ears(audio_st, (float*)dst, first, n, (const audio_stage_upmix_src_t*)src);
   return NULL;
}

static const float *audio_stage_binaural_s16(audio_driver_state_t *audio_st,
      void *dst, size_t first, size_t n, const void *src)
{
   /* The stereo arena may also hold the input. Render at the same
    * offset so each frame is consumed before its storage is reused. */
   float *ears = audio_st->output_samples_buf + first * 2;
   audio_driver_render_ears(audio_st, ears, first, n, (const audio_stage_upmix_src_t*)src);
   convert_float_to_s16((int16_t*)dst, ears, n * 2);
   return ears;
}

static ssize_t audio_driver_write_ears(audio_driver_state_t *st,
      const audio_driver_t *audio, const audio_stage_upmix_src_t *u,
      size_t frames, bool dev_float, bool wait_room)
{
   if (dev_float)
      return audio_driver_stage_write(st, audio, audio_stage_binaural_f32,
            u, frames, 2 * sizeof(float), (uint8_t*)st->output_samples_buf, wait_room);
   return audio_driver_stage_write(st, audio, audio_stage_binaural_s16,
         u, frames, 2 * sizeof(int16_t), (uint8_t*)st->output_samples_int16, wait_room);
}

static ssize_t audio_driver_write_frames(audio_driver_state_t *audio_st,
      const audio_driver_t *audio, const void *stereo, size_t frames,
      bool stereo_is_float, bool wait_room)
{
   bool   dev_float = (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_USE_FLOAT) != 0;
   size_t sample    = dev_float ? sizeof(float) : sizeof(int16_t);
   audio_stage_upmix_src_t u;

   if (audio_st->out_channels <= 2 && audio_st->virtualize)
   {
      /* Headphones: stereo to a virtual 5.1 and back to two ears. */
      if (frames > audio_st->upmix_frames)
         frames = audio_st->upmix_frames;
      u.in = stereo;
      u.front_stride = 2;
      u.floating = stereo_is_float;
      u.merge = audio_st->extra.out_frames >= frames && audio_st->extra.channels;
      if (u.merge)
         audio_st->extra.out_frames = 0;
      return audio_driver_write_ears(audio_st, audio, &u, frames, dev_float, wait_room);
   }

   if (audio_st->out_channels <= 2 || !audio_st->upmix_buf)
   {
      /* A float mix for an int16 device, the stereo lend's fallback:
       * narrowed where the driver lends, the wrap's two spans and all */
      if (stereo_is_float && !dev_float)
         return audio_driver_stage_write(audio_st, audio, audio_stage_narrow,
               stereo, frames, 2 * sizeof(int16_t),
               (uint8_t*)audio_st->output_samples_int16, wait_room);
      return audio_driver_dev_write(audio_st, audio, stereo,
            frames * 2 * sample, wait_room);
   }

   if (frames > audio_st->upmix_frames)
      frames = audio_st->upmix_frames;
   /* Merge the core's surround channels only when they cover this write. */
   u.in    = stereo;
   u.front_stride = 2;
   u.floating = stereo_is_float;
   u.merge = audio_st->extra.out_frames >= frames && audio_st->extra.channels;
   /* An int16 mix into an int16 device stays int16 through the upmix:
    * the fixed-point form, so the all-integer pipeline never rounds
    * through float on the way out. It was widened to float, upmixed
    * and narrowed again - two conversions and a rounding for nothing. */
   if (!stereo_is_float && !dev_float)
   {
      ssize_t w;
      audio_stage_t stage = audio_stage_upmix_s16;
      /* extras resampled as float behind an int16 front: narrow */
      if (u.merge && !audio_st->extra.read_int16)
      {
#ifdef __SSE2__
         if (audio_driver_can_narrow_surround(audio_st))
            stage = audio_stage_narrow_surround;
         else
#endif
         {
            convert_float_to_s16(audio_st->extra.out_i, audio_st->extra.read_f, frames * audio_st->extra.channels);
            audio_st->extra.read_i = audio_st->extra.out_i;
         }
      }
      w = audio_driver_stage_write(audio_st, audio, stage,
            &u, frames, audio_st->out_channels * sizeof(int16_t),
            (uint8_t*)audio_st->upmix_i16, wait_room);
      if (u.merge)
         audio_st->extra.out_frames = 0;
      return w;
   }
   {
      ssize_t w;
      if (dev_float)
         w = audio_driver_stage_write(audio_st, audio, audio_stage_upmix_f32,
               &u, frames, audio_st->out_channels * sizeof(float),
               (uint8_t*)audio_st->upmix_buf, wait_room);
#ifdef __SSE2__
      else if (u.merge && audio_driver_can_narrow_surround(audio_st))
         w = audio_driver_stage_write(audio_st, audio, audio_stage_pack_discrete,
               &u, frames, audio_st->out_channels * sizeof(int16_t),
               (uint8_t*)audio_st->upmix_i16, wait_room);
#endif
      else
         /* a float mix into an int16 device: the one narrowing it needs */
         w = audio_driver_stage_write(audio_st, audio,
               audio_stage_upmix_f32_s16, &u, frames,
               audio_st->out_channels * sizeof(int16_t),
               (uint8_t*)audio_st->upmix_i16, wait_room);
      if (u.merge)
         audio_st->extra.out_frames = 0;
      return w;
   }
}

/* The three software flush exits pass persistent stereo output scratch.
 * Resolve the actual device buffer only when a threaded write was short. */
static INLINE void audio_driver_retain_output(audio_driver_state_t *audio_st,
      const void *stereo, size_t frames, ssize_t written)
{
   size_t bytes = frames * audio_driver_dev_frame_bytes(audio_st);
   if (written >= 0 && (size_t)written < bytes && (audio_st->pipe_threaded
#ifdef HAVE_PYROWAVE
            || audio_driver_pyrowave_output
#endif
         ))
   {
      bool   dev_float = (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_USE_FLOAT) != 0;
      size_t sample = dev_float ? sizeof(float) : sizeof(int16_t);
      unsigned channels = 2;
      const uint8_t *data = (const uint8_t*)stereo;
      if (audio_st->out_channels <= 2 && audio_st->virtualize)
      {
         if (frames > audio_st->upmix_frames) frames = audio_st->upmix_frames;
         data = dev_float ? (const uint8_t*)audio_st->output_samples_buf
                          : (const uint8_t*)audio_st->output_samples_int16;
      }
      else if (audio_st->out_channels > 2 && audio_st->upmix_buf)
      {
         if (frames > audio_st->upmix_frames) frames = audio_st->upmix_frames;
         channels = audio_st->out_channels > 2 ? audio_st->out_channels : 2;
         data = dev_float
            ? (const uint8_t*)audio_st->upmix_buf : (const uint8_t*)audio_st->upmix_i16;
      }
      bytes = frames * channels * sample;
      if ((size_t)written < bytes)
      {
         audio_st->pipe_pending = data + written;
         audio_st->pipe_pending_bytes = bytes - written;
      }
   }
}

#if defined(AUDIO_MIX_HAVE_AVX2_TARGET) || defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON)
#define AUDIO_DRIVER_HAVE_SCALE_CLAMP
static unsigned (*audio_driver_scale_clamp)(float *, const float *, unsigned, float);
#endif

#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
static unsigned (*audio_driver_widen_clamp)(float *, const int16_t *, unsigned, float);
static bool audio_driver_gather_avx2;
static unsigned (*audio_driver_wide_clamp)(float *, const float *, unsigned);

#if defined(_MSC_VER) && !defined(__clang__)
#define AUDIO_CLAMP_TARGET(isa) __declspec(noinline)
#else
#define AUDIO_CLAMP_TARGET(isa) __attribute__((target(isa)))
#endif

/* Only complete stereo frames reach the output. Load the final
 * one to three pairs without reading into the next ring span. */
static INLINE void audio_widen_clamp_tail(float *dst, const int16_t *src,
      unsigned n, float gain)
{
   __m128 scale = _mm_set1_ps(gain / 2147483648.0f);
   if (n & 4)
   {
      __m128i pcm = _mm_loadl_epi64((const __m128i*)src);
      __m128i lo = _mm_unpacklo_epi16(_mm_setzero_si128(), pcm);
      __m128 x = _mm_mul_ps(_mm_cvtepi32_ps(lo), scale);
      x = _mm_min_ps(x, _mm_set1_ps(1.0f));
      _mm_storeu_ps(dst, _mm_max_ps(x, _mm_set1_ps(-1.0f)));
      src += 4;
      dst += 4;
   }
   if (n & 2)
   {
      int32_t pair;
      __m128i lo;
      __m128 x;
      memcpy(&pair, src, sizeof(pair));
      lo = _mm_unpacklo_epi16(_mm_setzero_si128(), _mm_cvtsi32_si128(pair));
      x = _mm_mul_ps(_mm_cvtepi32_ps(lo), scale);
      x = _mm_min_ps(x, _mm_set1_ps(1.0f));
      _mm_storel_pi((__m64*)dst, _mm_max_ps(x, _mm_set1_ps(-1.0f)));
   }
}

/* Put each signed sample in the high half of a 32-bit lane, as in
 * convert_s16_to_float. The scale absorbs the extra 16 bits. */
static unsigned audio_driver_widen_clamp_sse2(float *dst,
      const int16_t *src, unsigned n, float gain)
{
   size_t i = 0;
   __m128 scale = _mm_set1_ps(gain / 2147483648.0f);
   for (; i != (n & ~7u); i += 8)
   {
      __m128i pcm = _mm_loadu_si128((const __m128i*)(src + i));
      __m128i lo = _mm_unpacklo_epi16(_mm_setzero_si128(), pcm);
      __m128i hi = _mm_unpackhi_epi16(_mm_setzero_si128(), pcm);
      __m128 a = _mm_mul_ps(_mm_cvtepi32_ps(lo), scale);
      __m128 b = _mm_mul_ps(_mm_cvtepi32_ps(hi), scale);
      a = _mm_min_ps(a, _mm_set1_ps(1.0f));
      b = _mm_min_ps(b, _mm_set1_ps(1.0f));
      _mm_storeu_ps(dst + i, _mm_max_ps(a, _mm_set1_ps(-1.0f)));
      _mm_storeu_ps(dst + i + 4, _mm_max_ps(b, _mm_set1_ps(-1.0f)));
   }
   if (n & 6u)
      audio_widen_clamp_tail(dst + i, src + i, n, gain);
   return n & ~1u;
}

AUDIO_CLAMP_TARGET("avx")
static unsigned audio_driver_widen_clamp_avx(float *dst,
      const int16_t *src, unsigned n, float gain)
{
   size_t i = 0;
   __m256 scale = _mm256_set1_ps(gain / 2147483648.0f);
   for (; i != (n & ~7u); i += 8)
   {
      __m128i pcm = _mm_loadu_si128((const __m128i*)(src + i));
      __m128i lo = _mm_unpacklo_epi16(_mm_setzero_si128(), pcm);
      __m128i hi = _mm_unpackhi_epi16(_mm_setzero_si128(), pcm);
      __m256i both = _mm256_insertf128_si256(_mm256_castsi128_si256(lo), hi, 1);
      __m256 x = _mm256_mul_ps(_mm256_cvtepi32_ps(both), scale);
      x = _mm256_min_ps(x, _mm256_set1_ps(1.0f));
      _mm256_storeu_ps(dst + i, _mm256_max_ps(x, _mm256_set1_ps(-1.0f)));
   }
   if (n & 6u)
      audio_widen_clamp_tail(dst + i, src + i, n, gain);
   return n & ~1u;
}

AUDIO_CLAMP_TARGET("avx2")
static void audio_driver_scale_input_avx2(float *dst, const float *src,
      size_t samples, float gain)
{
   const __m256 volume = _mm256_set1_ps(gain);
   size_t i;
   for (i = 0; samples - i >= 8; i += 8)
      _mm256_storeu_ps(dst + i, _mm256_mul_ps(_mm256_loadu_ps(src + i), volume));
   for (; i < samples; i++)
      dst[i] = src[i] * gain;
}

/* Apply gain separately to each input before summing. The resampler
 * needs the full sum, including peaks beyond device range. */
AUDIO_CLAMP_TARGET("avx2")
static void audio_mix_pcm_synth_avx2(float *dst, const int16_t *src,
      const float *synth, size_t samples, float gain)
{
   const __m256 scale = _mm256_set1_ps(gain / 32768.0f);
   const __m256 volume = _mm256_set1_ps(gain);
   size_t i;
   for (i = 0; samples - i >= 8; i += 8)
   {
      __m256i pcm = _mm256_cvtepi16_epi32(
            _mm_loadu_si128((const __m128i*)(src + i)));
      __m256 game = _mm256_mul_ps(_mm256_cvtepi32_ps(pcm), scale);
      __m256 midi = _mm256_mul_ps(_mm256_loadu_ps(synth + i), volume);
      _mm256_storeu_ps(dst + i, _mm256_add_ps(game, midi));
   }
   for (; i < samples; i++)
      dst[i] = src[i] * (gain / 32768.0f) + synth[i] * gain;
}

AUDIO_CLAMP_TARGET("avx2")
static void audio_mix_float_synth_avx2(float *dst, const float *src,
      const float *synth, size_t samples, float gain)
{
   const __m256 volume = _mm256_set1_ps(gain);
   size_t i;
   for (i = 0; samples - i >= 8; i += 8)
   {
      __m256 game = _mm256_mul_ps(_mm256_loadu_ps(src + i), volume);
      __m256 midi = _mm256_mul_ps(_mm256_loadu_ps(synth + i), volume);
      _mm256_storeu_ps(dst + i, _mm256_add_ps(game, midi));
   }
   for (; i < samples; i++)
      dst[i] = src[i] * gain + synth[i] * gain;
}

AUDIO_CLAMP_TARGET("avx2")
static unsigned audio_driver_widen_clamp_avx2(float *dst,
      const int16_t *src, unsigned n, float gain)
{
   size_t i = 0;
   __m256 scale = _mm256_set1_ps(gain / 32768.0f);
   for (; i != (n & ~7u); i += 8)
   {
      __m256i pcm = _mm256_cvtepi16_epi32(
            _mm_loadu_si128((const __m128i*)(src + i)));
      __m256 x = _mm256_mul_ps(_mm256_cvtepi32_ps(pcm), scale);
      x = _mm256_min_ps(x, _mm256_set1_ps(1.0f));
      _mm256_storeu_ps(dst + i, _mm256_max_ps(x, _mm256_set1_ps(-1.0f)));
   }
   if (n & 6u)
      audio_widen_clamp_tail(dst + i, src + i, n, gain);
   return n & ~1u;
}

/* Slide an eight-lane window over the sign bits to select the
 * leading n % 8 samples without a scalar-to-float mask conversion. */
static const int32_t audio_scale_tail_mask[15] = {
   -1, -1, -1, -1, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0
};

/* Clear unordered lanes before min/max so NaNs become silence even
 * with finite-math optimizations. Mask the last partial driver span. */
#if !defined(_MSC_VER) || defined(__clang__)
AUDIO_CLAMP_TARGET("avx2")
#endif
static INLINE __m256 audio_driver_clip256(__m256i bits)
{
#if defined(_M_FP_FAST) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__)
   __m256i mag = _mm256_and_si256(bits, _mm256_set1_epi32(INT32_MAX));
   __m256i nan = _mm256_cmpgt_epi32(mag, _mm256_set1_epi32(0x7f800000));
   __m256 x = _mm256_castsi256_ps(_mm256_andnot_si256(nan, bits));
#else
   __m256 x = _mm256_castsi256_ps(bits);
   x = _mm256_and_ps(x, _mm256_cmp_ps(x, x, _CMP_ORD_Q));
#endif
   x = _mm256_min_ps(x, _mm256_set1_ps(1.0f));
   return _mm256_max_ps(x, _mm256_set1_ps(-1.0f));
}

AUDIO_CLAMP_TARGET("avx2")
static unsigned audio_driver_clamp_avx2(float *dst, const float *src, unsigned n)
{
   unsigned i = 0;
   for (; i < (n & ~7u); i += 8)
   {
      __m256i bits = _mm256_loadu_si256((const __m256i*)(src + i));
      _mm256_storeu_ps(dst + i, audio_driver_clip256(bits));
   }
   if (n & 7u)
   {
      __m256i mask = _mm256_loadu_si256((const __m256i*)(
            audio_scale_tail_mask + 7 - (n & 7u)));
      __m256i bits = _mm256_castps_si256(_mm256_maskload_ps(src + i, mask));
      _mm256_maskstore_ps(dst + i, mask, audio_driver_clip256(bits));
   }
   return n;
}

static INLINE __m128 audio_driver_scale_clamp4(__m128 input, __m128 gain)
{
   __m128i bits = _mm_castps_si128(_mm_mul_ps(input, gain));
   __m128i mag = _mm_and_si128(bits, _mm_set1_epi32(INT32_MAX));
   __m128i nan = _mm_cmpgt_epi32(mag, _mm_set1_epi32(0x7f800000));
   __m128 x = _mm_castsi128_ps(_mm_andnot_si128(nan, bits));
   x = _mm_min_ps(x, _mm_set1_ps(1.0f));
   return _mm_max_ps(x, _mm_set1_ps(-1.0f));
}

static unsigned audio_driver_scale_clamp_sse2(float *dst,
      const float *src, unsigned n, float gain)
{
   unsigned i = 0;
   for (; n - i >= 4; i += 4)
   {
      _mm_storeu_ps(dst + i, audio_driver_scale_clamp4(
               _mm_loadu_ps(src + i), _mm_set1_ps(gain)));
   }
   if (n & 2u)
   {
      __m128 pair = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)(src + i));
      _mm_storel_pi((__m64*)(dst + i), audio_driver_scale_clamp4(pair, _mm_set1_ps(gain)));
      i += 2;
   }
   return i;
}

/* AVX has no packed 256-bit integer compare. Under finite-math-only
 * the ordered comparison may disappear, so keep the SSE2 bit test. */
#if !defined(_M_FP_FAST) && (!defined(__FINITE_MATH_ONLY__) || !__FINITE_MATH_ONLY__)
#define AUDIO_DRIVER_HAVE_AVX_SCALE_CLAMP
AUDIO_CLAMP_TARGET("avx")
static unsigned audio_driver_scale_clamp_avx(float *dst,
      const float *src, unsigned n, float gain)
{
   unsigned i = 0;
   for (; i < (n & ~7u); i += 8)
   {
      __m256 x = _mm256_mul_ps(_mm256_loadu_ps(src + i), _mm256_set1_ps(gain));
      x = _mm256_and_ps(x, _mm256_cmp_ps(x, x, _CMP_ORD_Q));
      x = _mm256_min_ps(x, _mm256_set1_ps(1.0f));
      _mm256_storeu_ps(dst + i, _mm256_max_ps(x, _mm256_set1_ps(-1.0f)));
   }
   if (n & 7u)
   {
      __m256i mask = _mm256_loadu_si256((const __m256i*)(
            audio_scale_tail_mask + 7 - (n & 7u)));
      __m256 x = _mm256_mul_ps(_mm256_maskload_ps(src + i, mask), _mm256_set1_ps(gain));
      x = _mm256_and_ps(x, _mm256_cmp_ps(x, x, _CMP_ORD_Q));
      x = _mm256_min_ps(x, _mm256_set1_ps(1.0f));
      _mm256_maskstore_ps(dst + i, mask, _mm256_max_ps(x, _mm256_set1_ps(-1.0f)));
   }
   return n;
}
#endif

/* Each load reads one complete front pair, including at the end of
 * a ring span. Combine four frames before applying gain and clipping. */
AUDIO_CLAMP_TARGET("avx2")
static size_t audio_driver_gather_clamp_avx2(float *dst, const float *src,
      unsigned stride, size_t frames, float gain)
{
   size_t f = 0;
   for (; frames - f >= 4; f += 4, src += 4 * stride)
   {
      __m128 lo = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)src);
      __m128 hi = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)(src + 2 * stride));
      __m256 x;
      __m256i bits, mag, nan;
      lo = _mm_loadh_pi(lo, (const __m64*)(src + stride));
      hi = _mm_loadh_pi(hi, (const __m64*)(src + 3 * stride));
      x = _mm256_insertf128_ps(_mm256_castps128_ps256(lo), hi, 1);
      if (gain != 1.0f)
         x = _mm256_mul_ps(x, _mm256_set1_ps(gain));
      bits = _mm256_castps_si256(x);
      mag = _mm256_and_si256(bits, _mm256_set1_epi32(INT32_MAX));
      nan = _mm256_cmpgt_epi32(mag, _mm256_set1_epi32(0x7f800000));
      x = _mm256_castsi256_ps(_mm256_andnot_si256(nan, bits));
      x = _mm256_min_ps(x, _mm256_set1_ps(1.0f));
      _mm256_storeu_ps(dst + 2 * f, _mm256_max_ps(x, _mm256_set1_ps(-1.0f)));
   }
   return f;
}

/* With strict floating point the AVX ordered comparison also works
 * on AVX2 and saves the separate magnitude mask. */
#ifndef AUDIO_DRIVER_HAVE_AVX_SCALE_CLAMP
AUDIO_CLAMP_TARGET("avx2")
static unsigned audio_driver_scale_clamp_avx2(float *dst,
      const float *src, unsigned n, float gain)
{
   unsigned i = 0;
   for (; i < (n & ~7u); i += 8)
   {
      __m256i bits = _mm256_castps_si256(_mm256_mul_ps(
            _mm256_loadu_ps(src + i), _mm256_set1_ps(gain)));
      _mm256_storeu_ps(dst + i, audio_driver_clip256(bits));
   }
   if (n & 7u)
   {
      __m256i mask = _mm256_loadu_si256((const __m256i*)(
            audio_scale_tail_mask + 7 - (n & 7u)));
      __m256i bits = _mm256_castps_si256(_mm256_mul_ps(
            _mm256_maskload_ps(src + i, mask), _mm256_set1_ps(gain)));
      _mm256_maskstore_ps(dst + i, mask, audio_driver_clip256(bits));
   }
   return n;
}
#endif

#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
AUDIO_CLAMP_TARGET("avx512f")
static unsigned audio_driver_widen_clamp_avx512f(float *dst,
      const int16_t *src, unsigned n, float gain)
{
   size_t i = 0;
   __m512 scale = _mm512_set1_ps(gain / 32768.0f);
   for (; i != (n & ~15u); i += 16)
   {
      __m512i pcm = _mm512_cvtepi16_epi32(
            _mm256_loadu_si256((const __m256i*)(src + i)));
      __m512 x = _mm512_mul_ps(_mm512_cvtepi32_ps(pcm), scale);
      x = _mm512_min_ps(x, _mm512_set1_ps(1.0f));
      _mm512_storeu_ps(dst + i, _mm512_max_ps(x, _mm512_set1_ps(-1.0f)));
   }
   if (n & 14u)
   {
      /* AVX-512F can mask 32-bit stereo pairs without BW or VL. */
      unsigned count = n & 14u;
      __mmask16 pairs = (__mmask16)((1u << (count >> 1)) - 1u);
      __mmask16 mask = (__mmask16)((1u << count) - 1u);
      __m512i packed = _mm512_maskz_loadu_epi32(pairs, src + i);
      __m512i pcm = _mm512_cvtepi16_epi32(_mm512_castsi512_si256(packed));
      __m512 x = _mm512_mul_ps(_mm512_cvtepi32_ps(pcm), scale);
      x = _mm512_min_ps(x, _mm512_set1_ps(1.0f));
      _mm512_mask_storeu_ps(dst + i, mask, _mm512_max_ps(x, _mm512_set1_ps(-1.0f)));
   }
   return n & ~1u;
}

#if !defined(_MSC_VER) || defined(__clang__)
AUDIO_CLAMP_TARGET("avx512f")
#endif
static INLINE __m512 audio_driver_clip512(__m512i bits)
{
#if defined(_M_FP_FAST) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__)
   __m512i mag = _mm512_and_si512(bits, _mm512_set1_epi32(INT32_MAX));
   __mmask16 ordered = _mm512_cmple_epi32_mask(mag, _mm512_set1_epi32(0x7f800000));
#else
   __m512 input = _mm512_castsi512_ps(bits);
   __mmask16 ordered = _mm512_cmp_ps_mask(input, input, _CMP_ORD_Q);
#endif
   __m512 x = _mm512_maskz_min_ps(ordered, _mm512_castsi512_ps(bits),
      _mm512_set1_ps(1.0f));
   return _mm512_max_ps(x, _mm512_set1_ps(-1.0f));
}

AUDIO_CLAMP_TARGET("avx512f")
static unsigned audio_driver_clamp_avx512(float *dst, const float *src, unsigned n)
{
   unsigned i = 0;
   for (; i < (n & ~15u); i += 16)
   {
      __m512i bits = _mm512_loadu_si512(src + i);
      _mm512_storeu_ps(dst + i, audio_driver_clip512(bits));
   }
   if (n & 15u)
   {
      __mmask16 mask = (__mmask16)((1u << (n & 15u)) - 1u);
      __m512i bits = _mm512_maskz_loadu_epi32(mask, src + i);
      _mm512_mask_storeu_ps(dst + i, mask, audio_driver_clip512(bits));
   }
   return n;
}

AUDIO_CLAMP_TARGET("avx512f")
static unsigned audio_driver_scale_clamp_avx512(float *dst,
      const float *src, unsigned n, float gain)
{
   unsigned i = 0;
   for (; i < (n & ~15u); i += 16)
   {
      __m512i bits = _mm512_castps_si512(_mm512_mul_ps(
            _mm512_loadu_ps(src + i), _mm512_set1_ps(gain)));
      _mm512_storeu_ps(dst + i, audio_driver_clip512(bits));
   }
   /* Finish a short stereo span without staging scaled samples for
    * a second clamp pass or touching the next driver span. */
   if (n & 15u)
   {
      __mmask16 m = (__mmask16)((1u << (n & 15u)) - 1u);
      __m512i bits = _mm512_castps_si512(_mm512_maskz_mul_ps(m,
            _mm512_maskz_loadu_ps(m, src + i), _mm512_set1_ps(gain)));
      _mm512_mask_storeu_ps(dst + i, m, audio_driver_clip512(bits));
   }
   return n;
}
#endif
#undef AUDIO_CLAMP_TARGET
#endif

#if defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON)
static AUDIO_NEON_TARGET unsigned audio_driver_widen_clamp_neon(float *dst,
      const int16_t *src, unsigned n, float gain)
{
   const float scale = gain / 32768.0f;
   const float32x4_t hi = vdupq_n_f32(1.0f);
   const float32x4_t lo = vdupq_n_f32(-1.0f);
   unsigned i = 0;
   for (; n - i >= 8; i += 8)
   {
      int16x8_t pcm = vld1q_s16(src + i);
      float32x4_t a = vcvtq_f32_s32(vmovl_s16(vget_low_s16(pcm)));
      float32x4_t b = vcvtq_f32_s32(vmovl_s16(vget_high_s16(pcm)));
      a = vmulq_n_f32(a, scale);
      b = vmulq_n_f32(b, scale);
      vst1q_f32(dst + i, vmaxq_f32(lo, vminq_f32(hi, a)));
      vst1q_f32(dst + i + 4, vmaxq_f32(lo, vminq_f32(hi, b)));
   }
   if (n - i >= 4)
   {
      float32x4_t a = vcvtq_f32_s32(vmovl_s16(vld1_s16(src + i)));
      vst1q_f32(dst + i, vmaxq_f32(lo, vminq_f32(hi, vmulq_n_f32(a, scale))));
      i += 4;
   }
   for (; i < n; i++)
   {
      float x = src[i] * scale;
      dst[i] = x > 1.0f ? 1.0f : (x < -1.0f ? -1.0f : x);
   }
   return n;
}

/* Test the bits so finite-math optimizations cannot discard the
 * NaN-to-silence rule before min/max. */
static AUDIO_NEON_TARGET INLINE float32x4_t audio_driver_clip_neon(float32x4_t v)
{
   uint32x4_t bits = vreinterpretq_u32_f32(v);
   uint32x4_t mag = vandq_u32(bits, vdupq_n_u32(0x7fffffffu));
   v = vreinterpretq_f32_u32(vandq_u32(bits,
            vcleq_u32(mag, vdupq_n_u32(0x7f800000u))));
   return vmaxq_f32(vdupq_n_f32(-1.0f), vminq_f32(vdupq_n_f32(1.0f), v));
}

static AUDIO_NEON_TARGET INLINE unsigned audio_driver_clip_span_neon(
      float *dst, const float *src, unsigned n, float gain, bool scale)
{
   unsigned i = 0;
   for (; n - i >= 8; i += 8)
   {
      float32x4_t a = vld1q_f32(src + i);
      float32x4_t b = vld1q_f32(src + i + 4);
      if (scale)
      {
         a = vmulq_n_f32(a, gain);
         b = vmulq_n_f32(b, gain);
      }
      vst1q_f32(dst + i, audio_driver_clip_neon(a));
      vst1q_f32(dst + i + 4, audio_driver_clip_neon(b));
   }
   if (n - i >= 4)
   {
      float32x4_t a = vld1q_f32(src + i);
      if (scale)
         a = vmulq_n_f32(a, gain);
      vst1q_f32(dst + i, audio_driver_clip_neon(a));
      i += 4;
   }
   if (n - i >= 2)
   {
      float32x2_t pair = vld1_f32(src + i);
      float32x4_t a = vcombine_f32(pair, pair);
      if (scale)
         a = vmulq_n_f32(a, gain);
      vst1_f32(dst + i, vget_low_f32(audio_driver_clip_neon(a)));
      i += 2;
   }
   return i;
}

static AUDIO_NEON_TARGET unsigned audio_driver_clamp_neon(float *dst,
      const float *src, unsigned n)
{
   return audio_driver_clip_span_neon(dst, src, n, 1.0f, false);
}

static AUDIO_NEON_TARGET unsigned audio_driver_scale_clamp_neon(float *dst,
      const float *src, unsigned n, float gain)
{
   return audio_driver_clip_span_neon(dst, src, n, gain, true);
}
#endif

/* Clip only after the ratio decision. Resampling and voice mixing
 * must see the original amplitude of each front channel. */
static AUDIO_SIMD_BASE void audio_driver_gather_clamp(float *dst, const float *src,
      unsigned stride, size_t frames, float gain)
{
   size_t f = 0;
#ifdef __SSE2__
   if (audio_upmix_simd_enabled && audio_clamp_simd_enabled)
   {
      const __m128 scale = _mm_set1_ps(gain);
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
      if (audio_driver_gather_avx2 && frames >= 8)
      {
         f = audio_driver_gather_clamp_avx2(dst, src, stride, frames, gain);
         src += f * stride;
      }
#endif
      for (; f + 1 < frames; f += 2, src += 2 * stride)
      {
         __m128 x = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)src);
         __m128i bits, magnitude, nan;
         x = _mm_loadh_pi(x, (const __m64*)(src + stride));
         bits = _mm_castps_si128(gain == 1.0f ? x : _mm_mul_ps(x, scale));
         magnitude = _mm_and_si128(bits, _mm_set1_epi32(INT32_MAX));
         nan = _mm_cmpgt_epi32(magnitude, _mm_set1_epi32(0x7f800000));
         x = _mm_castsi128_ps(_mm_andnot_si128(nan, bits));
         x = _mm_min_ps(x, _mm_set1_ps(1.0f));
         _mm_storeu_ps(dst + 2 * f, _mm_max_ps(x, _mm_set1_ps(-1.0f)));
      }
   }
#endif
   for (; f < frames; f++, src += stride)
   {
      unsigned k;
      for (k = 0; k < 2; k++)
      {
         float v = gain == 1.0f ? src[k] : src[k] * gain;
         uint32_t bits;
         memcpy(&bits, &v, sizeof(bits));
         dst[2 * f + k] = (bits & 0x7fffffffu) > 0x7f800000u ? 0.0f :
               (v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v);
      }
   }
}

/* Copy or sanitize in place without modifying borrowed core/ring input. */
static AUDIO_SIMD_BASE void audio_driver_copy_clamp(float *buf, const float *input,
      unsigned total_samples)
{
   unsigned i              = 0;

#if (defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON))
   if (audio_clamp_simd_enabled)
      i = audio_driver_clamp_neon(buf, input, total_samples);
#elif defined(__SSE__) && (defined(__SSE2__) \
      || !defined(__FINITE_MATH_ONLY__) || !__FINITE_MATH_ONLY__)
   if (audio_clamp_simd_enabled)
   {
      __m128 vpos1 = _mm_set1_ps( 1.0f);
      __m128 vneg1 = _mm_set1_ps(-1.0f);
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
      if (total_samples >= 32 && audio_driver_wide_clamp)
      {
         audio_driver_wide_clamp(buf, input, total_samples);
         return;
      }
#endif
      for (; total_samples - i >= 4; i += 4)
      {
         __m128 v = _mm_loadu_ps(input + i);
#if defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__
         /* Clang can fold even the ordered SIMD comparison to true.
          * Clear NaNs before min/max can turn them into full scale. */
         __m128i bits = _mm_castps_si128(v);
         __m128i magnitude = _mm_and_si128(bits, _mm_set1_epi32(INT32_MAX));
         __m128i nan = _mm_cmpgt_epi32(magnitude, _mm_set1_epi32(0x7f800000));
         v = _mm_castsi128_ps(_mm_andnot_si128(nan, bits));
#else
         v = _mm_and_ps(v, _mm_cmpord_ps(v, v));
#endif
         v        = _mm_min_ps(v, vpos1);
         v        = _mm_max_ps(v, vneg1);
         _mm_storeu_ps(buf + i, v);
      }
   }
#endif
   for (; i < total_samples; i++)
   {
      /* NaN fails both ordered comparisons below, so test for it
       * explicitly. The test is done on the bit pattern rather than
       * as (v != v) because -Ofast (HAVE_C_A7A7) implies -ffast-math,
       * under which the compiler is entitled to fold that to false.
       * Zero matches wav_to_s16's handling of non-finite input. */
      uint32_t bits;
      buf[i] = input[i];
      memcpy(&bits, &buf[i], sizeof(bits));
      if      ((bits & 0x7FFFFFFFu) > 0x7F800000u)
         buf[i] =  0.0f;
      else if (buf[i] >  1.0f)
         buf[i] =  1.0f;
      else if (buf[i] < -1.0f)
         buf[i] = -1.0f;
   }
}

/* Only the final device conversion may clip before storing. When voices
 * follow, they must be summed with the full amplified signal first. */
static void audio_driver_widen_amplified(float *dst, const int16_t *src,
      unsigned samples, float gain)
{
#if defined(AUDIO_MIX_HAVE_AVX2_TARGET) || defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON)
   /* Normalized PCM has magnitude at most one. Only non-finite gains
    * need the NaN-aware fallback (including zero times infinity). */
   uint32_t bits;
   memcpy(&bits, &gain, sizeof(bits));
   if ((bits & 0x7fffffffu) < 0x7f800000u)
   {
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
      if (audio_driver_widen_clamp)
      {
         audio_driver_widen_clamp(dst, src, samples, gain);
         return;
      }
#else
      if (audio_clamp_simd_enabled)
      {
         audio_driver_widen_clamp_neon(dst, src, samples, gain);
         return;
      }
#endif
   }
#endif
   convert_s16_to_float(dst, src, samples, gain);
   audio_driver_copy_clamp(dst, dst, samples);
}

/* Pause tracking silences this prefix before recording or writing it.
 * A mixer still needs initialized samples for the entire block. */
static void audio_driver_widen_output(const audio_driver_state_t *audio_st,
      float *dst, const int16_t *src,
      unsigned stride, unsigned samples, float gain, uint32_t aflags)
{
   unsigned skip = audio_st->pause_mute_frames;
   bool needs_clamp = gain > 1.0f || gain < -1.0f;
#ifdef HAVE_AUDIOMIXER
   if (aflags & AUDIO_FLAG_MIXER_ACTIVE)
   {
      needs_clamp = false;
      skip = 0;
   }
#else
   (void)aflags;
#endif
   if (skip)
   {
      if (skip >= samples / 2)
         return;
      dst     += skip * 2;
      src     += (size_t)skip * stride;
      samples -= skip * 2;
   }
   if (stride > 2)
   {
      audio_gather_pcm_gain_f32(dst, src, stride, 1, samples / 2, gain);
      if (needs_clamp)
         audio_driver_copy_clamp(dst, dst, samples);
   }
   else if (needs_clamp)
      audio_driver_widen_amplified(dst, src, samples, gain);
   else
      convert_s16_to_float(dst, src, samples, gain);
}

/* With fast math, the compiler may use a different vector cosine
 * when filling the table than when applying the ramp. */
#if !defined(__FAST_MATH__) && !defined(_M_FP_FAST)
#define AUDIO_PAUSE_CACHE_COSINE
#endif

#if defined(AUDIO_PAUSE_CACHE_COSINE) || defined(__aarch64__)
#define AUDIO_RESUME_CACHE_COSINE
/* Both directions use the same cosine. Keep the final add or subtract
 * separate: deriving one gain from the other would round it twice.
 * Initialise before starting the audio worker, then only read it. */
static float audio_pause_cosine[AUDIO_PAUSE_TAIL_FRAMES];
static bool audio_pause_cosine_ready;

static void audio_driver_init_pause_cosine(void)
{
   unsigned i;
#ifndef AUDIO_PAUSE_CACHE_COSINE
   /* AArch64 vector cosf can differ from scalar cosf for the same
    * frame. Force scalar evaluation once so splitting a fade across
    * driver spans cannot change which cosine a frame receives. */
   volatile float *table = audio_pause_cosine;
#else
   float *table = audio_pause_cosine;
#endif
   if (audio_pause_cosine_ready)
      return;
   for (i = 0; i < AUDIO_PAUSE_TAIL_FRAMES; i++)
      table[i] = cosf((float)M_PI * (float)(i + 1)
            / (float)AUDIO_PAUSE_TAIL_FRAMES);
   audio_pause_cosine_ready = true;
}
#endif

/* The resume gain is in [0, 1], so a PCM16 sample stays in range.
 * Round halfway away from zero as in audio_float_to_s16_sat, without
 * normalising to float and scaling back to PCM units. */
static INLINE int16_t audio_driver_resume_s16(int16_t sample, float gain)
{
   float scaled = (float)sample * gain;
   return (int16_t)(scaled + (sample < 0 ? -0.5f : 0.5f));
}

#if defined(AUDIO_PAUSE_CACHE_COSINE) && defined(__SSE2__) && !defined(__FMA__) && !defined(__FMA4__) \
      && (!defined(__i386__) || defined(__SSE_MATH__))
#define AUDIO_RESUME_SSE2
/* Each sample occupies the high half of a signed 32-bit lane. Scale
 * the gain by 2^-16 to compensate before rounding half away from zero. */
static INLINE __m128i audio_resume_half_sse2(__m128i samples, __m128 gain)
{
   __m128 bias = _mm_or_ps(_mm_set1_ps(0.5f),
         _mm_castsi128_ps(_mm_and_si128(samples, _mm_set1_epi32(INT32_MIN))));
   __m128 scaled = _mm_mul_ps(_mm_cvtepi32_ps(samples), gain);
   return _mm_cvttps_epi32(_mm_add_ps(scaled, bias));
}
#endif

#if defined(__SSE2__)
static bool audio_pause_history_wide;
#endif

static void audio_driver_pause_history(audio_driver_state_t *audio_st,
      const void *buf, size_t num_frames, bool is_float, unsigned stride);

/**
 * audio_driver_pause_track_from:
 * @src        : source samples, either @buf or a separate input block.
 * @buf        : interleaved stereo, the last buffer before the device.
 * @num_frames : frame count in @buf.
 * @is_float   : whether @buf is float rather than int16.
 *
 * Applies the resume ramp if one is outstanding, drops what a pause left
 * in the pipeline, and keeps a copy of the tail for the pause concealment
 * to continue from. Belongs on the last buffer before the device so it
 * sees exactly what is played. See audio_driver_pause_fade().
 **/
static void audio_driver_pause_track_from(audio_driver_state_t *audio_st,
      const void *src,
      void *buf, size_t num_frames, bool is_float)
{
   const void *history = buf;
   if (num_frames < 1)
      return;

   /* A separate unity-rate input needs copying only past the region
    * overwritten by the mute and the ramp. */
   if (src != buf)
   {
      size_t first = MAX(audio_st->pause_mute_frames, audio_st->fade_in_frames);
      size_t fb = 2 * (is_float ? sizeof(float) : sizeof(int16_t));
      if (first < num_frames)
         memcpy((uint8_t*)buf + first * fb, (const uint8_t*)src + first * fb,
               (num_frames - first) * fb);
   }

   if (audio_st->fade_in_frames > 0)
   {
      size_t n = (audio_st->fade_in_frames < num_frames)
            ? audio_st->fade_in_frames : num_frames;
      size_t j;
      /* The mute below replaces this prefix with silence. It still
       * consumes ramp time, so keep j relative to the original block. */
      j = audio_st->pause_mute_frames;
#ifdef AUDIO_RESUME_SSE2
      if (audio_upmix_simd_enabled && audio_pause_cosine_ready)
      {
         const float *cosine = audio_pause_cosine + (AUDIO_PAUSE_TAIL_FRAMES
               - audio_st->fade_in_frames);
         if (is_float)
            for (; j + 3 < n; j += 4)
            {
               const float *in = (const float*)src + 2 * j;
               float *out = (float*)buf + 2 * j;
               __m128 g = _mm_mul_ps(_mm_sub_ps(_mm_set1_ps(1.0f), _mm_loadu_ps(cosine + j)),
                     _mm_set1_ps(0.5f));
               _mm_storeu_ps(out, _mm_mul_ps(_mm_loadu_ps(in), _mm_unpacklo_ps(g, g)));
               _mm_storeu_ps(out + 4, _mm_mul_ps(_mm_loadu_ps(in + 4), _mm_unpackhi_ps(g, g)));
            }
         else
            for (; j + 3 < n; j += 4)
            {
               __m128i v = _mm_loadu_si128((const __m128i*)((const int16_t*)src + 2 * j));
               __m128 g = _mm_mul_ps(_mm_sub_ps(_mm_set1_ps(1.0f), _mm_loadu_ps(cosine + j)),
                     _mm_set1_ps(0.5f / 65536.0f));
               __m128i lo = audio_resume_half_sse2(_mm_unpacklo_epi16(_mm_setzero_si128(), v),
                     _mm_unpacklo_ps(g, g));
               __m128i hi = audio_resume_half_sse2(_mm_unpackhi_epi16(_mm_setzero_si128(), v),
                     _mm_unpackhi_ps(g, g));
               _mm_storeu_si128((__m128i*)((int16_t*)buf + 2 * j), _mm_packs_epi32(lo, hi));
            }
      }
#endif
      for (; j < n; j++)
      {
         /* Progress against the whole ramp, not what is left of it: the
          * counter falls as the ramp is spent, so measuring from it would
          * restart the gain near zero at the head of every buffer. */
         unsigned done  = AUDIO_PAUSE_TAIL_FRAMES
               - audio_st->fade_in_frames + (unsigned)j + 1;
#ifdef AUDIO_RESUME_CACHE_COSINE
         float cosine = audio_pause_cosine_ready ? audio_pause_cosine[done - 1]
               : cosf((float)M_PI * (float)done / (float)AUDIO_PAUSE_TAIL_FRAMES);
         float g = 0.5f * (1.0f - cosine);
#else
         float    g     = 0.5f * (1.0f - cosf((float)M_PI * (float)done
               / (float)AUDIO_PAUSE_TAIL_FRAMES));
#endif
         if (is_float)
         {
            const float *in = (const float*)src + 2 * j;
            float *out = (float*)buf + 2 * j;
            float left = in[0], right = in[1];
            out[0] = left * g;
            out[1] = right * g;
         }
         else
         {
            const int16_t *in = (const int16_t*)src + 2 * j;
            int16_t *out = (int16_t*)buf + 2 * j;
            out[0] = audio_driver_resume_s16(in[0], g);
            out[1] = audio_driver_resume_s16(in[1], g);
         }
      }
      audio_st->fade_in_frames -= (unsigned)n;
   }

   /* Drop what the pipeline was still holding when the pause tail was
    * written straight to the device ahead of it. */
   if (audio_st->pause_mute_frames > 0)
   {
      size_t n = (audio_st->pause_mute_frames < num_frames)
            ? audio_st->pause_mute_frames : num_frames;
      memset(buf, 0, n * 2 * (is_float ? sizeof(float) : sizeof(int16_t)));
      audio_st->pause_mute_frames -= (unsigned)n;
      /* The tap still receives the actual output. History can fill
       * silence directly instead of widening a buffer of PCM zeros. */
      if (n == num_frames)
         history = NULL;
   }

#if defined(HAVE_RECORD_MEDIACODEC) || defined(HAVE_PYROWAVE) || defined(RECORD_AUDIO_TAP_TEST)
   {
      struct record_audio_tap *tap = (struct record_audio_tap*)
         AUDIO_DRIVER_PTR_GET(&audio_st->record_tap);
      if (tap)
         record_audio_tap_push(tap, buf, num_frames, is_float,
               audio_st->out_rate);
   }
#endif
   audio_driver_pause_history(audio_st, history, num_frames, is_float, 2);
}

static void audio_driver_pause_history(audio_driver_state_t *audio_st,
      const void *buf, size_t num_frames, bool is_float, unsigned stride)
{
   /* Keep the tail of what is about to be played, for the pause
    * concealment to continue from. */
   {
      size_t first = 0;
      size_t n     = num_frames;
      size_t left;
      if (n > AUDIO_PAUSE_HIST_FRAMES)
      {
         first = n - AUDIO_PAUSE_HIST_FRAMES;
         n     = AUDIO_PAUSE_HIST_FRAMES;
      }
      left = n;
      while (left)
      {
         size_t span = AUDIO_PAUSE_HIST_FRAMES - audio_st->pause_hist_pos;
         float *dst = audio_st->pause_hist + audio_st->pause_hist_pos * 2;
         if (span > left)
            span = left;
         /* A muted prefix has no source samples to stage. */
         if (!buf)
            memset(dst, 0, span * 2 * sizeof(float));
         else if (is_float)
            memcpy(dst, (const float*)buf + first * 2, span * 2 * sizeof(float));
         else if (stride > 2)
            audio_gather_pcm_f32(dst, (const int16_t*)buf + first * stride,
                  stride, 1, span);
         else
         {
            const int16_t *src = (const int16_t*)buf + first * 2;
#if defined(__SSE2__)
            /* Amortize the converter call over a contiguous ring span. */
            if (audio_pause_history_wide && span >= 32)
               convert_s16_to_float(dst, src, span * 2, 1.0f);
            else
#endif
            {
               size_t i;
               for (i = 0; i < span * 2; i++)
                  dst[i] = (float)src[i] * (1.0f / 0x8000);
            }
         }
         audio_st->pause_hist_pos =
               (audio_st->pause_hist_pos + (unsigned)span) % AUDIO_PAUSE_HIST_FRAMES;
         first += span;
         left -= span;
         if (!left)
            memcpy(audio_st->last_out, dst + (span - 1) * 2,
                  2 * sizeof(float));
      }
      audio_st->pause_hist_fill =
            (audio_st->pause_hist_fill + (unsigned)n
                  > AUDIO_PAUSE_HIST_FRAMES)
            ? AUDIO_PAUSE_HIST_FRAMES
            : audio_st->pause_hist_fill + (unsigned)n;
   }
}

static INLINE void audio_driver_pause_track(audio_driver_state_t *audio_st,
      void *buf, size_t num_frames, bool is_float)
{
   audio_driver_pause_track_from(audio_st, buf, buf, num_frames, is_float);
}

/**
 * audio_driver_resume_topup:
 *
 * Fills the device with silence before the first buffer after a resume.
 * The runloop hands nothing over between the last write of a pause and the
 * first of resumed core audio, so the device drains, and rate control
 * refills it too slowly to keep the driver's pulls whole.
 *
 * On the first flush rather than at the resume, so it lands after that hole
 * whatever its length. A blocking writer's fill stops at rate control's
 * setpoint, half the buffer: filled past it, the writes that follow wait
 * for the surplus to play out, a hitch on every resume. Chunked against a
 * driver's per-write limit and bounded by write_avail(), so a blocking
 * write cannot wait on it.
 **/
static void audio_driver_resume_topup(audio_driver_state_t *audio_st, size_t frames)
{
   const audio_driver_t *audio = audio_st->current_audio;
   static const float zeros[1024 * 2] = {0};
   size_t fb = audio_driver_dev_frame_bytes(audio_st);
   size_t room;
   size_t limit;

   audio_st->resume_topup_pending = false;
   if (     !audio || !audio->write || !audio->write_avail
         || !audio_st->context_audio_data
         || audio_st->buffer_size == 0)
      return;
   room = audio->write_avail(audio_st->context_audio_data);
   if (!(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK))
   {
      size_t keep = audio_st->buffer_size / 2;
      room = (room > keep) ? room - keep : 0;
      /* The pump cannot move silence into an empty endpoint until
       * its next event. Leave the synchronous writer space for the
       * batch that follows immediately, even when write_avail()
       * counts that endpoint as free. */
      if (room && !audio_st->pipe_threaded && audio->queue_write_avail)
      {
         size_t queue = audio->queue_write_avail(audio_st->context_audio_data);
         size_t batch = audio_driver_output_bound(audio_st->src_ratio_orig
               * (1.0 + audio_st->rate_control_delta), frames) * fb;
         room = MIN(room, queue > batch ? queue - batch : 0);
      }
   }
   room -= room % fb;
   limit = room;
   while (room >= fb)
   {
      size_t n = MIN(room, limit);
      void *region = NULL;
      ssize_t written;
      if (audio->write_begin && audio->write_end)
      {
         size_t span = audio->write_begin(audio_st->context_audio_data, n, &region);
         span -= span % fb;
         if (region && span)
         {
            n = span;
            memset(region, 0, n);
         }
         else if (region)
         {
            audio->write_end(audio_st->context_audio_data, 0);
            region = NULL;
         }
      }
      if (region)
         written = audio->write_end(audio_st->context_audio_data, n);
      else
      {
         n = MIN(n, sizeof(zeros));
         n -= n % fb;
         if (!n)
            break;
         written = audio->write(audio_st->context_audio_data, zeros, n);
      }
      if (written <= 0 || (size_t)written > n || (size_t)written % fb)
         break;
      room -= (size_t)written;
      if ((size_t)written < n)
         limit = (size_t)written;
   }
}

/* A wide render source stays live through the synchronous flush. */
struct audio_front_view
{
   const void *src;
   void *dst;
   unsigned stride;
};

static INLINE int16_t *audio_driver_front_make(audio_driver_state_t *st,
      const void *data, size_t frames, const struct audio_front_view *view);

#ifdef __SSE2__
/* The first six samples are contiguous. The final pair occupies the
 * last lane of a second load ending exactly at the frame boundary. */
static INLINE void audio_pack_canonical_71(int16_t *out, const int16_t *in)
{
   __m128 a = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)in));
   __m128 b = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)(in + 3)));
   __m128 tail = _mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 3, 2, 2));
   _mm_storeu_si128((__m128i*)out,
         _mm_castps_si128(_mm_shuffle_ps(a, tail, _MM_SHUFFLE(2, 0, 1, 0))));
}
#endif

/* Canonical frames have holes between speaker groups. Compact directly
 * into the device span, keeping the final pair in its source order. */
static const float *audio_stage_canonical_s16(audio_driver_state_t *st,
      void *dst, size_t first, size_t n, const void *src)
{
   const struct audio_record_source *core = (const struct audio_record_source*)src;
   const int16_t *in = (const int16_t*)core->data + first * AUDIO_PIPE_CANON_CHANNELS;
   int16_t *out = (int16_t*)dst;
   unsigned ch = st->out_channels;
   unsigned last = core->layout == AUDIO_LAYOUT_5POINT1 ? 4 : 9;
   size_t f;
   if (ch == 4)
   {
      f = 0;
#ifdef __SSE2__
      if (audio_upmix_simd_enabled)
         for (; f + 1 < n; f += 2, out += 8, in += 2 * AUDIO_PIPE_CANON_CHANNELS)
         {
            __m128 a = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)in));
            __m128 b = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)(in + AUDIO_PIPE_CANON_CHANNELS)));
            _mm_storeu_si128((__m128i*)out,
                  _mm_castps_si128(_mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0))));
         }
#endif
      for (; f < n; f++, out += 4, in += AUDIO_PIPE_CANON_CHANNELS)
      {
         memcpy(out, in, 2 * sizeof(*out));
         memcpy(out + 2, in + 4, 2 * sizeof(*out));
      }
   }
   else if (ch == 6)
   {
      for (f = 0; f + 1 < n; f += 2, out += 12, in += 2 * AUDIO_PIPE_CANON_CHANNELS)
      {
         memcpy(out, in, 4 * sizeof(*out));
         memcpy(out + 4, in + last, 2 * sizeof(*out));
         memcpy(out + 6, in + AUDIO_PIPE_CANON_CHANNELS, 4 * sizeof(*out));
         memcpy(out + 10, in + AUDIO_PIPE_CANON_CHANNELS + last, 2 * sizeof(*out));
      }
      if (f < n)
      {
         memcpy(out, in, 4 * sizeof(*out));
         memcpy(out + 4, in + last, 2 * sizeof(*out));
      }
   }
#ifdef __SSE2__
   else if (audio_upmix_simd_enabled)
   {
      for (f = 0; f + 1 < n; f += 2, out += 16, in += 2 * AUDIO_PIPE_CANON_CHANNELS)
      {
         audio_pack_canonical_71(out, in);
         audio_pack_canonical_71(out + 8, in + AUDIO_PIPE_CANON_CHANNELS);
      }
      if (f < n)
         audio_pack_canonical_71(out, in);
   }
#endif
   else
      for (f = 0; f < n; f++, out += 8, in += AUDIO_PIPE_CANON_CHANNELS)
      {
         memcpy(out, in, 6 * sizeof(*out));
         memcpy(out + 6, in + 9, 2 * sizeof(*out));
      }
   return NULL;
}

/* Surround and headphone renderers can widen PCM. Keep float staging when
 * a tap needs the float mix or the output clock tracks float production. */
static INLINE bool audio_driver_accepts_identity_pcm(audio_driver_state_t *st,
      uint32_t flags)
{
   if (!(flags & AUDIO_FLAG_USE_FLOAT))
      return true;
   if (st->out_channels > 2 ? !st->upmix_buf : !st->virtualize)
      return false;
#ifdef HAVE_PYROWAVE
   if (audio_driver_pyrowave_output)
      return false;
#endif
#if defined(HAVE_RECORD_MEDIACODEC) || defined(HAVE_PYROWAVE) || defined(RECORD_AUDIO_TAP_TEST)
   if (AUDIO_DRIVER_PTR_GET(&st->record_tap))
      return false;
#endif
   return true;
}

/* At unity rate the device or headphone renderer can consume PCM.
 * Callers have excluded the resume ramp and pause mute. */
static void audio_driver_write_identity_s16(audio_driver_state_t *audio_st,
      const audio_driver_t *audio, const int16_t *data, size_t frames,
      const struct audio_front_view *fronts)
{
   {
      const struct audio_record_source *core = fronts ? audio_driver_extra_source(audio_st) : NULL;
      ssize_t w;
      bool ears = audio_st->virtualize && audio_st->out_channels <= 2;
      bool dev_float = (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_USE_FLOAT) != 0;
      if (core && core->borrow_extras && !core->floating &&
            core->data == fronts->src &&
            (core->channels == AUDIO_PIPE_CANON_CHANNELS ||
             (!audio_st->pipe_threaded && core->channels == audio_st->extra.channels + 2)) &&
            core->layout == (audio_st->extra.positions | AUDIO_LAYOUT_STEREO) &&
            frames <= audio_st->upmix_frames &&
            frames <= audio_st->extra.out_frames &&
#ifdef HAVE_PYROWAVE
            !audio_driver_pyrowave_output &&
#endif
            (ears || (audio_st->out_channels > 2 && audio_st->upmix_buf &&
             audio_st->upmix.layout == audio_st->out_layout &&
             audio_st->upmix.channels == audio_st->out_channels)))
      {
         bool remap = !ears && !audio_driver_has_quad_pairs(audio_st) &&
               !audio_driver_has_full_layout(audio_st, audio_st->out_layout, audio_st->out_channels);
#if defined(HAVE_RECORD_MEDIACODEC) || defined(HAVE_PYROWAVE) || defined(RECORD_AUDIO_TAP_TEST)
         if (AUDIO_DRIVER_PTR_GET(&audio_st->record_tap))
         {
            audio_driver_front_make(audio_st, data, frames, fronts);
            audio_driver_pause_track(audio_st, (void*)data, frames, false);
         }
         else
#endif
            audio_driver_pause_history(audio_st, core->data, frames, false, core->channels);
         if (!remap && !dev_float && audio_st->out_channels > 4)
            audio_upmix_track_bass_s16(&audio_st->upmix, (const int16_t*)core->data,
                  core->channels, frames);
         AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_WROTE);
         audio_st->extra.out_frames = 0;
         if (remap)
            w = audio_driver_stage_write(audio_st, audio, audio_stage_remap_pcm,
                  core, frames, audio_driver_dev_frame_bytes(audio_st),
                  dev_float ? (uint8_t*)audio_st->upmix_buf : (uint8_t*)audio_st->upmix_i16, true);
         else if (ears || dev_float)
         {
            audio_stage_upmix_src_t u;
            u.in = core->data;
            u.front_stride = core->channels;
            u.floating = false;
            u.merge = true;
            if (ears)
               w = audio_driver_write_ears(audio_st, audio, &u, frames, dev_float, true);
            else
               w = audio_driver_stage_write(audio_st, audio, audio_stage_upmix_f32,
                     &u, frames, audio_st->out_channels * sizeof(float),
                     (uint8_t*)audio_st->upmix_buf, true);
         }
         else if (core->channels == AUDIO_PIPE_CANON_CHANNELS)
            w = audio_driver_stage_write(audio_st, audio, audio_stage_canonical_s16,
                  core, frames, audio_st->out_channels * sizeof(int16_t),
                  (uint8_t*)audio_st->upmix_i16, true);
         else
            w = audio_driver_stage_write(audio_st, audio, NULL, NULL, frames,
                  core->channels * sizeof(int16_t), (uint8_t*)core->data, true);
      }
      else
      {
         audio_driver_front_make(audio_st, data, frames, fronts);
         audio_driver_pause_track(audio_st, (void*)data, frames, false);
         AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_WROTE);
         w = audio_driver_write_frames(audio_st, audio, data, frames, false, true);
      }
      /* A borrowed stereo span expires on return. Fronts split from a
       * wide ring already occupy consumer scratch. The integer DSP's
       * input scratch also stays owned until the pending write drains.
       * The menu's immutable silence lasts for the entire process. */
      if (     audio_st->pipe_threaded && audio_st->pipe_scratch
            && data != audio_st->input_data_int16
#if defined(HAVE_THREADS) && defined(HAVE_MENU)
            && data != audio_menu_silence_int16
#endif
            && (const void*)data != audio_st->pipe_scratch
            && audio_st->out_channels <= 2
            && !audio_st->virtualize)
      {
         size_t bytes = frames * 2 * sizeof(int16_t);
         if (w >= 0 && (size_t)w < bytes)
         {
            memmove(audio_st->pipe_scratch,
                  (const uint8_t*)data + w, bytes - (size_t)w);
            audio_st->pipe_pending       = audio_st->pipe_scratch;
            audio_st->pipe_pending_bytes = bytes - (size_t)w;
         }
      }
      else
         audio_driver_retain_output(audio_st, data, frames, w);
      audio_st->sink_offered_raw += (uint64_t)frames;
      if (!audio_st->pipe_threaded)
         audio_st->sink_offered  += (double)frames * audio_st->src_ratio_orig / audio_st->src_ratio_curr;
      if (w > 0)
         audio_st->sink_accepted += (uint64_t)w / audio_driver_dev_frame_bytes(audio_st);
   }
   audio_driver_sink_refused(audio_st);
   if (!audio_st->pipe_threaded)
      audio_driver_sink_poll(audio_st);
}

/* One run of the flush's output stage: @in_now frames of the input from
 * @in_off, through the bypass's copy or the resampler, into @out_f. The
 * frames produced, which may be fewer than the bound.
 *
 * @view receives the borrowed float input for an int16 bypass without
 * mixer voices. Narrowing saturates, so only a pause mute or ramp needs
 * a writable destination. The caller supplies it when finishing. */
static size_t audio_driver_flush_produce(audio_driver_state_t *audio_st,
      struct resampler_data *src_data, const void *in_all,
      const int16_t *s16_in, unsigned input_stride, float gain,
      size_t in_off, size_t in_now, float *out_f,
      bool bypass, uint32_t aflags, bool *sanitized, const float **view)
{
   /* The deferred int16 bypass has no float input to advance. */
   src_data->data_in      = in_all ? (const float*)in_all + in_off * input_stride : NULL;
   src_data->input_frames = in_now;
   src_data->data_out     = out_f;
   *sanitized             = false;
   if (bypass)
   {
      if (s16_in)
      {
         audio_driver_widen_output(audio_st, out_f, s16_in + in_off * input_stride,
               input_stride, (unsigned)in_now * 2, gain, aflags);
         *sanitized = true;
      }
      else if (input_stride > 2)
      {
         size_t skip = MIN(in_now, audio_st->pause_mute_frames);
         if (skip < in_now)
            audio_driver_gather_clamp(out_f + skip * 2,
                  src_data->data_in + skip * input_stride,
                  input_stride, in_now - skip, gain);
         *sanitized = true;
      }
      else if ((aflags & AUDIO_FLAG_USE_FLOAT)
#ifdef HAVE_AUDIOMIXER
            && !(aflags & AUDIO_FLAG_MIXER_ACTIVE)
#endif
         )
      {
         size_t skip = MIN(in_now, audio_st->pause_mute_frames);
         unsigned n = (unsigned)(in_now - skip) * 2;
         const float *input = src_data->data_in + skip * 2;
         out_f += skip * 2;
#ifdef AUDIO_DRIVER_HAVE_SCALE_CLAMP
         if (gain != 1.0f)
         {
            /* Stereo spans always contain complete pairs. */
            audio_driver_scale_clamp(out_f, input, n, gain);
         }
         else
#endif
            audio_driver_copy_clamp(out_f, input, n);
         *sanitized = true;
      }
      else if (view
            && !(aflags & AUDIO_FLAG_USE_FLOAT)
#ifdef HAVE_AUDIOMIXER
            && !(aflags & AUDIO_FLAG_MIXER_ACTIVE)
#endif
            )
         *view = src_data->data_in;
      else if (out_f != src_data->data_in)
         memcpy(out_f, src_data->data_in, in_now * 2 * sizeof(float));
      src_data->output_frames = in_now;
   }
   else if (audio_st->resampler_data)
      audio_st->resampler->process(audio_st->resampler_data, src_data);
   else
      src_data->output_frames = 0;
   AUDIO_OUTPUT_BOUND_CHECK(src_data->output_frames,
         audio_driver_output_bound(src_data->ratio, in_now));
#ifdef HAVE_PYROWAVE
   if (audio_driver_pyrowave_output
         && (in_off > 0xffffffffU || in_now > 0xffffffffU || src_data->output_frames > 0xffffffffU
            || !record_pyrowave_audio_clock_produced(audio_driver_pyrowave_output,
               (uint32_t)in_off, (uint32_t)in_now, (uint32_t)src_data->output_frames)))
   {
      record_pyrowave_audio_clock_fail(audio_driver_pyrowave_output);
      return 0;
   }
#endif
   return src_data->output_frames;
}

/* What follows the produce on @frames of @out_f, every stage carrying
 * its state from one run to the next: the mixer's voices, the clamp,
 * the resume ramp and the pause mute. */
static void audio_driver_flush_finish(audio_driver_state_t *audio_st,
      float *out_f, size_t frames, bool sanitized, uint32_t aflags)
{
#ifdef HAVE_AUDIOMIXER
   if (aflags & AUDIO_FLAG_MIXER_ACTIVE)
   {
      bool override                       = true;
      float mixer_gain                    = 0.0f;
      bool audio_driver_mixer_mute_enable = audio_st->mixer_mute_enable;

      if (!audio_driver_mixer_mute_enable)
      {
         if (audio_st->mixer_volume_gain == 1.0f)
            override                      = false;
         mixer_gain                       = audio_st->mixer_volume_gain;
      }
      /* Fold any s16 voices (played while the int16 path was active, now
       * on the float path) onto the float buffer before the float mix, so
       * the clamp inside audio_mixer_mix covers them.  output_samples_int16
       * is unused until the float->s16 driver conversion further on. */
      if (audio_mixer_has_s16_voices())
         audio_mixer_mix_s16_into_float(
               out_f,
               audio_st->output_samples_int16,
               (unsigned)frames,
               GAIN_TO_Q16(mixer_gain), override);
      audio_mixer_mix(out_f, frames, mixer_gain, override);
   }
#endif

   /* Clamp float samples to [-1.0, 1.0] before writing to the
    * audio driver.  Three sources can produce out-of-range values:
    *
    *   1. Volume gain above 0 dB (up to +12 dB â‰ˆ 3.98Ã— multiplier).
    *   2. Sinc resampler overshoot on transients â€” Gibbs phenomenon
    *      causes up to ~28% overshoot on step edges even at unity gain.
    *   3. Mixer voice summation adding on top of core audio.
    *
    * Without clamping, float-output drivers (WASAPI, PulseAudio,
    * PipeWire, CoreAudio, JACK) pass these values straight to the
    * hardware.  The s16 path (convert_float_to_s16) saturates, but
    * the float path had no protection.
    *
    * When the audio mixer is active, audio_mixer_mix() unconditionally
    * clamps the entire buffer (core audio + voices) as its final step,
    * so an additional pass here would be redundant.  We rely on this
    * because audio_mixer_mix() is called on the same buffer immediately
    * above, with no intervening modifications.
    *
    * Likewise, when the active driver consumes int16 (the path below
    * via convert_float_to_s16), saturation is performed by the
    * conversion itself: the scalar fallback clamps to the s16 range,
    * and every SIMD variant (SSE2 _mm_packs_epi32, NEON vqmovn_s32,
    * AltiVec vec_packs, PSP/Allegrex vi2s.q) uses a saturating narrow.
    * Skipping the float-clamp pass on the s16 path produces a
    * bit-identical result with one fewer touch of the buffer. */
   if (!sanitized &&
         (aflags & AUDIO_FLAG_USE_FLOAT)
#ifdef HAVE_AUDIOMIXER
      && !(aflags & AUDIO_FLAG_MIXER_ACTIVE)
#endif
      )
   {
      size_t skip = MIN(frames, audio_st->pause_mute_frames);
      if (skip < frames)
         audio_driver_copy_clamp(out_f + skip * 2, out_f + skip * 2,
               (unsigned)(frames - skip) * 2);
   }

   /* Resume ramp, and remember where the waveform got to: both belong on
    * the last buffer before the device. See audio_driver_pause_fade(). */
   audio_driver_pause_track(audio_st, (void*)out_f, frames, true);
}

/* @frames taken by the device, for the sink estimate */
static INLINE void audio_driver_flush_offered(audio_driver_state_t *audio_st,
      size_t frames, ssize_t w, size_t fb)
{
   audio_st->sink_offered_raw += (uint64_t)frames;
   if (!audio_st->pipe_threaded)
      audio_st->sink_offered  += (double)frames * audio_st->src_ratio_orig / audio_st->src_ratio_curr;
   if (w > 0)
      audio_st->sink_accepted += (uint64_t)w / fb;
#ifdef HAVE_PYROWAVE
   audio_driver_pyrowave_written(audio_st, w, fb);
#endif
}

#if defined(HAVE_AUDIOMIXER) && defined(AUDIO_MIX_HAVE_AVX2_TARGET)
static size_t (*audio_driver_gain_kernel)(int16_t *, const int16_t *,
      const int16_t *, size_t, int32_t);
#endif

/* The s16 path's master gain, a deterministic Q16 multiply: round half
 * away from zero on the shift, saturate (see audio_driver_flush()). @src
 * may be @dst. */
static void audio_driver_gain_s16(int16_t *dst, const int16_t *src,
      unsigned total, float gain)
{
   int32_t  gain_q16 = (int32_t)(gain * 65536.0f + 0.5f);
   unsigned k = 0;
   /* The game contributes silence. Mixer voices are added afterwards. */
   if (!gain_q16)
   {
      memset(dst, 0, (size_t)total * sizeof(*dst));
      return;
   }
#if defined(HAVE_AUDIOMIXER) && defined(AUDIO_MIX_HAVE_AVX2_TARGET)
   if (total >= 16 && audio_driver_gain_kernel)
      k = (unsigned)audio_driver_gain_kernel(dst, NULL, src, total, gain_q16);
#endif
   for (; k < total; k++)
   {
      int64_t p = (int64_t)src[k] * gain_q16;
      int64_t v = (p >= 0)
            ?  ((  p + 0x8000) >> 16)
            : -(((-p + 0x8000) >> 16));
      if      (v >  32767) v =  32767;
      else if (v < -32768) v = -32768;
      dst[k] = (int16_t)v;
   }
}

/* A fold handed over unmade (fold_src): made into @data, which is its
 * destination, for a reader that needs the int16 frames themselves. */
static void audio_driver_fold_make(audio_driver_state_t *audio_st,
      const void *data, size_t frames)
{
   if (audio_st->fold_src && data == audio_st->fold_dst)
   {
      audio_downmix_s16((int16_t*)audio_st->fold_dst, audio_st->fold_src,
            frames, audio_st->fold_layout, audio_st->fold_channels);
      audio_st->fold_src = NULL;
   }
}

static INLINE void audio_gather_fronts_s16(int16_t *fronts,
      const int16_t *data, unsigned channels, size_t frames);

/* Gather into the first writable stage, preserving the stereo path's
 * separate rounding of game and synth gain before summation. */
static INLINE void audio_driver_front_float(float *dst,
      const struct audio_front_view *view, size_t frames, float gain,
      const float *synth)
{
   const float *src = (const float*)view->src;
   size_t f = 0;
   if (!synth && gain == 1.0f)
   {
      audio_gather_pair_f32(dst, src, view->stride, frames);
      return;
   }
#ifdef __SSE2__
   if (audio_upmix_simd_enabled)
   {
      const __m128 scale = _mm_set1_ps(gain);
      for (; f + 1 < frames; f += 2, src += 2 * view->stride)
      {
         __m128 pair = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)src);
         pair = _mm_loadh_pi(pair, (const __m64*)(src + view->stride));
         pair = _mm_mul_ps(pair, scale);
         if (synth)
            pair = _mm_add_ps(pair, _mm_mul_ps(_mm_loadu_ps(synth + 2 * f), scale));
         _mm_storeu_ps(dst + 2 * f, pair);
      }
   }
#endif
   for (; f < frames; f++, src += view->stride)
   {
      float left  = src[0] * gain;
      float right = src[1] * gain;
      if (synth)
      {
         left  += synth[2 * f] * gain;
         right += synth[2 * f + 1] * gain;
      }
      dst[2 * f]     = left;
      dst[2 * f + 1] = right;
   }
}

/* Return writable storage only for fronts owned by this flush. */
static INLINE int16_t *audio_driver_front_make(audio_driver_state_t *st,
      const void *data, size_t frames, const struct audio_front_view *view)
{
   if (view && data == view->dst)
   {
      audio_gather_fronts_s16((int16_t*)view->dst, (const int16_t*)view->src,
            view->stride, frames);
      return (int16_t*)view->dst;
   }
   audio_driver_fold_make(st, data, frames);
   return data == st->sample_accum ? st->sample_accum : NULL;
}

/* The int16 batch @data to float in input_data: where it is a fold not
 * yet made, folded and converted in one pass. */
static void audio_driver_flush_to_float(audio_driver_state_t *audio_st,
      const int16_t *data, size_t samples, float gain,
      const struct audio_front_view *view)
{
   if (view && data == view->dst)
      audio_gather_pcm_gain_f32(audio_st->input_data, (const int16_t*)view->src, view->stride,
            1, samples >> 1, gain);
   else if (audio_st->fold_src && (const void*)data == audio_st->fold_dst)
   {
      audio_downmix_s16_to_float(audio_st->input_data, audio_st->fold_src,
            samples >> 1, audio_st->fold_layout, audio_st->fold_channels,
            gain);
      audio_st->fold_src = NULL;
   }
   else
      convert_s16_to_float(audio_st->input_data, data, samples, gain);
}

/* Keep the unclipped input for DSP or resampling. Small batches
 * cost less in the inline loop than in the unrolled AVX2 kernel. */
static INLINE void audio_driver_scale_input(float *dst, const float *src,
      size_t samples, float gain)
{
   size_t i;
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
   if (audio_driver_gather_avx2 && samples >= 64)
   {
      audio_driver_scale_input_avx2(dst, src, samples, gain);
      return;
   }
#endif
   for (i = 0; i < samples; i++)
      dst[i] = src[i] * gain;
}

/* Only a complete commit can release this storage without retaining a tail. */
static void *audio_driver_lend_stereo_block(audio_driver_state_t *audio_st,
      const audio_driver_t *audio, size_t bytes)
{
   void *region = NULL;
   size_t got;
   if (!bytes || !audio->lend_complete || !audio->write_begin || !audio->write_end
         || audio_st->out_channels != 2 || audio_st->virtualize
#ifdef HAVE_PYROWAVE
         || (audio_driver_pyrowave_output && !audio_driver_pyrowave_lend)
#endif
      )
      return NULL;
   got = audio->write_begin(audio_st->context_audio_data, bytes, &region);
   if (region && got < bytes)
   {
      audio->write_end(audio_st->context_audio_data, 0);
      return NULL;
   }
   return region;
}

static void audio_driver_flush_view(audio_driver_state_t *audio_st,
      float slowmotion_ratio,
      const void *data, size_t samples, bool is_float,
      bool is_slowmotion, bool is_fastforward, const struct audio_front_view *view)
{
   struct resampler_data src_data;
   const int16_t *s16_in          = NULL;
   unsigned input_stride            = 2;
   void    *lend                  = NULL;
   /* a stereo int16 device the lend missed: narrowed into its spans */
   bool     narrow_late           = false;
   float output_gain              = 1.0f;
   bool bypass;
   int snap                       = retro_atomic_load_acquire_int(
         &audio_st->runloop_snapshot);
   int aflags                     = AUDIO_FLAGS_GET(audio_st);
   bool ff_speedup                = (snap & AUDIO_SNAP_FF_SPEEDUP) != 0;
   const audio_driver_t *audio    = audio_st->current_audio;
   float audio_volume_gain        =
         (audio_st->mute_enable || aflags & AUDIO_FLAG_MUTED)
               ? 0.0f
               : audio_st->volume_gain;
#ifdef HAVE_DSP_FILTER
   retro_dsp_filter_t *dsp        = (retro_dsp_filter_t*)
         AUDIO_DRIVER_PTR_GET(&audio_st->dsp);
#endif

   /* Record the core's delivered sample format for the statistics overlay. */
   audio_st->stat_core_is_float = is_float;
   /* For the mixer's format, read off the flush's thread. */
   if (retro_atomic_load_relaxed_int(&audio_st->core_float_seen) != is_float)
      retro_atomic_store_release_int(&audio_st->core_float_seen, is_float);

   if (audio_st->resume_topup_pending)
      audio_driver_resume_topup(audio_st, samples / 2);

   /* Fast path: if driver handles resampling and no DSP/mixer is active,
    * bypass software resampling entirely. An active in-process MIDI synth
    * also disables the fast path, since its PCM is mixed into the float
    * buffer below (which the fast path would skip).
    * The fast path feeds int16 directly to audio->write_raw, so it is
    * only available when the core delivered int16; float-native cores
    * fall through to the float resampler path below (which is exactly
    * where the redundant int16<->float round-trip is avoided). */
   if (audio->write_raw
#if defined(HAVE_RECORD_MEDIACODEC) || defined(HAVE_PYROWAVE) || defined(RECORD_AUDIO_TAP_TEST)
         && !AUDIO_DRIVER_PTR_GET(&audio_st->record_tap)
#endif
         && !audio_st->resampler_hq
         && !is_float
         /* The resume ramp and the pause mute are applied on the last
          * buffer before the device, which this path never sees; take
          * the normal path until they are spent. */
         && !audio_st->fade_in_frames
         && !audio_st->pause_mute_frames
         /* The raw path hands the driver stereo int16 as it is: no
          * upmix, no headphone render. Only when the output is plain
          * stereo. */
         && audio_st->out_channels <= 2
         && !audio_st->virtualize
         && !midi_driver_synth_active()
#ifdef HAVE_DSP_FILTER
         && !dsp
#endif
#ifdef HAVE_AUDIOMIXER
         && !retro_atomic_load_acquire_int(&audio_st->mixer_streams_playing)
#endif
      )
   {
      size_t frames                  = (unsigned)(samples >> 1);
      double rate_adjust             = 1.0;
      unsigned input_rate            = (unsigned)audio_st->input;

      /* Rate control for A/V sync. The DRC compute is gated on a
       * sample-count threshold so multi-batch cores don't fire it on
       * every batch_cb; intermediate calls reuse the cached factor.
       * Single-batch cores cross the threshold on the first call so
       * behaviour is unchanged for them. */
      if (aflags & AUDIO_FLAG_CONTROL)
      {
         audio_st->samples_since_drc += samples;
         if (     audio_st->drc_pending
               || audio_st->samples_since_drc >= audio_st->drc_threshold_int16s)
         {
            rate_adjust           = audio_driver_compute_rate_adjust(audio_st, samples);
            audio_st->drc_pending = false;
         }
         else
            rate_adjust = audio_st->cached_rate_adjust;
      }

      if (is_slowmotion)
         rate_adjust                *= slowmotion_ratio;

      /* Nothing at the output rate passes through here to keep as history,
       * so the pause tail has nothing true to continue from. Forget what
       * the normal path last recorded rather than let a later pause repeat
       * audio from long ago. */
      audio_st->last_out[0]      = 0.0f;
      audio_st->last_out[1]      = 0.0f;
      audio_st->pause_hist_pos   = 0;
      audio_st->pause_hist_fill  = 0;

      /* Driver-side SRC needs the same speed multiplier as software SRC.
       * In the threaded path this reads the producer's cadence estimate. */
      if (!is_fastforward && !audio_st->pipe_threaded)
         audio_driver_flush_ff_release(audio_st);
      if (is_fastforward && ff_speedup)
         rate_adjust *= audio_driver_ff_mult(audio_st, frames);

      /* Note: mute/volume is not applied here.  Per the write_raw
       * contract in audio_driver.h the driver MUST apply the passed
       * gain (0.0 when muted) to its output - a driver that drops it
       * silently disables the volume and mute settings. */
      audio_st->stat_frontend_is_float = false;
      audio_driver_front_make(audio_st, data, frames, view);
      {
         ssize_t  w    = audio->write_raw(audio_st->context_audio_data,
               (const int16_t*)data, frames, input_rate, rate_adjust, audio_volume_gain);
         /* The sink estimate, which this path was not feeding at all:
          * offered went uncounted and sink_update() was never called,
          * so on any driver taking the fast path the estimator sat
          * inert - no Sink row, no measurement, and no sign that it was
          * doing nothing.
          *
          * The driver does the resampling here, so what it will hand
          * the device is the frames given scaled by the rate ratio and
          * by rate control's adjustment. sink_offered wants that with
          * the adjustment divided out, as the other write sites do, so
          * the bias measures the clocks and not rate control's own
          * corrections. write_raw returns accepted input frames; scale
          * those to output frames as well before comparing the counters.
          *
          * The bias reaches the driver only through the rate_adjust
          * above, which compute_rate_adjust() multiplies it into - so
          * with rate control off it is measured and shown but not
          * applied, exactly as it is for a blocking writer. */
         unsigned out_rate = audio_st->out_rate;
         if (out_rate && input_rate)
         {
            double nominal = (double)frames * (double)out_rate
                  / (double)input_rate;
            uint64_t offered = (uint64_t)(nominal * rate_adjust);
            audio_st->sink_offered_raw += offered;
            if (!audio_st->pipe_threaded)
               audio_st->sink_offered  += nominal;
            if (w > 0)
               /* Reuse the full-write count, including identical rounding. */
               audio_st->sink_accepted += (size_t)w == frames ? offered
                  : (uint64_t)((double)w * (double)out_rate
                        / (double)input_rate * rate_adjust);
         }
      }
      audio_driver_sink_refused(audio_st);
      if (!audio_st->pipe_threaded)
         audio_driver_sink_poll(audio_st);
      return;
   }

   /* Deterministic integer (s16) path.
    *
    * When enabled by the 'Resample to Fixed Integer' hint, the core delivered
    * int16, and the selected resampler has an int16 variant (sinc, nearest,
    * or CC), resample s16 -> s16 directly.  Volume is applied in fixed point
    * (Q16), so non-unity gain no
    * longer forces the float path; an int16-capable DSP chain runs in the
    * integer domain, and the audio mixer is summed in float on top of the
    * resampled game audio in both output branches below.  Fast-forward
    * "speedup" pitch tracking is applied to the integer ratio too, so it no
    * longer forces the float path.  An in-process MIDI synth (whose PCM is
    * float) no longer forces it either: its samples are converted to s16 and
    * summed into the game audio before the integer DSP/resample, exactly where
    * the float path sums them.  This removes the s16<->float round-trip on the
    * game signal and is bit-identical across platforms for that signal
    * (reproducible output for validation and regression comparison).  Any
    * condition failing falls through to the float path below.
    *
    * This buys determinism, not speed, and on hosts with a vector FPU it
    * costs speed.  The float sinc driver is SIMD (SSE/NEON/AltiVec) while
    * the int16 one is scalar, so on desktop x86 this path measures roughly
    * twice the cost of the float path for the same output - about 30 us
    * against 15 us for a 512-frame batch at 32 kHz -> 48 kHz.  It wins where
    * there is no usable FPU, or with a cheap kernel: the nearest driver
    * measures ~2.0 us here against ~3.5 us on the float path.  Pick it for
    * reproducibility (netplay, rewind, regression comparison) or for
    * soft-float targets, not as a general optimisation. */
   {
      static int audio_i16_path_logged = -1;
      bool use_i16 = audio_driver_mixer_use_s16(is_float);

      if (audio_i16_path_logged != (int)use_i16)
      {
         const char *rs_ident =
               (audio_st->resampler && audio_st->resampler->short_ident)
                     ? audio_st->resampler->short_ident : "null";
         RARCH_LOG("[Audio] Resampler \"%s\" path: \"%s\".\n",
               rs_ident,
               use_i16 ? "integer s16 (no float round-trip)" : "float");
         audio_i16_path_logged = (int)use_i16;
      }

      if (use_i16)
      {
         struct resampler_data_int16 s16;
         int16_t *out_s16       = audio_st->output_samples_int16;
         const int16_t *rs_in   = (const int16_t*)data;
         /* The first writable stage consumes the borrowed bypass input.
          * Resampled PCM is already in the destination. */
         const int16_t *borrowed = NULL;
         unsigned rs_frames   = (unsigned)(samples >> 1);
         double   i16_ratio;
         unsigned out_frames;
         void *output;
         /* A silent synth can leave the fronts in the original wide
          * buffer until the output stage consumes them. */
         bool synth_rendered = midi_driver_synth_active()
               && audio_st->synth_buf && audio_st->input_data_int16
               && midi_driver_render_audio(audio_st->synth_buf,
                     rs_frames, (unsigned)audio_st->input);
         /* The gathered fronts and sample accumulator are discarded after
          * this flush. Synth and DSP can modify either in place. */
         const struct audio_front_view *deferred = synth_rendered
#ifdef HAVE_DSP_FILTER
               || dsp
#endif
               ? NULL : view;
         int16_t *work = deferred ? NULL :
               audio_driver_front_make(audio_st, data, rs_frames, view);
         audio_st->stat_frontend_is_float = false;

         /* Sum at input rate before DSP/resampling. Master gain is
          * applied to the combined signal at output. */
         if (synth_rendered)
         {
            if (!work)
               work = audio_st->input_data_int16;
            convert_float_to_s16_add_from(work, rs_in, audio_st->synth_buf, samples);
            rs_in = work;
         }

#ifdef HAVE_DSP_FILTER
         /* Run an int16-capable DSP chain in place on the writable view,
          * then resample its output.  When a synth was summed above the
          * view already holds game+synth. */
         if (dsp && audio_st->input_data_int16)
         {
            struct retro_dsp_data_int16 dsp_data;
            if (!work)
            {
               memcpy(audio_st->input_data_int16, data,
                     samples * sizeof(int16_t));
               work = audio_st->input_data_int16;
            }
            dsp_data.input        = work;
            dsp_data.input_frames = rs_frames;
            dsp_data.output       = NULL;
            dsp_data.output_frames = 0;
            retro_dsp_filter_process_int16(dsp, &dsp_data);
            rs_in     = dsp_data.output;
            rs_frames = dsp_data.output_frames;
         }
#endif

         /* Rate control - identical to the float resampler path below. */
         if (aflags & AUDIO_FLAG_CONTROL)
         {
            audio_st->samples_since_drc += samples;
            if (     audio_st->drc_pending
                  || audio_st->samples_since_drc >= audio_st->drc_threshold_int16s)
            {
               audio_st->src_ratio_curr = audio_st->src_ratio_orig *
                     audio_driver_compute_rate_adjust(audio_st, samples);
               audio_st->drc_pending    = false;
            }
         }
         /* Without rate control nothing else sets the ratio: the
          * sink bias is applied here, on the thread that resamples. */
         if (!(aflags & AUDIO_FLAG_CONTROL))
            audio_st->src_ratio_curr = audio_st->src_ratio_orig
                  * audio_driver_sink_bias(audio_st);
         if (!is_fastforward && !audio_st->pipe_threaded)
            audio_driver_flush_ff_release(audio_st);
         i16_ratio = audio_driver_effective_ratio(audio_st, is_slowmotion,
               slowmotion_ratio,
               (is_fastforward && ff_speedup)
                  ? audio_driver_ff_mult(audio_st, rs_frames) : 1.0);
         /* Without speedup the device is pinned near full and the
          * write below drops most of the output; resample only what
          * it can accept.  See audio_driver_ff_discard_bound. */
         if (is_fastforward && !ff_speedup)
            rs_frames = (unsigned)audio_driver_ff_discard_bound(
                  audio_st, i16_ratio, rs_frames);

         /* The int16 resampler writes to output_samples_int16 with no
          * capacity argument; bound the ratio to what that buffer holds. */
         i16_ratio         = audio_driver_bound_ratio(i16_ratio, rs_frames,
               audio_st->output_samples_int16_length
                     / (2 * sizeof(int16_t)));

         /* Unity passthrough, as on the float path below: a ratio
          * pinned at exactly 1.0 makes the convolution an identity. */
         if (     (   !(aflags & AUDIO_FLAG_CONTROL)
                   || audio_st->rate_control_delta == 0.0f)
               && i16_ratio == 1.0
               && !audio_st->resampler_hq)
         {
            audio_st->resampler_bypassed = true;
            if (     audio_volume_gain == 1.0f
                  && audio_driver_accepts_identity_pcm(audio_st, aflags)
#ifdef HAVE_AUDIOMIXER
                  && !(aflags & AUDIO_FLAG_MIXER_ACTIVE)
#endif
                  && !audio_st->fade_in_frames
                  && !audio_st->pause_mute_frames)
            {
               audio_driver_extra_resample(audio_st, i16_ratio, rs_frames,
                     true);
               audio_driver_write_identity_s16(audio_st, audio, rs_in,
                     rs_frames, deferred);
               return;
            }
            borrowed = rs_in;
            if (!(aflags & AUDIO_FLAG_USE_FLOAT))
            {
               size_t bytes = (size_t)rs_frames * 2 * sizeof(int16_t);
               lend = audio_driver_lend_stereo_block(audio_st, audio, bytes);
               if (lend)
                  out_s16 = (int16_t*)lend;
            }
            out_frames = rs_frames;
         }
         else
         {
            if (audio_st->resampler_bypassed)
            {
               /* Stale history after a bypass, on both backends: the
                * path can flip while bypassed. */
               audio_st->resampler_bypassed = false;
               if (audio_st->resampler_int16_reset
                     && audio_st->resampler_data_int16)
                  audio_st->resampler_int16_reset(
                        audio_st->resampler_data_int16);
               if (audio_st->resampler && audio_st->resampler->reset
                     && audio_st->resampler_data)
                  audio_st->resampler->reset(audio_st->resampler_data);
            }
            if (rs_frames && !(aflags & AUDIO_FLAG_USE_FLOAT))
            {
               lend = audio_driver_lend_stereo_block(audio_st, audio,
                     audio_driver_output_bound(i16_ratio, rs_frames) * 2 * sizeof(int16_t));
               if (lend)
                  out_s16 = (int16_t*)lend;
            }
            if (deferred)
               audio_driver_front_make(audio_st, data, rs_frames, deferred);
            s16.data_in       = rs_in;
            s16.data_out      = out_s16;
            s16.input_frames  = rs_frames;
            s16.output_frames = 0;
            s16.ratio         = i16_ratio;
            audio_st->resampler_int16_process(audio_st->resampler_data_int16, &s16);
            out_frames = (unsigned)s16.output_frames;
         }
         audio_driver_extra_resample(audio_st, i16_ratio, rs_frames,
               audio_st->resampler_bypassed);

         if (aflags & AUDIO_FLAG_USE_FLOAT)
         {
            float *out_f;
            lend = audio_driver_lend_stereo_block(audio_st, audio,
                  (size_t)out_frames * 2 * sizeof(float));
            out_f = lend ? (float*)lend : audio_st->output_samples_buf;
            if (borrowed && deferred)
               audio_driver_widen_output(audio_st, out_f, (const int16_t*)deferred->src,
                     deferred->stride, out_frames * 2, audio_volume_gain, aflags);
            else
               audio_driver_widen_output(audio_st, out_f, borrowed ? borrowed : out_s16,
                     2, out_frames * 2, audio_volume_gain, aflags);
            borrowed = NULL;
#ifdef HAVE_AUDIOMIXER
            /* Sum the mixer voices in float on top of the (already
             * volume-scaled) game audio, mirroring the float path: game gets
             * the master gain above, voices get mixer_gain here, and
             * audio_mixer_mix() clamps the summed buffer as its final step. */
            if (aflags & AUDIO_FLAG_MIXER_ACTIVE)
            {
               bool override                       = true;
               float mixer_gain                    = 0.0f;
               bool audio_driver_mixer_mute_enable = audio_st->mixer_mute_enable;

               if (!audio_driver_mixer_mute_enable)
               {
                  if (audio_st->mixer_volume_gain == 1.0f)
                     override                      = false;
                  mixer_gain                       = audio_st->mixer_volume_gain;
               }
               /* s16 voices (the common case on this int16 path): fold onto
                * the float game buffer first so audio_mixer_mix's final clamp
                * covers them.  output_samples_int16 is free here -- the game
                * s16 was already converted to float above. */
               if (audio_mixer_has_s16_voices())
                  audio_mixer_mix_s16_into_float(
                        out_f,
                        audio_st->output_samples_int16, out_frames,
                        GAIN_TO_Q16(mixer_gain), override);
               audio_mixer_mix(out_f,
                     out_frames, mixer_gain, override);
            }
#endif
            output = out_f;
         }
         else
         {
            /* s16-output driver: apply volume as a deterministic Q16 gain
             * (round half away from zero on the shift, saturate).
             *
             * The +0x8000 bias before the shift makes this round to
             * nearest rather than toward zero.  Truncating here costs
             * ~6 dB of quantisation noise (the error is uniform over
             * two LSBs instead of one) and opens a deadband of
             * 2*(65536/gain_q16)-1 input codes around silence, which
             * swallows low-level detail at heavy attenuation.
             *
             * Mirroring the bias across the sign keeps the quantiser
             * odd-symmetric, so it stays DC-free on symmetric signals
             * and remains bit-exact reproducible - the s16 path's
             * determinism guarantee for netplay/rewind is unaffected,
             * this is integer arithmetic either way.
             *
             * No overflow risk: the largest |p| is 32768 * gain_q16,
             * and gain_q16 tops out at 260904 (+12 dB), so |p| stays
             * under 2^33. */
            if (audio_volume_gain != 1.0f || (borrowed && deferred))
            {
               const int16_t *src = borrowed ? borrowed : out_s16;
               unsigned skip = audio_st->pause_mute_frames;
#ifdef HAVE_AUDIOMIXER
               if (aflags & AUDIO_FLAG_MIXER_ACTIVE)
                  skip = 0;
#endif
               /* Gather directly into the final PCM span. Gain and voices
                * can work in place, and zero gain never reads the input. */
               if (borrowed && deferred && skip < out_frames)
               {
                  if (audio_volume_gain != 0.0f)
                     audio_gather_fronts_s16(out_s16 + skip * 2,
                           (const int16_t*)deferred->src + (size_t)skip * deferred->stride,
                           deferred->stride, out_frames - skip);
                  src = out_s16;
               }
               /* Pause tracking overwrites this prefix before use. */
               if (skip < out_frames && audio_volume_gain != 1.0f)
                  audio_driver_gain_s16(out_s16 + skip * 2, src + skip * 2,
                        (out_frames - skip) * 2, audio_volume_gain);
               borrowed = NULL;
            }
#ifdef HAVE_AUDIOMIXER
            /* Sum the mixer voices onto the int16 game audio, in the integer
             * domain.  Voices played on the s16 path (the common case here,
             * since the game itself is on the int16 path) are summed
             * directly via audio_mixer_mix_s16 with saturating add -- no float
             * scratch, no round-trip.  Any voice that happens to be float (a
             * voice that outlived a pipeline-format change) is folded via
             * audio_mixer_mix into output_samples_buf and quantised on top,
             * matching convert_float_to_s16's rounding. */
            if (aflags & AUDIO_FLAG_MIXER_ACTIVE)
            {
               bool     override                   = true;
               float    mixer_gain                 = 0.0f;
               bool audio_driver_mixer_mute_enable  = audio_st->mixer_mute_enable;
               int16_t *ob                         = out_s16;

               if (!audio_driver_mixer_mute_enable)
               {
                  if (audio_st->mixer_volume_gain == 1.0f)
                     override                      = false;
                  mixer_gain                       = audio_st->mixer_volume_gain;
               }

               if (borrowed)
               {
                  audio_mixer_mix_s16_over(ob, borrowed, out_frames,
                        GAIN_TO_Q16(mixer_gain), override);
                  borrowed = NULL;
               }
               else
                  audio_mixer_mix_s16(ob, out_frames,
                        GAIN_TO_Q16(mixer_gain), override);
               if (audio_mixer_has_float_voices())
                  audio_mixer_fold_float_voices_into_s16(ob,
                        audio_st->output_samples_buf, out_frames,
                        mixer_gain, override);
            }
#endif
            output = out_s16;
         }
         {
            bool dev_float = (aflags & AUDIO_FLAG_USE_FLOAT) != 0;
            size_t fb = audio_driver_dev_frame_bytes(audio_st);
            ssize_t w;
            audio_driver_pause_track_from(audio_st, borrowed ? (const void*)borrowed : output,
                  output, out_frames, dev_float);
            AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_WROTE);
            if (lend)
               w = audio->write_end(audio_st->context_audio_data, (size_t)out_frames * fb);
            else
            {
               w = audio_driver_write_frames(audio_st, audio, output, out_frames, dev_float, true);
               audio_driver_retain_output(audio_st, output, out_frames, w);
            }
            audio_st->sink_offered_raw += out_frames;
            if (!audio_st->pipe_threaded)
               audio_st->sink_offered += (double)out_frames * audio_st->src_ratio_orig / audio_st->src_ratio_curr;
            if (w > 0)
               audio_st->sink_accepted += (uint64_t)w / fb;
         }
         audio_driver_sink_refused(audio_st);
         if (!audio_st->pipe_threaded)
            audio_driver_sink_poll(audio_st);
         return;
      }
   }

   src_data.data_out                 = NULL;
   src_data.output_frames            = 0;
   /* We'll assign a proper output to the resampler later in this function */

   /* Reached only when neither integer path above returned: the core is
    * float-native, or an int16 core fell through (s16 path disabled, or a
    * float-only DSP/condition forced conversion). Either way the pipeline
    * runs in float from here. */
   audio_st->stat_frontend_is_float = true;

   /* Bring the core's audio into the float input buffer the resampler/DSP
    * operate on. For a float-native core this is just a gain-scaled copy
    * (or a plain copy at unity gain) - no int16<->float conversion - which
    * is the whole point of float audio negotiation. */
   /* Decide whether anything downstream actually needs to write to the
    * pre-resample buffer. Contiguous stereo may need input_data for
    * the s16 -> float conversion, a non-unity gain scale, the in-process
    * synth sum, and the DSP chain (which processes in place because the
    * core's buffer is const).  When none of them applies - a float-native
    * core at unity gain with no synth sounding and no DSP filter loaded -
    * the copy produces a byte-for-byte duplicate that the resampler only
    * ever reads, since struct resampler_data::data_in is const.  Point the
    * resampler at the core's buffer instead and skip a full pass over the
    * batch.  The resampler sees identical bytes either way, so output is
    * bit-exact.
    *
    * Nothing downstream requires the pointer to be aligned: every
    * resampler reads data_in scalar-wise or with unaligned loads, and so
    * does the bypass clamp. */
   {
      /* Rendered first, so a synth that has nothing this batch costs
       * the game audio no copy. */
      bool synth_on   = midi_driver_synth_active() && audio_st->synth_buf
            && midi_driver_render_audio(audio_st->synth_buf, samples >> 1,
                  (unsigned)audio_st->input);
      /* Gather wide fronts into writable input even at unity so the
       * staged output can clamp or mix them in place. */
      bool copy_input = view || !is_float
            || (audio_volume_gain != 1.0f)
            || synth_on
#ifdef HAVE_DSP_FILTER
            || (dsp != NULL)
#endif
            ;

      /* An int16 batch that nothing above touches: hold the s16 -> float
       * conversion until the ratio is known, so the unity passthrough can
       * take the s16 as it is; the resampler branch converts late. */
      if (     !is_float
            && (audio_volume_gain == 1.0f
               || ((aflags & AUDIO_FLAG_USE_FLOAT) && !audio_st->fold_src))
            && !synth_on
#ifdef HAVE_DSP_FILTER
            && !dsp
#endif
         )
      {
         output_gain                 = audio_volume_gain;
         s16_in                      = (const int16_t*)data;
         src_data.data_in            = NULL;
      }
      /* Delay gathering until the ratio is known. Only bypass output
       * can combine the gather, gain and final clip in one pass. */
      else if (is_float && !synth_on && (aflags & AUDIO_FLAG_USE_FLOAT)
#ifdef HAVE_DSP_FILTER
            && !dsp
#endif
#ifdef HAVE_AUDIOMIXER
            && !(aflags & AUDIO_FLAG_MIXER_ACTIVE)
#endif
            && ((view && view->stride > 2
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
               /* At 64 frames and above the contiguous wide clamp
                * amortizes the separate front gather. */
               && (!audio_driver_wide_clamp || samples < 2 * 64)
#endif
               )
#ifdef AUDIO_DRIVER_HAVE_SCALE_CLAMP
               || (!view && audio_volume_gain != 1.0f && audio_driver_scale_clamp)
#endif
               ))
      {
         src_data.data_in = view ? (const float*)view->src : (const float*)data;
         input_stride = view ? view->stride : 2;
         output_gain = audio_volume_gain;
      }
      else if (!copy_input)
         src_data.data_in            = (const float*)data;
      else
      {
         /* Mix in-process MIDI synth output (e.g. fmsynth) into the float
          * input before resampling, so it shares the core's resampler, gain
          * and output path; audio_st->synth_buf is allocated to the same
          * size as input_data. A float core's sum is written in the same
          * pass that brings its audio in: each sample as the copy, then
          * the add, left it. */
         if (is_float && view)
            audio_driver_front_float(audio_st->input_data, view, samples >> 1,
                  audio_volume_gain, synth_on ? audio_st->synth_buf : NULL);
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
         else if (synth_on && audio_driver_gather_avx2 && samples >= 8
               && !view && (is_float || !audio_st->fold_src))
         {
            if (is_float)
               audio_mix_float_synth_avx2(audio_st->input_data,
                     (const float*)data, audio_st->synth_buf, samples, audio_volume_gain);
            else
               audio_mix_pcm_synth_avx2(audio_st->input_data,
                     (const int16_t*)data, audio_st->synth_buf, samples, audio_volume_gain);
         }
#endif
         else if (is_float)
         {
            const float *fin = (const float*)data;
            size_t s;
            if (synth_on)
               for (s = 0; s < samples; s++)
                  audio_st->input_data[s] = (float)(fin[s] * audio_volume_gain)
                        + audio_st->synth_buf[s] * audio_volume_gain;
            else if (audio_volume_gain == 1.0f)
               memcpy(audio_st->input_data, fin, samples * sizeof(float));
            else
               audio_driver_scale_input(audio_st->input_data, fin, samples,
                     audio_volume_gain);
         }
         else if (synth_on && view && data == view->dst)
            audio_gather_pcm_pair_f32(audio_st->input_data,
                  (const int16_t*)view->src, view->stride, samples >> 1,
                  audio_volume_gain, audio_st->synth_buf, true);
         else
         {
            audio_driver_flush_to_float(audio_st, (const int16_t*)data,
                  samples, audio_volume_gain, view);
            if (synth_on)
            {
               size_t s;
               for (s = 0; s < samples; s++)
                  audio_st->input_data[s] +=
                        audio_st->synth_buf[s] * audio_volume_gain;
            }
         }

         src_data.data_in            = audio_st->input_data;
      }
   }

   src_data.input_frames             = samples >> 1;

   /* Remember, we allocated buffers that are twice as big as needed.
    * (see audio_driver_init) */

#ifdef HAVE_DSP_FILTER
   /* If we want to process our audio for reasons besides resampling... */
   if (dsp)
   {
      struct retro_dsp_data dsp_data;

      dsp_data.input                 = audio_st->input_data;
      dsp_data.input_frames          = (unsigned)(samples >> 1);
      dsp_data.output                = NULL;
      dsp_data.output_frames         = 0;

      /* Initialize the DSP input/output.
       * Our DSP implementations generally operate directly on the
       * input buffer, so the output/output_frames attributes here are zero;
       * the DSP filter will set them to useful values, most likely to be
       * the same as the inputs. */

      retro_dsp_filter_process(dsp, &dsp_data);

      /* If the DSP filter succeeded... */
      if (dsp_data.output)
      {
         /* Then let's pass the DSP's output to the resampler's input */
         src_data.data_in            = dsp_data.output;
         src_data.input_frames       = dsp_data.output_frames;
      }
   }
#endif

   /* data_out is assigned below, once the destination is settled: the
    * driver state's scratch, or a span the driver lent. */

   /* Readjust the audio input rate. Recomputed on the first flush after
    * audio_driver_frame_end() armed drc_pending, so the measurement lands
    * at the same point of every frame; the sample-count gate covers
    * producers that never mark a frame end (menu audio) and frames that
    * deliver more than one threshold's worth. Otherwise src_ratio_curr
    * retains its previous value and the resampler runs with it. */
   if (aflags & AUDIO_FLAG_CONTROL)
   {
      audio_st->samples_since_drc += samples;
      if (     audio_st->drc_pending
            || audio_st->samples_since_drc >= audio_st->drc_threshold_int16s)
      {
         double adjust            = audio_driver_compute_rate_adjust(audio_st, samples);
         audio_st->src_ratio_curr = audio_st->src_ratio_orig * adjust;
         audio_st->drc_pending    = false;
      }
   }

   if (!(aflags & AUDIO_FLAG_CONTROL))
      audio_st->src_ratio_curr = audio_st->src_ratio_orig
            * audio_driver_sink_bias(audio_st);
   if (!is_fastforward && !audio_st->pipe_threaded)
      audio_driver_flush_ff_release(audio_st);
   src_data.ratio           = audio_driver_effective_ratio(audio_st,
         is_slowmotion, slowmotion_ratio,
         (is_fastforward && ff_speedup)
            ? audio_driver_ff_mult(audio_st, src_data.input_frames) : 1.0);

   if (is_fastforward)
   {
      /* Without speedup the device is pinned near full and the write
       * below drops most of the output; resample only what it can
       * accept.  See audio_driver_ff_discard_bound. */
      if (!ff_speedup)
         src_data.input_frames = audio_driver_ff_discard_bound(
               audio_st, src_data.ratio, src_data.input_frames);
   }

   /* Bound the ratio to what the output scratch holds.  The float result is
    * later narrowed into output_samples_int16 for s16 drivers, so take the
    * smaller of the two capacities rather than assuming they match. */
   {
      size_t cap_f = audio_st->output_samples_buf_length
            / (2 * sizeof(float));
      size_t cap_i = audio_st->output_samples_int16_length
            / (2 * sizeof(int16_t));

      src_data.ratio = audio_driver_bound_ratio(src_data.ratio,
            src_data.input_frames, (cap_f < cap_i) ? cap_f : cap_i);
   }

   /* Unity passthrough: with dynamic rate control disabled the resampler
    * ratio is static, and when it is exactly 1.0 (input rate == output
    * rate, no slow-motion / fast-forward pitch change) the resampler would
    * only apply its non-identity unity-ratio response for no benefit.
    * Copy the already gain/synth/DSP-processed input straight to the output
    * buffer instead, skipping the convolution (and, for int16 drivers, the
    * s16<->float round-trip performed in the write stage below).
    *
    * process() is skipped while passing through, so the resampler ring goes
    * stale; on the transition back to real resampling (slow-motion or fast-
    * forward engaged) re-initialise it first so it resumes from a clean
    * state rather than convolving new input against stale samples.  The
    * transition is rare and already an audio-discontinuity moment, so the
    * one-off realloc there is not on the steady-state hot path.
    *
    * Gated on DRC not actually adjusting: with rate control active and a
    * non-zero delta, src_ratio_curr is dithered every batch to track A/V
    * sync and is essentially never a stable 1.0, which would otherwise
    * toggle the bypass and thrash the resampler state.
    *
    * A zero delta is the exception, and it is a setting the user can reach:
    * the 'Dynamic Audio Rate Control' menu item is audio_rate_control_delta,
    * a float whose range starts at 0.000, and moving it to zero does not
    * clear AUDIO_FLAG_CONTROL - that flag comes from the separate
    * audio_rate_control bool.  At delta zero
    * audio_driver_compute_rate_adjust() returns 1.0 + 0 * direction, i.e.
    * exactly 1.0, so src_ratio_curr is pinned to src_ratio_orig and there is
    * nothing to dither.  Testing the flag alone therefore sent every
    * rate-matched user who had turned the slider down to zero through a full
    * sinc convolution for an identity resample: measured at 10.7 us per
    * 512-frame batch against 1.6 us for the bypass, on every flush.
    *
    * If the slider is moved back off zero the ratio starts moving, the
    * bypass stops being taken, and the existing resampler_bypassed
    * transition re-initialises the ring - the same path already used when
    * slow-motion or fast-forward engages. */
   bypass = (   !(aflags & AUDIO_FLAG_CONTROL)
             || audio_st->rate_control_delta == 0.0f)
         && src_data.ratio == 1.0
         && !audio_st->resampler_hq;
   if (bypass)
   {
      if (     s16_in && output_gain == 1.0f
            && audio_driver_accepts_identity_pcm(audio_st, aflags)
#ifdef HAVE_AUDIOMIXER
            && !(aflags & AUDIO_FLAG_MIXER_ACTIVE)
#endif
            && !audio_st->fade_in_frames
            && !audio_st->pause_mute_frames)
      {
         audio_st->stat_frontend_is_float = (aflags & AUDIO_FLAG_USE_FLOAT) != 0;
         audio_st->resampler_bypassed     = true;
         audio_driver_extra_resample(audio_st, src_data.ratio,
               src_data.input_frames, true);
         audio_driver_write_identity_s16(audio_st, audio, s16_in,
               src_data.input_frames, view);
         return;
      }
      /* The output stage converts the int16 straight into its buffer */
      if (s16_in && view && (aflags & AUDIO_FLAG_USE_FLOAT))
      {
         s16_in = (const int16_t*)view->src;
         input_stride = view->stride;
      }
      else
         audio_driver_front_make(audio_st, s16_in, src_data.input_frames, view);
      audio_st->resampler_bypassed = true;
   }
   else
   {
      if (audio_st->resampler_bypassed)
      {
         /* The history is stale after a bypass; forgotten in place
          * where the backend can, on this thread with no allocator,
          * or the state re-created where it cannot.  Both backends:
          * the path can flip while bypassed. */
         audio_st->resampler_bypassed = false;
         if (audio_st->resampler && audio_st->resampler->reset
               && audio_st->resampler_data)
            audio_st->resampler->reset(audio_st->resampler_data);
         else
            audio_driver_resampler_realloc(audio_st, audio_st->resampler_hq);
         if (audio_st->resampler_int16_reset
               && audio_st->resampler_data_int16)
            audio_st->resampler_int16_reset(audio_st->resampler_data_int16);
      }
      if (input_stride > 2)
      {
         audio_driver_front_float(audio_st->input_data, view, src_data.input_frames,
               output_gain, NULL);
         src_data.data_in = audio_st->input_data;
         input_stride = 2;
         output_gain = 1.0f;
      }
      else if (s16_in)
      {
         /* The conversion the deferral held back. */
         audio_driver_flush_to_float(audio_st, s16_in,
               src_data.input_frames * 2, audio_volume_gain, view);
         src_data.data_in = audio_st->input_data;
      }
#ifdef AUDIO_DRIVER_HAVE_SCALE_CLAMP
      else if (output_gain != 1.0f)
      {
         audio_driver_scale_input(audio_st->input_data, src_data.data_in,
               samples, output_gain);
         src_data.data_in = audio_st->input_data;
      }
#endif
   }
   audio_driver_extra_resample(audio_st, src_data.ratio, src_data.input_frames,
         audio_st->resampler_bypassed);

   /* For complete float lends, the output stage - the resampler or the bypass's
    * copy, the mixer, the clamp, the ramp - produces its frames in the
    * driver's own buffer, so what write() would copy into it is made
    * there. Where commits can be short, the frontend keeps the finished
    * mix in its output buffer until it knows how many bytes were taken.
    *
    * Where its ring wraps inside the flush the span is short. A float
    * device then takes the flush in parts: the resampler is given as
    * much input as is sure to fit the span, carrying its state, and the
    * span is published; the few frames the bound kept back leave a
    * sliver before the wrap, which is filled from the frontend's buffer
    * - the one small copy left, the frames past it carried to the head
    * of the next span - and the rest is produced in that span, past the
    * wrap. An int16 device's spans are filled on the way out instead,
    * the mix narrowed into them (audio_driver_write_frames()).
    *
    * Inline, a blocking device is waited on first for the whole chunk,
    * as write() would have waited for it piece by piece. No room after
    * a bounded wait, or a device with nothing to lend, leaves the rest
    * to the frontend's buffer and the staged write, which blocks as it
    * always has. The threaded consumer took the pipe's room wait for
    * this same bound. */
   {
      const size_t fb        = audio_driver_dev_frame_bytes(audio_st);
      const bool   dev_float = (aflags & AUDIO_FLAG_USE_FLOAT) != 0;
      const bool   lendable  = audio->write_begin && audio->write_end
#ifdef HAVE_PYROWAVE
            && (!audio_driver_pyrowave_output || audio_driver_pyrowave_lend)
#endif
            && audio_st->out_channels <= 2
            && !audio_st->virtualize;
      const void  *in_all    = src_data.data_in;
      const bool direct_float = dev_float && lendable && audio->lend_complete;
      const bool retry_float = dev_float && lendable && !audio->lend_complete
            && audio->lend_tail_readable;
      const bool staged_float = !direct_float
#ifdef HAVE_PYROWAVE
            && !audio_driver_pyrowave_output
#endif
            ;
      const size_t in_total  = src_data.input_frames;
      size_t       in_done   = 0;
      /* frames finished in output_samples_buf, waiting for a span */
      size_t       carry     = 0;
      size_t       carry_at  = 0;
      unsigned     parts     = 0;
      float       *own       = audio_st->output_samples_buf;

      /* Gain, synthesis or conversion may already have produced writable
       * unity-rate input. The consumer retries a staged float write before
       * rendering more input; an s16 write retains separately narrowed output.
       * With deferred float gain the same storage is free for the finished
       * samples, so a retry never has to read the borrowed input again. */
      if (bypass && !s16_in && in_total <= samples / 2
            && (!dev_float || staged_float)
            && data != audio_st->input_data
            && (in_all == audio_st->input_data || output_gain != 1.0f || input_stride > 2))
         own = audio_st->input_data;

      AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_WROTE);
      if (direct_float && !audio_st->pipe_threaded
            && !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK)
            && audio->wait_writable)
         audio->wait_writable(audio_st->context_audio_data,
               (bypass ? in_total : audio_driver_output_bound(src_data.ratio, in_total)) * fb);

      while (in_done < in_total || carry)
      {
         size_t rest = in_total - in_done;
         size_t needed = (bypass || !rest) ? rest : audio_driver_output_bound(src_data.ratio, rest);
         size_t span = 0, filled = 0, cap, fits, out;
         bool   sanitized;

         lend = NULL;
         /* For s16, produce the float mix once and let the narrowing
          * stage commit each lend. It can rebuild a rejected suffix
          * from the mix after the driver releases the span. */
         if ((direct_float && parts < 8) || retry_float)
         {
            size_t got = audio->write_begin(audio_st->context_audio_data,
                  (carry + needed) * fb,
                  &lend);
            span = lend ? got / fb : 0;
            /* A short commit may need persistent storage for its tail.
             * Only render directly if this lend covers the entire block. */
            if (lend && (!span || (retry_float && span < needed)))
            {
               audio->write_end(audio_st->context_audio_data, 0);
               lend = NULL;
            }
         }
         parts++;

         if (!lend)
         {
            /* Nothing lent: what is carried, and the rest produced in
             * the frontend's buffer behind it, through the staged write.
             * An int16 device narrows into its spans on the way. */
            ssize_t w;
            /* What is written: the frontend's buffer, or - an int16
             * device's bypass with nothing to change the input - the
             * input itself, narrowed where it lies */
            const float *mix;
            size_t muted = audio_st->pause_mute_frames;
            size_t fade_end = 0;
            if (carry && carry_at)
            {
               size_t capacity = audio_st->output_samples_buf_length
                     / (2 * sizeof(float));
               size_t used = carry_at + carry;
               if (!rest || (used <= capacity &&
                     needed <= capacity - used))
                  own += carry_at * 2;
               else
                  memmove(own, own + carry_at * 2, carry * 2 * sizeof(float));
            }
            mix = own;
            out = carry;
            if (rest)
            {
               const float *made = own + carry * 2;
               out += audio_driver_flush_produce(audio_st, &src_data, in_all,
                     s16_in, input_stride, output_gain, in_done, rest, own + carry * 2,
                     bypass, aflags, &sanitized,
                     (!dev_float && !carry) ? &made : NULL);
               if (made != own + carry * 2 &&
                     (audio_st->fade_in_frames || audio_st->pause_mute_frames))
               {
                  /* A tap needs the whole block together. Otherwise only
                   * the audible fade needs scratch. Keep offsets relative
                   * to the original input for short-commit replay. */
                  size_t changed = MAX(muted, audio_st->fade_in_frames);
                  if ((muted || changed < out)
#if defined(HAVE_RECORD_MEDIACODEC) || defined(HAVE_PYROWAVE) || defined(RECORD_AUDIO_TAP_TEST)
                        && !AUDIO_DRIVER_PTR_GET(&audio_st->record_tap)
#endif
                     )
                  {
                     size_t silent = MIN(muted, out);
                     fade_end = MIN(changed, out);
                     if (silent)
                     {
                        audio_driver_pause_history(audio_st, NULL, silent, true, 2);
                        audio_st->pause_mute_frames -= (unsigned)silent;
                        audio_st->fade_in_frames -= (unsigned)MIN(silent,
                              audio_st->fade_in_frames);
                     }
                     if (fade_end > silent)
                        audio_driver_pause_track_from(audio_st, made + silent * 2,
                              own + silent * 2, fade_end - silent, true);
                     if (out > fade_end)
                        audio_driver_pause_history(audio_st, made + fade_end * 2,
                              out - fade_end, true, 2);
                     mix = made;
                  }
                  else
                     audio_driver_pause_track_from(audio_st, made, own, out, true);
               }
               else
               {
                  audio_driver_flush_finish(audio_st, (float*)made,
                        out - carry, sanitized, aflags);
                  if (made != own + carry * 2)
                     mix = made;
               }
               in_done = in_total;
            }
            carry = 0;
            narrow_late = !dev_float && lendable;
            if (!dev_float && (muted || fade_end))
            {
               /* Only direct float lends can leave a carry. The mute
                * starts at frame zero for either PCM destination. */
               audio_resume_mix_t block;
               int16_t *pcm = audio_st->output_samples_int16;
               block.mix      = mix;
               block.muted    = muted;
               block.fade     = own;
               block.fade_end = fade_end;
               if (narrow_late)
                  w = audio_driver_stage_write(audio_st, audio,
                        audio_stage_narrow_resume, &block, out, fb, (uint8_t*)pcm, true);
               else
               {
                  audio_stage_narrow_resume(audio_st, pcm, 0, out, &block);
                  w = audio_driver_write_frames(audio_st, audio, pcm, out, false, true);
               }
            }
            else if (!dev_float && !narrow_late)
            {
               convert_float_to_s16(audio_st->output_samples_int16, mix, out * 2);
               w = audio_driver_write_frames(audio_st, audio,
                     audio_st->output_samples_int16, out, false, true);
            }
            else if (dev_float && lendable && !audio->lend_complete)
               /* A short commit releases the entire lend. The finished
                * float mix in own supplies both the spans and any retry. */
               w = audio_driver_stage_write(audio_st, audio, NULL, NULL,
                     out, fb, (uint8_t*)own, true);
            else
               w = audio_driver_write_frames(audio_st, audio, mix, out,
                     true, true);
            /* a tail narrowed late is in output_samples_int16, where the
             * whole would have been */
            audio_driver_retain_output(audio_st, dev_float ? (const void*)mix
                  : (const void*)audio_st->output_samples_int16, out, w);
            audio_driver_flush_offered(audio_st, out, w, fb);
            break;
         }

         /* The carry first: finished frames into the span's head */
         if (carry)
         {
            filled = carry < span ? carry : span;
            memcpy(lend, own + carry_at * 2, filled * fb);
            carry -= filled;
            carry_at += filled;
         }
         cap  = span - filled;
         /* The input that fills the span: exactly, where the resampler
          * can say what its clock makes of each frame, so the span is
          * filled to within one frame's output; the bound otherwise */
         fits = 0;
         if (retry_float)
            fits = rest;
         else if (bypass)
            fits = cap < rest ? cap : rest;
         else if (rest)
         {
            if (audio_st->resampler && audio_st->resampler->fit
                  && audio_st->resampler_data)
               fits = audio_st->resampler->fit(audio_st->resampler_data,
                     src_data.ratio, cap, rest);
            if (!fits)
               fits = audio_driver_input_bound(src_data.ratio, cap);
            if (fits > rest)
               fits = rest;
         }

         if (fits)
         {
            /* Straight into the span, as much input as is sure to fit */
            out = audio_driver_flush_produce(audio_st, &src_data, in_all,
                  s16_in, input_stride, output_gain, in_done, fits, (float*)lend + filled * 2,
                  bypass, aflags, &sanitized, NULL);
            audio_driver_flush_finish(audio_st, (float*)lend + filled * 2,
                  out, sanitized, aflags);
            in_done += fits;
            filled  += out;
         }
         else if (rest && cap && !carry)
         {
            /* A sliver before the wrap, too small for the bound: enough
             * input to fill it, produced in the frontend's buffer, the
             * sliver copied from there and what is over carried to the
             * next span */
            size_t in_now = (size_t)((double)(cap + 1) / src_data.ratio) + 1;
            size_t take;
            if (in_now > rest)
               in_now = rest;
            out = audio_driver_flush_produce(audio_st, &src_data, in_all,
                  s16_in, input_stride, output_gain, in_done, in_now, own,
                  bypass, aflags, &sanitized, NULL);
            audio_driver_flush_finish(audio_st, own, out, sanitized, aflags);
            in_done += in_now;
            take = out < cap ? out : cap;
            memcpy((uint8_t*)lend + filled * fb, own, take * fb);
            carry = out - take;
            carry_at = take;
            filled += take;
         }
         {
            ssize_t w = audio->write_end(audio_st->context_audio_data,
                  filled * fb);
            if (retry_float && w < (ssize_t)(filled * fb))
            {
               size_t accepted = w > 0 ? (size_t)w : 0;
               size_t remaining = filled * fb - accepted;
               uint8_t *tail = (uint8_t*)own + accepted;
               memcpy(tail, (const uint8_t*)lend + accepted, remaining);
               w = audio_driver_dev_write(audio_st, audio, tail, remaining, true);
               if (w >= 0)
                  w += (ssize_t)accepted;
               else if (accepted)
                  w = (ssize_t)accepted;
               audio_driver_retain_output(audio_st, own, filled, w);
            }
            if (filled)
               audio_driver_flush_offered(audio_st, filled, w, fb);
         }
      }
      lend = NULL;
      audio_driver_sink_refused(audio_st);
      if (!audio_st->pipe_threaded)
         audio_driver_sink_poll(audio_st);
   }
}

static INLINE const struct audio_front_view *audio_driver_render_fronts(
      struct audio_front_view *view, void *dst, const void *src,
      unsigned channels)
{
   view->src = src;
   view->dst = dst;
   view->stride = channels;
   return view;
}

static INLINE void audio_driver_flush(audio_driver_state_t *audio_st,
      float slowmotion_ratio, const void *data, size_t samples, bool is_float,
      bool is_slowmotion, bool is_fastforward)
{
   struct audio_front_view view;
   const struct audio_front_view *fronts = NULL;
   if (data == audio_st->multi_fold && audio_st->record_source &&
         audio_st->record_source->borrow_fronts)
      fronts = audio_driver_render_fronts(&view, audio_st->multi_fold,
            audio_st->record_source->data, audio_st->record_source->channels);
   audio_driver_flush_view(audio_st, slowmotion_ratio, data, samples, is_float,
         is_slowmotion, is_fastforward, fronts);
}

#ifdef HAVE_AUDIOMIXER
audio_mixer_stream_t *audio_driver_mixer_get_stream(unsigned i)
{
   if (i > (AUDIO_MIXER_MAX_SYSTEM_STREAMS-1))
      return NULL;
   return &audio_driver_st.mixer_streams[i];
}

const char *audio_driver_mixer_get_stream_name(unsigned i)
{
   if (i > (AUDIO_MIXER_MAX_SYSTEM_STREAMS-1))
      return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE);
   if (audio_driver_st.mixer_streams[i].name && *audio_driver_st.mixer_streams[i].name)
      return audio_driver_st.mixer_streams[i].name;
   return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE);
}

#endif

static bool audio_driver_multi_discrete(audio_driver_state_t *audio_st, unsigned layout);
static INLINE bool audio_driver_pipe_widen_prefix(void *output, const void *input,
      size_t frames, unsigned channels, unsigned layout, bool floating);

static void audio_driver_inline_pack(struct audio_inline_transport *t,
      const void *data, size_t frames, unsigned channels, unsigned layout)
{
   unsigned bit, count = 0, c, slots[AUDIO_PIPE_CANON_CHANNELS];
   size_t f, sample = t->floating ? sizeof(float) : sizeof(int16_t);
   if (t->channels == AUDIO_PIPE_CANON_CHANNELS &&
         audio_driver_pipe_widen_prefix(t->source, data, frames, channels, layout, t->floating))
      return;
   for (bit = 0; bit < t->channels; bit++)
      if (layout & (1u << bit)) slots[count++] = bit;
   memset(t->source, 0, frames * t->channels * sample);
   if (t->floating)
   {
      float *dst = (float*)t->source;
      const float *src = (const float*)data;
      for (f = 0; f < frames; f++)
         for (c = 0; c < count; c++)
            dst[f*t->channels+slots[c]] = src[f*channels+c];
   }
   else
   {
      int16_t *dst = (int16_t*)t->source;
      const int16_t *src = (const int16_t*)data;
      for (f = 0; f < frames; f++)
         for (c = 0; c < count; c++)
            dst[f*t->channels+slots[c]] = src[f*channels+c];
   }
}

/* The caller owns the source until the flush returns. Packed input
 * follows speaker order, while canonical input has a slot per bit. */
static bool audio_driver_render_extras(audio_driver_state_t *st,
      struct audio_record_source *span, const void *source, size_t frames,
      size_t capacity, unsigned channels, uint32_t layout, bool floating,
      bool packed)
{
   unsigned ex;
   unsigned limit = packed ? AUDIO_PIPE_CANON_CHANNELS : channels;
   uint32_t positions;
   bool integer = audio_driver_mixer_use_s16(floating);
   if (frames > capacity || limit > AUDIO_PIPE_CANON_CHANNELS)
      return false;
   positions = layout & ((1u << limit) - 1) & ~AUDIO_LAYOUT_STEREO;
   if (!positions)
      return false;

   /* Packed frames and standard canonical layouts use fixed offsets.
    * Only sparse canonical frames need an explicit slot table. */
   span->slots[0] = 0;
   if (layout == AUDIO_LAYOUT_5POINT1 && limit >= 6)
      ex = 4;
   else if (limit == AUDIO_PIPE_CANON_CHANNELS && layout == AUDIO_LAYOUT_QUAD)
      ex = 2;
   else if (limit == AUDIO_PIPE_CANON_CHANNELS && layout == AUDIO_LAYOUT_5POINT1_SURROUND)
      ex = 4;
   else if (limit == AUDIO_PIPE_CANON_CHANNELS && layout == AUDIO_LAYOUT_7POINT1)
      ex = 6;
   else if (packed)
      ex = audio_layout_channels(positions);
   else
   {
      unsigned bit;
      ex = 0;
      for (bit = 2; bit < limit; bit++)
         if (positions & (1u << bit))
            span->slots[ex++] = (uint8_t)bit;
   }
   if (packed && ex + 2 != channels)
      return false;
   if (!audio_driver_extra_prepare_input(st, ex, positions, capacity,
            floating, integer, true))
      return false;
   span->data = source;
   span->frames = frames;
   span->channels = channels;
   span->layout = layout;
   span->floating = floating;
   span->borrow_extras = false;
   st->extra.render_source = span;
   st->extra.in_frames = frames;
   st->extra.pending = true;
   return true;
}

static INLINE void audio_driver_render_extras_done(audio_driver_state_t *st)
{
   if (st->extra.render_source)
   {
      if (st->extra.render_source->borrow_extras)
         st->extra.out_frames = 0;
      st->extra.render_source = NULL;
   }
   st->extra.pending = false;
}

static void audio_driver_inline_render(audio_driver_state_t *audio_st,
      const void *data, size_t frames, unsigned layout, unsigned input_channels,
      float slowmotion_ratio,
      bool slowmotion, bool fastforward)
{
   struct audio_inline_transport *t = audio_st->inline_transport;
   struct audio_record_source span;
   struct audio_front_view view;
   const struct audio_front_view *borrowed = NULL;
   const void *front = data;
   if (input_channels > 2)
   {
      bool canonical = input_channels == AUDIO_PIPE_CANON_CHANNELS;
      unsigned input_layout = canonical ? (1u << AUDIO_PIPE_CANON_CHANNELS) - 1 : layout;
      bool discrete = audio_driver_multi_discrete(audio_st, layout) &&
            audio_driver_render_extras(audio_st, &span, data, frames,
                  AUDIO_CHUNK_SIZE_NONBLOCKING >> 1, input_channels, layout,
                  t->floating, !canonical);
      if (discrete || layout == AUDIO_LAYOUT_STEREO)
         borrowed = audio_driver_render_fronts(&view, t->front, data,
               input_channels);
      else if (t->floating)
         audio_downmix_f32((float*)t->front, (const float*)data, frames,
               input_layout, input_channels);
      else
      {
         /* folded by the flush, where it converts to float */
         audio_st->fold_src      = (const int16_t*)data;
         audio_st->fold_dst      = t->front;
         audio_st->fold_channels = input_channels;
         audio_st->fold_layout   = input_layout;
      }
      front = t->front;
   }
   audio_driver_flush_view(audio_st, slowmotion_ratio, front, frames * 2,
         t->floating, slowmotion, fastforward, borrowed);
   audio_st->fold_src = NULL;
   audio_driver_render_extras_done(audio_st);
}

/* Called with the audio state lock, before SRC and device output. */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static bool audio_driver_inline_process(audio_driver_state_t *audio_st,
      float slowmotion_ratio, const void *data, size_t frames, bool floating,
      bool slowmotion, bool fastforward, unsigned layout, unsigned input_channels)
{
   struct audio_inline_transport *t = audio_st->inline_transport;
   int snap = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
   size_t left = frames;
   size_t frame;
   const uint8_t *source = (const uint8_t*)data;
   retro_time_t old_time, source_time;
   double old_delta, old_expected;
   double duration = slowmotion ? slowmotion_ratio : 1.0;
   uint64_t bits;
   uint32_t tempo, cutoff;
   bool supported, follow;
   if (!t) return false;
   /* An asked reset first, so a restore below cannot bring back what it
    * cleared. */
   audio_driver_ff_mult_sync(audio_st);
   old_time     = audio_st->last_flush_time;
   old_delta    = audio_st->avg_flush_delta;
   old_expected = audio_st->avg_expected_delta;
   follow = audio_driver_ff_follows(audio_st, (snap & AUDIO_SNAP_FF_SPEEDUP) != 0);
   frame = t->channels * (floating ? sizeof(float) : sizeof(int16_t));
   supported = floating == t->floating && !audio_st->extra.pending
      && audio_st->core_layout == layout
      && (layout & AUDIO_LAYOUT_STEREO) == AUDIO_LAYOUT_STEREO;
#ifdef HAVE_REWIND
   supported = supported && !state_manager_frame_is_reversed();
#endif
   if (supported && fastforward && follow)
      duration *= audio_driver_inline_ff_mult(audio_st, left);
   memcpy(&bits, &duration, sizeof(bits));
   supported = supported && bits < UINT64_C(0x7ff0000000000000)
      && duration >= 1.0 / 32.0 && duration <= 4.0;
   if (!supported)
   {
      /* Restored only for a Speedup fallback, which may measure this
       * interval again; otherwise every later flush would measure from
       * the old stamp. */
      if (snap & AUDIO_SNAP_FF_SPEEDUP)
      {
         audio_st->last_flush_time = old_time;
         audio_st->avg_flush_delta = old_delta;
         audio_st->avg_expected_delta = old_expected;
      }
      if (!t->bypassed)
      {
         bool pending = audio_st->extra.pending;
         audio_driver_inline_reset(audio_st);
         audio_driver_reset_resamplers(audio_st);
         audio_st->extra.pending = pending;
         t->bypassed = true;
      }
      return false;
   }
   if (t->bypassed || t->layout != layout)
   {
      audio_driver_inline_reset(audio_st);
      audio_driver_reset_resamplers(audio_st);
   }
   t->layout = layout;
   source_time = fastforward ? audio_st->last_flush_time : 0;
   tempo = (uint32_t)(65536.0 / duration + 0.5);
   cutoff = (snap & AUDIO_SNAP_STRETCH_LPF)
      ? audio_speed_lpf_cutoff(t->lpf.rate, tempo) : 0;
   if (cutoff != t->cutoff)
   {
      audio_speed_lpf_set(&t->lpf, cutoff != 0,
            cutoff ? cutoff : (t->cutoff ? t->cutoff : 20));
      t->cutoff = cutoff;
   }
   if (input_channels != t->channels)
   {
      /* A packed batch needs no canonical speaker slots until a
       * stretch or filter actually consumes the wide frames. */
      if ((tempo == 65536 || audio_st->transport_lpf_only)
            && audio_stretch_stream_quiescent(t->stream)
            && audio_speed_lpf_quiescent(&t->lpf))
      {
         if (frames)
         {
            t->source_progress = true;
            audio_driver_inline_render(audio_st, data, frames, layout, input_channels,
                  audio_st->transport_lpf_only ? (float)duration : 1.0f,
                  audio_st->transport_lpf_only, fastforward && !follow);
         }
         audio_st->last_flush_time = source_time;
         return true;
      }
      audio_driver_inline_pack(t, data, frames, input_channels, layout);
      source = (const uint8_t*)t->source;
   }
   do
   {
      size_t used, frames;
      const void *output;
      /* Once active, the engine stays active at unity rather than
       * exiting to raw: the exit would drain the lookahead its search
       * kept as one burst onto a device the hold left full, and the
       * next engage would pause output to fill it again. The cost is
       * that lookahead as holdback after the first speed change. */
      if (!audio_stretch_stream_push_view_limit(t->stream, source, left,
               &used, tempo / 65536.0,
               !audio_st->transport_lpf_only && (tempo != 65536
                  || !audio_stretch_stream_quiescent(t->stream)),
               AUDIO_CHUNK_SIZE_NONBLOCKING >> 1))
         break;
      if (used) t->source_progress = true;
      source += used * frame; left -= used;
      output = audio_stretch_stream_peek(t->stream, &frames);
      if (frames)
      {
         if (!audio_speed_lpf_quiescent(&t->lpf))
         {
            /* The raw stream may return the packed transport buffer
             * as a view. Its unfiltered tail is already in place. */
            void *dst = input_channels != t->channels && output == t->source
                  ? t->source : t->output;
            audio_speed_lpf_process_into(&t->lpf, output, dst, frames);
            output = dst;
         }
         /* Filter-only retains ordinary pitch-changing SRC. The achieved
          * fast-forward duration was already measured above, once per input. */
         audio_driver_inline_render(audio_st, output, frames, layout, t->channels,
               audio_st->transport_lpf_only ? (float)duration : 1.0f,
               audio_st->transport_lpf_only, fastforward && !follow);
         audio_stretch_stream_consume(t->stream, frames);
      }
      if (!used && !frames) break;
   } while (left || !audio_stretch_stream_needs_input(t->stream));
   /* Flush cadence must not replace the core's source cadence. */
   audio_st->last_flush_time = source_time;
   return true;
}

static bool audio_driver_inline_flush(audio_driver_state_t *audio_st,
      float slowmotion_ratio, const void *data, size_t samples, bool floating,
      bool slowmotion, bool fastforward)
{
   struct audio_inline_transport *t = audio_st->inline_transport;
   if (!t) return false;
   audio_driver_fold_make(audio_st, data, samples >> 1);
   if (t->channels > 2 && floating == t->floating
         && samples > AUDIO_CHUNK_SIZE_NONBLOCKING)
      return false;
   return audio_driver_inline_process(audio_st, slowmotion_ratio, data,
         samples >> 1, floating, slowmotion, fastforward, AUDIO_LAYOUT_STEREO, 2);
}

static bool audio_driver_inline_prepare(audio_driver_state_t *audio_st,
      bool floating, unsigned channels)
{
   struct audio_inline_transport *t;
   size_t bytes, capacity = AUDIO_CHUNK_SIZE_NONBLOCKING >> 1;
   /* The output follows the state in its block, on a cache line. */
   size_t head = (sizeof(*t) + 63) & ~(size_t)63;
   if (audio_st->inline_transport) return true;
   bytes = capacity * channels * (floating ? sizeof(float) : sizeof(int16_t));
   t = (struct audio_inline_transport*)memalign_alloc(64,
         head + (channels > 2 ? bytes * 2 + bytes * 2 / channels : bytes));
   if (!t) return false;
   memset(t, 0, sizeof(*t));
   t->floating = floating;
   t->channels = channels;
   t->layout = AUDIO_LAYOUT_STEREO;
   t->output = (uint8_t*)t + head;
   t->stream = audio_stretch_stream_new((unsigned)audio_st->input, t->channels, t->floating, 3);
   if (!t->stream || !audio_stretch_stream_bind(t->stream,
            t->output, AUDIO_CHUNK_SIZE_NONBLOCKING >> 1))
   {
      audio_stretch_stream_free(t->stream);
      memalign_free(t);
      return false;
   }
   if (t->channels > 2)
   {
      t->source = (uint8_t*)t->output + bytes;
      t->front = (uint8_t*)t->source + bytes;
   }
   audio_speed_lpf_init(&t->lpf, (unsigned)audio_st->input, t->channels, t->floating);
   audio_st->inline_transport = t;
   return true;
}

static bool audio_driver_transport_configure(const settings_t *settings);

#ifdef HAVE_THREADS
/* Frames of core audio at @input the threaded pipeline's ring has to
 * hold, and in @pass_frames the consumer's pass: a video frame's worth,
 * capped to a slice. fps comes from the av_info @input was derived
 * from. */
static size_t audio_driver_pipe_ring_frames(double input, bool audio_sync,
      unsigned latency, size_t *pass_frames)
{
   double fps       = video_state_get_ptr()->av_info.timing.fps;
   size_t per_frame = (fps > 0.0) ? (size_t)(input / fps) : 1024;
   size_t frames    = per_frame * AUDIO_PIPE_RING_FRAMES;
   /* With a non-blocking writer the ring holds a buffer's worth on
    * purpose - see audio_driver_pipe_target_frames() - on top of
    * the frames it holds for the pass; the setting says how much
    * that is, before the driver has said what it made of it. */
   if (!audio_sync)
   {
      size_t latency_frames = (size_t)(input * latency / 1000.0);
      if (latency_frames < per_frame)
         latency_frames = per_frame;
      frames       += latency_frames * 2;
      /* and the publishes audio_driver_pipe_late_grow() may add */
      frames       += per_frame * AUDIO_PIPE_LATE_SLACK_MAX;
   }
   if (per_frame > AUDIO_PIPE_SLICE_INT16S / 2)
      per_frame     = AUDIO_PIPE_SLICE_INT16S / 2;
   if (per_frame < 64)
      per_frame     = 64;
   *pass_frames     = per_frame;
   return frames;
}
#endif

/* Float devices retain short writes in the float render buffer itself.
 * Integer devices also need PCM storage while the float source is live. */
static bool audio_driver_alloc_upmix(audio_driver_state_t *st, size_t frames,
      unsigned channels)
{
   bool floating = (AUDIO_FLAGS_GET(st) & AUDIO_FLAG_USE_FLOAT) != 0;
   size_t render_frames = !floating && frames > AUDIO_UPMIX_SCRATCH_FRAMES
         ? AUDIO_UPMIX_SCRATCH_FRAMES : frames;
   size_t render = render_frames * channels * sizeof(float);
   /* The PCM storage follows the float render in its block. */
   st->upmix_buf = (float*)malloc(render
         + (floating ? 0 : frames * channels * sizeof(int16_t)));
   st->upmix_i16 = st->upmix_buf && !floating
         ? (int16_t*)((uint8_t*)st->upmix_buf + render) : NULL;
   return st->upmix_buf != NULL;
}

bool audio_driver_init_internal(void *settings_data, bool audio_cb_inited)
{
   unsigned new_rate              = 0;
   settings_t *settings           = (settings_t*)settings_data;
   bool audio_enable              = settings->bools.audio_enable;
   bool audio_sync                = settings->bools.audio_sync;
   bool audio_rate_control        = settings->bools.audio_rate_control;
   float slowmotion_ratio         = settings->floats.slowmotion_ratio;
   unsigned setting_audio_latency = settings->uints.audio_latency;
   unsigned runloop_audio_latency = runloop_state_get_ptr()->audio_latency;
   unsigned audio_latency         = (runloop_audio_latency > setting_audio_latency)
         ? runloop_audio_latency : setting_audio_latency;
   size_t max_buffer_samples      = AUDIO_CHUNK_SIZE_NONBLOCKING * 2;
   bool latency_floored           = false;
   bool open_wrapper              = audio_cb_inited;
#ifdef HAVE_THREADS
   size_t pipe_ring_frames        = 0;
#endif
   /* Accommodate rewind since at some point we might have two full buffers. */
   size_t outsamples_max          = max_buffer_samples * AUDIO_MAX_RATIO * slowmotion_ratio;
   size_t audio_buf_length        = max_buffer_samples * sizeof(float);
   bool verbosity_enabled         = verbosity_is_enabled();
   /* One block per element type, carved into regions with a 64-byte
    * pad between them (see AUDIO_ARENA_NEXT). Cursors are in elements. */
   size_t i16_out_conv            = 0;
   size_t i16_accum               = AUDIO_ARENA_NEXT(i16_out_conv,
         outsamples_max, AUDIO_ARENA_ALIGN_INT16);
   size_t i16_in_scratch          = AUDIO_ARENA_NEXT(i16_accum,
         AUDIO_SAMPLE_ACCUM_INT16S, AUDIO_ARENA_ALIGN_INT16);
#ifdef HAVE_REWIND
   /* Needs to be able to hold full content of a full max_buffer_samples
    * in addition to its own. */
   size_t i16_rewind              = AUDIO_ARENA_NEXT(i16_in_scratch,
         max_buffer_samples, AUDIO_ARENA_ALIGN_INT16);
   size_t i16_record              = AUDIO_ARENA_NEXT(i16_rewind,
         max_buffer_samples, AUDIO_ARENA_ALIGN_INT16);
#else
   size_t i16_record              = AUDIO_ARENA_NEXT(i16_in_scratch,
         max_buffer_samples, AUDIO_ARENA_ALIGN_INT16);
#endif
   size_t i16_total               = i16_record + AUDIO_RECORD_REMAP_INT16S;
   size_t f32_input               = 0;
   size_t f32_synth               = AUDIO_ARENA_NEXT(f32_input,
         max_buffer_samples, AUDIO_ARENA_ALIGN_FLOAT);
   size_t f32_out                 = AUDIO_ARENA_NEXT(f32_synth,
         max_buffer_samples, AUDIO_ARENA_ALIGN_FLOAT);
#ifdef HAVE_REWIND
   size_t f32_rewind              = AUDIO_ARENA_NEXT(f32_out,
         outsamples_max, AUDIO_ARENA_ALIGN_FLOAT);
   size_t f32_fold                = AUDIO_ARENA_NEXT(f32_rewind,
         max_buffer_samples, AUDIO_ARENA_ALIGN_FLOAT);
#else
   size_t f32_fold                = AUDIO_ARENA_NEXT(f32_out,
         outsamples_max, AUDIO_ARENA_ALIGN_FLOAT);
#endif
   size_t f32_total               = f32_fold + AUDIO_MULTI_FOLD_FRAMES * 2;
   /* The float regions follow the int16 ones in the same block, on a
    * cache line past a pad of one. */
   size_t i16_span                = ((i16_total * sizeof(int16_t) + 63)
         & ~(size_t)63) + 64;
   int16_t *arena_int16           = (int16_t*)memalign_alloc(64,
         i16_span + f32_total * sizeof(float));
   float *arena_float             = arena_int16
         ? (float*)((uint8_t*)arena_int16 + i16_span) : NULL;

   /* An instance already up goes first, as driver_uninit() would take
    * it: one overwritten here is never freed, and on the threaded
    * pipeline its thread goes on consuming the ring beside the new
    * one's. A core that sends SET_SYSTEM_AV_INFO from retro_load_game
    * has audio brought up by that reinit and again by drivers_init(). */
   if (audio_driver_st.context_audio_data)
      audio_driver_deinit_for_reinit();
   /* A device brought up while away is stopped again before the
    * runloop next waits */
   audio_driver_st.away         = false;
   audio_driver_st.away_stopped = false;

#ifdef AUDIO_RESUME_CACHE_COSINE
   audio_driver_init_pause_cosine();
#endif
   convert_s16_to_float_init_simd();
   {
      uint64_t features = cpu_features_get();
#if defined(__SSE2__)
      bool has_avx2 = (features & RETRO_SIMD_AVX2) != 0;
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
      bool has_sse2 = (features & RETRO_SIMD_SSE2) != 0;
#endif
      audio_pause_history_wide = has_avx2;
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
#ifdef HAVE_AUDIOMIXER
      audio_driver_gain_kernel = has_avx2
            ? audio_mix_gain_s16_AVX2 :
            has_sse2 ? audio_mix_gain_s16_SSE2 : NULL;
#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
      if (features & RETRO_SIMD_AVX512)
         audio_driver_gain_kernel = audio_mix_gain_s16_AVX512;
#endif
#endif
      audio_driver_widen_clamp = has_sse2 ? audio_driver_widen_clamp_sse2 : NULL;
      audio_driver_scale_clamp = has_sse2 ? audio_driver_scale_clamp_sse2 : NULL;
      if (features & RETRO_SIMD_AVX)
      {
         /* Console Clang and clang-cl build the history converter's
          * wide tiers only with an AVX2 baseline. */
#if !defined(__clang__) || (!defined(__SCE__) && !defined(_MSC_VER))
         audio_pause_history_wide = true;
#endif
         audio_driver_widen_clamp = audio_driver_widen_clamp_avx;
#ifdef AUDIO_DRIVER_HAVE_AVX_SCALE_CLAMP
         audio_driver_scale_clamp = audio_driver_scale_clamp_avx;
#endif
      }
      if (has_avx2)
      {
         audio_driver_widen_clamp = audio_driver_widen_clamp_avx2;
#ifndef AUDIO_DRIVER_HAVE_AVX_SCALE_CLAMP
         audio_driver_scale_clamp = audio_driver_scale_clamp_avx2;
#endif
      }
      audio_driver_gather_avx2 = has_avx2;
      audio_driver_wide_clamp = has_avx2
            ? audio_driver_clamp_avx2 : NULL;
#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
      if (features & RETRO_SIMD_AVX512)
      {
         audio_driver_scale_clamp = audio_driver_scale_clamp_avx512;
         audio_driver_wide_clamp = audio_driver_clamp_avx512;
         audio_driver_widen_clamp = audio_driver_widen_clamp_avx512f;
      }
#endif
#endif
#endif
#if defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON)
      audio_driver_scale_clamp = (features & RETRO_SIMD_NEON)
            ? audio_driver_scale_clamp_neon : NULL;
#endif
      audio_upmix_init_simd(features);
   }
   convert_float_to_s16_init_simd();
   audio_driver_clamp_init_simd();

   {
      unsigned floor_ms = settings->uints.audio_latency_floor;
      if (floor_ms < AUDIO_LATENCY_MIN_MS)
         floor_ms = AUDIO_LATENCY_MIN_MS;

      if (audio_latency < floor_ms)
      {
         RARCH_WARN("[Audio] Latency setting of %u ms is below the %u ms"
               " floor; using %u ms.\n",
               audio_latency, floor_ms, floor_ms);
         latency_floored = true;
         audio_latency   = floor_ms;
      }
   }

   if (!arena_int16)
      goto error;

   memset(arena_float + f32_input, 0, audio_buf_length);

   audio_driver_st.arena_int16                 = arena_int16;
   audio_driver_st.arena_float                 = arena_float;
   audio_driver_st.input_data                  = arena_float + f32_input;
   audio_driver_st.synth_buf                   = arena_float + f32_synth;
   audio_driver_st.input_data_length           = audio_buf_length;
   /* Pointed at its region further down, once it is known whether an
    * int16 resampler exists; the s16 path that uses it cannot run
    * without one. */
   audio_driver_st.input_data_int16            = NULL;
   audio_driver_st.output_samples_int16        = arena_int16 + i16_out_conv;
   audio_driver_st.output_samples_int16_length = outsamples_max * sizeof(int16_t);
   audio_driver_st.sample_accum                = arena_int16 + i16_accum;
   audio_driver_st.sample_out                  = audio_driver_st.sample_accum;
   audio_driver_st.sample_out_cap              = AUDIO_SAMPLE_ACCUM_INT16S;
   audio_driver_st.sample_lent                 = false;
   audio_driver_st.data_ptr                    = 0;
#ifdef HAVE_REWIND
   audio_driver_st.rewind_buf                  = arena_int16 + i16_rewind;
   audio_driver_st.rewind_size                 = max_buffer_samples;
   audio_driver_st.rewind_ptr                  = max_buffer_samples;
#endif
   /* Set now so a return before the driver starts (audio disabled)
    * leaves the float output region reachable through its pointer. */
   audio_driver_st.output_samples_buf          = arena_float + f32_out;
#ifdef HAVE_REWIND
   audio_driver_st.rewind_buf_f                = arena_float + f32_rewind;
#endif
   audio_driver_st.output_samples_buf_length   = outsamples_max * sizeof(float);
   audio_driver_st.multi_fold                  = arena_float + f32_fold;
   audio_driver_st.multi_fold_frames           = AUDIO_MULTI_FOLD_FRAMES;
   audio_driver_st.record_remap                = arena_int16 + i16_record;
   audio_driver_st.record_remap_frames         = AUDIO_RECORD_REMAP_INT16S;

   if (!audio_enable)
   {
      AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_ACTIVE);
      return false;
   }

   AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_ACTIVE);

   if (!(audio_driver_find_driver(settings->arrays.audio_driver,
         "audio driver", verbosity_enabled)))
   {
      RARCH_ERR("Failed to initialize audio driver.\n");
      return false;
   }

   if (!audio_driver_st.current_audio || !audio_driver_st.current_audio->init)
   {
      /* The null driver has nothing to start. It was asked for - by a
       * test, or a user who wants no sound - so it is no failure, and
       * not worth an error each time the drivers are started again. */
      if (!audio_driver_st.current_audio)
         RARCH_ERR("Failed to initialize audio driver. Will continue without audio.\n");
      AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_ACTIVE);
      return false;
   }

#ifdef HAVE_THREADS
   open_wrapper = audio_cb_inited
      || (     settings->bools.audio_threaded_pipeline
            && audio_driver_st.current_audio->wait_writable);
#endif
   audio_driver_drop_kept_unless(settings, audio_latency, open_wrapper);

#ifdef HAVE_THREADS
   /* A core with its own audio callback already renders on the audio
    * thread and would be a second producer for the ring; it keeps the
    * inline pipeline. So does a driver without wait_writable(): the
    * consumer paces on that, and without it the only pacer would be a
    * blocking write, which pins the device full and adds its whole
    * buffer to the latency. */
   if (     settings->bools.audio_threaded_pipeline
         && !audio_cb_inited
         && !audio_driver_st.current_audio->wait_writable)
      RARCH_WARN("[Audio] Threaded pipeline requested, but driver \"%s\" "
            "has no wait_writable(); using the inline pipeline.\n",
            audio_driver_st.current_audio->ident);

   if (     settings->bools.audio_threaded_pipeline
         && !audio_cb_inited
         && audio_driver_st.current_audio->wait_writable)
   {
      /* audio_driver_st.input is already set by the caller
       * (driver_adjust_system_rates). */
      size_t pass_frames;
      /* The ring itself is allocated once the device is open: its width
       * depends on what the device takes. */
      pipe_ring_frames = audio_driver_pipe_ring_frames(audio_driver_st.input,
            audio_sync, audio_latency, &pass_frames);
      audio_driver_st.pipe_latency     = audio_latency;
      audio_driver_st.pipe_float       = audio_driver_st.core_float;
      audio_driver_st.pipe_layout = AUDIO_LAYOUT_STEREO;
      audio_pipeline_layout_init(&audio_driver_st.pipe_layouts, AUDIO_LAYOUT_STEREO);
      audio_driver_pipe_marks_clear(&audio_driver_st);
      audio_driver_st.pipe_pass_frames    = pass_frames;
      /* One consumer slice for the front split and parked write tail. */
      if (!audio_driver_st.pipe_arena)
         audio_driver_st.pipe_arena = memalign_alloc(64,
               AUDIO_PIPE_SLICE_INT16S * sizeof(float));
      if (!audio_driver_st.pipe_arena)
      {
         RARCH_ERR("[Audio] Cannot allocate the pipeline scratch. Exiting...\n");
         return false;
      }
      audio_driver_st.pipe_scratch = (uint8_t*)audio_driver_st.pipe_arena;
      retro_atomic_store_release_int(&audio_driver_st.pipe_ctrl_avail, -1);
      retro_atomic_store_release_int(&audio_driver_st.pipe_first_publish, 1);
      audio_driver_st.pipe_underruns_seen = 0;
      audio_driver_st.pipe_late_until     = 0;
      audio_driver_st.pipe_dev_pass_bytes = 0;
      audio_driver_st.pipe_dev_pass_asked = false;
      retro_atomic_int_init(&audio_driver_st.pipe_late_slack_passes, 0);
      retro_atomic_int_init(&audio_driver_st.sink_drift_q, 0);
      retro_atomic_int_init(&audio_driver_st.sink_drift_take, 0);
      retro_atomic_int_init(&audio_driver_st.sink_drift_underruns, 0);
      audio_driver_st.pipe_priming        = true;
      audio_driver_st.pipe_menu_active    = false;
      audio_driver_st.pipe_menu_reset     = false;
      audio_driver_st.menu_source_enabled = false;
      retro_atomic_size_init(&audio_driver_st.pipe_menu_to, 0);
      retro_atomic_int_init(&audio_driver_st.pipe_gen, 0);
      retro_atomic_int_init(&audio_driver_st.pipe_stalled, 0);
      retro_atomic_store_release_int(&audio_driver_st.pipe_ff_mult_q16, 65536);
      audio_driver_ff_mult_reset(&audio_driver_st);
      retro_atomic_int_init(&audio_driver_st.ff_reset_req, 0);
      retro_atomic_size_init(&audio_driver_st.pipe_ff_frames, 0);
      audio_driver_st.pipe_ff_held = false;
      retro_atomic_int_init(&audio_driver_st.pipe_data_gen, 0);
      retro_atomic_int_init(&audio_driver_st.pipe_wake, 0);
      if (     !retro_eventcount_init(&audio_driver_st.pipe_space)
            || !retro_eventcount_init(&audio_driver_st.pipe_data))
      {
         /* Both, because || stops at the first failure and the one
          * before it is up. Free is safe on an object init never
          * reached, so this needs no flag to say which got that far,
          * and it makes the block hold whether or not the caller goes
          * on to run the audio teardown that would also free them. */
         retro_eventcount_free(&audio_driver_st.pipe_data);
         retro_eventcount_free(&audio_driver_st.pipe_space);
         RARCH_ERR("[Audio] Cannot create the pipeline throttle. Exiting...\n");
         return false;
      }
      audio_driver_st.pipe_park_ready     = true;
      AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_PIPELINE_THREADED);
      audio_driver_st.pipe_threaded       = true;
   }
   /* The wrapper of a callback core says so too, without the pipeline. */
   retro_atomic_int_init(&audio_driver_st.pipe_consumer_gone, 0);
#endif

   /* Before the driver's init, which is where a driver that reports a
    * device stage sets it. */
   audio_driver_st.device_latency_frames = 0;
   audio_driver_st.device_period_frames  = 0;

   audio_driver_open_latency = audio_latency;
   audio_driver_open_wrapper = audio_cb_inited
      || (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_PIPELINE_THREADED);
   audio_driver_opened.out_rate          = settings->uints.audio_output_sample_rate;
   audio_driver_opened.resampler_quality = settings->uints.audio_resampler_quality;
   audio_driver_opened.hq_oversampling   = settings->bools.audio_resampler_hq_oversampling;
   audio_driver_opened.virtual_surround  = settings->bools.audio_headphone_virtual_surround;
   audio_driver_opened.threaded_pipeline = settings->bools.audio_threaded_pipeline;
   audio_driver_opened.priority          = settings->bools.audio_thread_priority;
   audio_driver_opened.fast_cores        = settings->bools.thread_prefer_fast_cores;
   audio_driver_opened.core_float        = audio_driver_st.core_float;
   audio_driver_opened.core_multi        = audio_driver_st.core_multi;
   audio_driver_opened.callback          = audio_cb_inited;
   strlcpy(audio_driver_opened.ident, settings->arrays.audio_driver,
         sizeof(audio_driver_opened.ident));
   strlcpy(audio_driver_opened.device, settings->arrays.audio_device,
         sizeof(audio_driver_opened.device));
   strlcpy(audio_driver_opened.resampler, settings->arrays.audio_resampler,
         sizeof(audio_driver_opened.resampler));
   /* What the last driver asked for on its way out, this open answers. */
   if (!audio_driver_kept.driver)
      retro_atomic_store_release_int(&audio_driver_st.reinit_request, 0);
   if (audio_driver_take_kept(&audio_driver_st, audio_driver_open_wrapper))
      ;
#ifdef HAVE_THREADS
   else if (audio_cb_inited || (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_PIPELINE_THREADED))
   {
      RARCH_LOG("[Audio] Starting threaded audio driver...\n");
      if (!audio_init_thread(
               &audio_driver_st.current_audio,
               &audio_driver_st.context_audio_data,
                *settings->arrays.audio_device
               ? settings->arrays.audio_device : NULL,
               settings->uints.audio_output_sample_rate, &new_rate,
               audio_latency,
               settings->bools.audio_thread_priority,
               settings->bools.thread_prefer_fast_cores,
               audio_driver_st.current_audio))
      {
         RARCH_ERR("[Audio] Cannot open threaded audio driver. Exiting...\n");
         return false;
      }
   }
   else
#endif
   {
      audio_driver_st.context_audio_data =
         audio_driver_st.current_audio->init(*settings->arrays.audio_device
               ? settings->arrays.audio_device : NULL,
               settings->uints.audio_output_sample_rate,
               audio_latency,
               &new_rate);
      /* It opens blocking, whatever the last one was asked for. */
      AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_NONBLOCK);
      RARCH_LOG("[Audio] Started synchronous audio driver.\n");
   }

   if (new_rate != 0)
      configuration_set_int(settings,
            settings->uints.audio_output_sample_rate, new_rate);

   if (!audio_driver_st.context_audio_data)
   {
      RARCH_ERR("Failed to initialize audio driver. Will continue without audio.\n");
      AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_ACTIVE);
   }
   /* A driver comes up running: it is started until audio_driver_stop().
    * The threaded wrapper's thread is created parked and is released by
    * the audio_driver_start() below, which sets this again. */
   else
      AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_STARTED);

   AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_USE_FLOAT);
   if (     (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_ACTIVE)
         && audio_driver_st.current_audio->use_float(
            audio_driver_st.context_audio_data))
      AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_USE_FLOAT);

   /* The layout the device opened with: stereo unless the driver can
    * say more. A wider device gets the upmix stage and its buffers,
    * sized to the largest write the pipeline makes. */
   audio_driver_st.out_layout   = AUDIO_LAYOUT_STEREO;
   audio_driver_st.out_channels = 2;
   audio_driver_st.core_layout  = AUDIO_LAYOUT_STEREO;
   if (     (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_ACTIVE)
         && audio_driver_st.current_audio->layout)
   {
      uint32_t layout = audio_driver_st.current_audio->layout(
            audio_driver_st.context_audio_data);
      if (layout != AUDIO_LAYOUT_STEREO && audio_layout_supported(layout))
      {
         unsigned ch   = audio_layout_channels(layout);
         size_t frames = audio_driver_st.output_samples_buf_length
               / (2 * sizeof(float));
         if (audio_driver_alloc_upmix(&audio_driver_st, frames, ch)
               && audio_upmix_init(&audio_driver_st.upmix, layout,
                  settings->uints.audio_output_sample_rate))
         {
            audio_driver_st.out_layout   = layout;
            audio_driver_st.out_channels = ch;
            audio_driver_st.upmix_frames = frames;
            RARCH_LOG("[Audio] Device opened with %u channels, layout 0x%03x%s; the stereo mix is upmixed to it.\n",
                  ch, layout,
                  (layout & (AUDIO_SPEAKER_SIDE_LEFT | AUDIO_SPEAKER_SIDE_RIGHT))
                  && !(layout & AUDIO_SPEAKER_BACK_LEFT) ? " (rear pair at the sides)" : "");
         }
         else
         {
            free(audio_driver_st.upmix_buf);
            audio_driver_st.upmix_buf = NULL;
            audio_driver_st.upmix_i16 = NULL;
            RARCH_WARN("[Audio] Device opened with layout 0x%03x but the upmix stage could not be set up; writing stereo.\n", layout);
         }
      }
      else if (layout != AUDIO_LAYOUT_STEREO)
         RARCH_WARN("[Audio] Device opened with layout 0x%03x, which the frontend cannot fill; writing stereo.\n", layout);
   }

   /* Headphones need only stereo output storage for the two ears. */
   audio_driver_st.virtualize = false;
   if (     (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_ACTIVE)
         && audio_driver_st.out_channels == 2
         && settings->bools.audio_headphone_virtual_surround)
   {
      size_t frames = audio_driver_st.output_samples_buf_length / (2 * sizeof(float));
      if (audio_upmix_init(&audio_driver_st.upmix, AUDIO_LAYOUT_5POINT1,
               settings->uints.audio_output_sample_rate)
            && audio_binaural_init(&audio_driver_st.binaural, AUDIO_LAYOUT_5POINT1,
               settings->uints.audio_output_sample_rate))
      {
         audio_driver_st.virtualize   = true;
         audio_driver_st.upmix_frames = frames;
         RARCH_LOG("[Audio] Headphone virtual surround: The stereo mix goes through a virtual 5.1 to two ears.\n");
      }
   }

#ifdef HAVE_THREADS
   /* The canonical wide frame only where the core's channels reach the
    * device as they are: a wider device, or the virtual 5.1. Otherwise
    * the producer folds to stereo and the ring carries that. The
    * wrapper is parked until audio_driver_start() below. */
   if (audio_driver_st.pipe_threaded)
   {
      size_t bytes;
      audio_driver_st.pipe_channels    = (audio_driver_st.core_multi
            && (audio_driver_st.out_channels > 2 || audio_driver_st.virtualize))
            ? AUDIO_PIPE_CANON_CHANNELS : 2;
      audio_driver_st.pipe_frame_bytes = audio_driver_st.pipe_channels
            * (audio_driver_st.pipe_float ? sizeof(float) : sizeof(int16_t));
      bytes = pipe_ring_frames * audio_driver_st.pipe_frame_bytes;
      if (bytes < 4096)
         bytes = 4096;
      if (!retro_spsc_init_mirrored(&audio_driver_st.pipe_ring, bytes))
      {
         /* Nothing may reach the ring; deinit frees the rest. */
         RARCH_ERR("[Audio] Cannot allocate the pipeline ring. Exiting...\n");
         AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_ACTIVE
               | AUDIO_FLAG_PIPELINE_THREADED);
         audio_driver_st.pipe_threaded = false;
         return false;
      }
      else
         RARCH_LOG("[Audio] Threaded pipeline: Ring holds %u frames of %u-channel %s core audio.\n",
               (unsigned)(audio_driver_st.pipe_ring.capacity / audio_driver_st.pipe_frame_bytes),
               audio_driver_st.pipe_channels,
               audio_driver_st.pipe_float ? "float" : "int16");
   }
#endif

   if (     !audio_sync
         && (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_ACTIVE))
   {
      if (     (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_ACTIVE)
            && audio_driver_st.context_audio_data)
         audio_driver_set_nonblock_state(true);
   }

   if (audio_driver_st.input <= 0.0f)
   {
      /* Should never happen. */
      RARCH_WARN("[Audio] Input rate is invalid (%.3f Hz)."
            " Using output rate (%u Hz).\n",
            audio_driver_st.input,
            settings->uints.audio_output_sample_rate);

      audio_driver_st.input = settings->uints.audio_output_sample_rate;
   }

   audio_driver_st.src_ratio_orig    =
      audio_driver_st.src_ratio_curr =
      (double)settings->uints.audio_output_sample_rate / audio_driver_st.input;
   audio_driver_st.out_rate          = settings->uints.audio_output_sample_rate;

   if (*settings->arrays.audio_resampler)
      strlcpy(audio_driver_st.resampler_ident,
            settings->arrays.audio_resampler,
            sizeof(audio_driver_st.resampler_ident));
   else
      audio_driver_st.resampler_ident[0] = '\0';

   audio_driver_st.resampler_quality = (enum resampler_quality)settings->uints.audio_resampler_quality;

   if (!audio_driver_resampler_realloc(&audio_driver_st,
            settings->bools.audio_resampler_hq_oversampling))
   {
      RARCH_ERR("[Audio] Failed to initialize resampler: \"%s\".\n",
            audio_driver_st.resampler_ident);
      AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_ACTIVE);
   }

   if (audio_driver_st.resampler_hq)
      RARCH_LOG("[Audio] HQ sinc oversampling active (nominal ratio %.3f).\n",
            audio_driver_st.src_ratio_orig);

   /* Freshly (re)allocated resampler: ring is clean, not in passthrough. */
   audio_driver_st.resampler_bypassed = false;

   /* Deterministic integer (s16) path: allocate an int16 resampler
    * mirroring the float one when the 'Resample to Fixed Integer' hint is
    * on and the selected backend has an int16 implementation.  Nothing
    * else reads it, and the hint reinits audio, so with the hint off no
    * integer tables are built.  It is used by audio_driver_flush() for
    * int16 cores unless a MIDI synth is sounding or a float-only DSP
    * filter is loaded; DSP (int16-capable), the mixer, non-unity gain and
    * fast-forward speedup are all handled in the integer domain.
    * Otherwise the float path runs. */
   if (audio_driver_st.resampler_data_int16 && audio_driver_st.resampler_int16_free)
   {
      audio_driver_st.resampler_int16_free(audio_driver_st.resampler_data_int16);
      audio_driver_st.resampler_data_int16 = NULL;
   }
   audio_driver_st.resampler_data_int16  = NULL;
   audio_driver_st.resampler_int16_process = NULL;
   audio_driver_st.resampler_int16_free    = NULL;
   audio_driver_st.resampler_int16_reset   = NULL;
   audio_driver_st.resampler_int16_sibling = NULL;
   if (     settings->bools.audio_fastpath_s16
         && audio_driver_st.resampler
         && audio_driver_st.resampler->short_ident)
   {
      const char *rs_ident = audio_driver_st.resampler->short_ident;
      retro_resampler_int16_t rs;
      retro_resampler_int16_new(&rs, rs_ident,
            audio_driver_st.resampler_quality,
            audio_driver_st.src_ratio_orig, audio_driver_st.resampler_hq);
      audio_driver_st.resampler_data_int16    = rs.data;
      audio_driver_st.resampler_int16_process = rs.process;
      audio_driver_st.resampler_int16_free    = rs.free;
      audio_driver_st.resampler_int16_reset   = rs.reset;
      audio_driver_st.resampler_int16_sibling = rs.sibling;
      if (audio_driver_st.resampler_int16_process)
         RARCH_LOG("[Audio] Resampler \"%s\": integer s16 path %s.\n",
               rs_ident,
               audio_driver_st.resampler_data_int16
                     ? "available" : "unavailable");
   }

   /* int16 scratch for the s16 path.  Same frame capacity as
    * input_data, in int16.  Its region is part of arena_int16 either way
    * (8 KiB at the default chunk size); what is gated is the pointer,
    * because flush uses it to decide whether the s16 path is live.
    *
    * The gate is deliberately the resampler and nothing else.  The scratch
    * is only *touched* when a synth is sounding or a DSP filter is loaded,
    * but both of those are runtime state that can change without an audio
    * reinit.  Narrowing the gate to either would leave the s16 path live
    * against a NULL scratch. */
   if (audio_driver_st.resampler_data_int16)
      audio_driver_st.input_data_int16 = arena_int16 + i16_in_scratch;

   AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_CONTROL);

   /* The sink estimate starts over with the driver. */
   audio_driver_st.sink_bias           = 1.0;
   retro_atomic_store_release_int(&audio_driver_st.sink_bias_q, 0);
   audio_driver_st.sink_started        = 0;
   audio_driver_st.sink_offered        = 0.0;
   audio_driver_st.sink_refused        = 0.0;
   audio_driver_st.sink_offered_raw    = 0;
   audio_driver_st.sink_accepted       = 0;
   audio_driver_st.sink_accepted_seen  = 0;
   audio_driver_st.sink_applied        = 0;
   audio_driver_st.sink_rate_hz        = 0.0;
   audio_driver_st.sink_source_hz      = 0.0;
   audio_driver_st.sink_warned         = 0;
   audio_driver_st.sink_warned_flush   = 0;

   /* The driver's buffer, whether or not rate control will use it: it
    * is what the latency setting became, shown in the statistics
    * overlay and read back here against the setting. It was read only
    * on the rate control path, so with rate control off the overlay
    * had nothing to show and the log nothing to say. */
   audio_driver_st.buffer_size = 0;
   if (     (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_ACTIVE)
         && audio_driver_st.current_audio->buffer_size)
   {
      audio_driver_st.buffer_size =
         audio_driver_st.current_audio->buffer_size(
               audio_driver_st.context_audio_data);
      if (audio_driver_st.buffer_size > 0)
      {
         /* The reported buffer against the setting, in the units the
          * user thinks in. Half of it is the rate control's setpoint,
          * so half of it in time is the latency this driver gives at
          * steady state; a driver that reports only some of its
          * stages, or in the wrong unit, shows here as a size that
          * does not match the setting. */
         unsigned out_rate     = new_rate
               ? new_rate : settings->uints.audio_output_sample_rate;
         /* the device's frame: the layout's channels, not two - a 5.1
          * driver's buffer read three times its size here */
         size_t   frame_bytes  = audio_driver_dev_frame_bytes(&audio_driver_st);
         double   buffer_ms    = out_rate
               ? (double)audio_driver_st.buffer_size / frame_bytes
                  * 1000.0 / out_rate
               : 0.0;
         const char *ident     = audio_driver_get_ident();
         RARCH_LOG("[Audio] Driver \"%s\" reports a %u-byte buffer: "
               "%.1f ms of %u-channel %s at %u Hz against a %u ms latency setting%s; "
               "rate control %s it near %.1f ms.\n",
               ident,
               (unsigned)audio_driver_st.buffer_size, buffer_ms,
               audio_driver_st.out_channels ? audio_driver_st.out_channels : 2,
               (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_USE_FLOAT) ? "float" : "int16",
               out_rate, audio_latency,
               latency_floored ? " (raised to the minimum)" : "",
               audio_rate_control ? "holds" : "is off; on, it would hold",
               buffer_ms / 2.0);
      }
   }

   if (
            (   !audio_cb_inited
             || audio_driver_st.pipe_threaded)
         && (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_ACTIVE)
         && (audio_rate_control)
         )
   {
      /* Audio rate control requires write_avail
       * and buffer_size to be implemented.
       *
       * The reported size must also be usable: it is the DRC setpoint's
       * denominator (half_size in audio_driver_compute_rate_adjust), so
       * zero yields an infinite or NaN rate_adjust. That propagates into
       * src_ratio_curr, and the sinc drivers' fixed-point time step is
       * (uint32_t)(phases / ratio), which collapses to 0 - leaving
       * `while (time < phases) { ...; time += 0; }` spinning and writing
       * past the output buffer. Several drivers can legitimately report
       * 0 here (asio, xaudio and both libnx audren drivers return 0 on a
       * null handle; audioio returns 0 when its ioctl fails), and oss
       * already carries a local "return something non-zero to avoid
       * SIGFPE" workaround for the same hazard. Check it once, centrally,
       * and fall back to no rate control rather than making every driver
       * defend itself. */
      if (    !audio_driver_st.current_audio->write_avail
           || !audio_driver_st.current_audio->buffer_size)
         RARCH_WARN("[Audio] Rate control was desired, but driver does not support needed features.\n");
      else if (audio_driver_st.buffer_size == 0)
         RARCH_WARN("[Audio] Rate control was desired, but the driver "
               "reported a zero buffer size.\n");
      else
         AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_CONTROL);
   }

   command_event(CMD_EVENT_DSP_FILTER_INIT, NULL);

   audio_driver_st.free_samples_count = 0;

   /* Reset DRC rate-limit state. cached_rate_adjust defaults to 1.0
    * (no adjustment) for the brief window before the first compute
    * crosses audio_st->drc_threshold_int16s. drc_threshold_int16s is
    * recomputed from the just-set input rate and av_info.timing.fps;
    * since SET_SYSTEM_AV_INFO drives audio reinit, mid-session rate
    * or fps changes flow through this same path. */
   audio_driver_st.cached_rate_adjust = 1.0;
   audio_driver_st.samples_since_drc  = 0;
#if defined(HAVE_THREADS) && !defined(AUDIO_DRIVER_PASS_EPOCH)
   /* Before anything that could start a thread reaching the mixer or
    * the DSP filter: those readers assume it is already there. */
   if (!audio_driver_st.state_lock)
      audio_driver_st.state_lock      = slock_new();
#endif
   /* Armed so the first flush measures rather than running on the
    * default factor until the sample-count gate trips. */
   audio_driver_st.drc_pending        = true;
   audio_driver_update_drc_threshold(&audio_driver_st);

#ifdef HAVE_AUDIOMIXER
   if (     (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_MIXER_INITED)
         && audio_driver_mixer_init_rate != settings->uints.audio_output_sample_rate)
      audio_driver_mixer_deinit();
#ifdef AUDIO_MIXER_TABLE_OWNERSHIP
   /* Kept for the process, like the table: a mixer task can still
    * reach for it after a deinit. */
   if (!audio_driver_st.mixer_table_ec_ok)
      audio_driver_st.mixer_table_ec_ok =
         retro_eventcount_init(&audio_driver_st.mixer_table_ec);
   if (     !(AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_MIXER_INITED)
         && audio_driver_st.mixer_table_ec_ok)
#else
   if (!(AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_MIXER_INITED))
#endif
   {
      audio_mixer_init(settings->uints.audio_output_sample_rate);
      audio_driver_mixer_init_rate = settings->uints.audio_output_sample_rate;
      AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_MIXER_INITED);
   }
#endif

   if (!audio_driver_transport_configure(settings))
      RARCH_WARN("[Audio] Pitch-preserving playback unavailable; using ordinary playback.\n");

   /* The wrapper thread is created parked and nothing restarts it after
    * a mid-session reinit (SET_SYSTEM_AV_INFO) - the runloop only issues
    * AUDIO_START around pause and menu transitions - so start it here
    * whenever it was created. */
   if (     (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_ACTIVE)
         && (   audio_cb_inited
             || (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_PIPELINE_THREADED)))
      audio_driver_start(false);

   audio_driver_presentation_changed = false;
   return true;

error:
   return audio_driver_deinit();
}

void audio_driver_pipeline_consumer_exit(void)
{
#ifdef HAVE_PYROWAVE
   record_pyrowave_receiver_audio_control(true);
#endif
   /* Release: the consumer's loop is done before the word that says so. */
   retro_atomic_store_release_int(&audio_driver_st.pipe_consumer_gone, 1);
}

void audio_driver_publish_runloop(void)
{
   int      ratio_bits;
   float    ratio;
   settings_t *settings = config_get_ptr();
   uint32_t rf = runloop_get_flags();
   int      v  = 0;
   if (rf & RUNLOOP_FLAG_PAUSED)
      v |= AUDIO_SNAP_PAUSED;
   if (rf & RUNLOOP_FLAG_SLOWMOTION)
      v |= AUDIO_SNAP_SLOWMOTION;
   /* A callback core's audio is paced by the device, not by retro_run:
    * fast-forward speeds the video while the callback keeps rendering
    * real time, so there is no surplus for the speed machinery to
    * absorb. Worse, that machinery measures flush cadence, and on the
    * callback's audio thread the cadence IS the device draining - the
    * measurement confirms whatever multiplier it last applied, seeded
    * at the configured ratio, which sped the audio up and crackled.
    * Every speed consumer reads this snapshot and callback cores never
    * run the threaded pipeline, so withholding the bit here restores
    * the stable behavior: fast-forward leaves callback audio alone.
    * Opting in publishes the bit, and the multiplier then comes from
    * the frame-end cadence measurement, never the flush's own (see
    * audio_driver_ff_callback_frame_end()). */
   if ((rf & RUNLOOP_FLAG_FASTMOTION)
         && (   !audio_driver_st.callback.callback
             || settings->bools.audio_fastforward_callback))
      v |= AUDIO_SNAP_FASTMOTION;
   if (settings->bools.audio_sync)
      v |= AUDIO_SNAP_SYNC;
   if (settings->bools.audio_fastforward_speedup)
      v |= AUDIO_SNAP_FF_SPEEDUP;
   if (settings->bools.audio_sink_rate_estimation)
      v |= AUDIO_SNAP_SINK_EST;
   if (settings->bools.audio_fastpath_s16)
      v |= AUDIO_SNAP_FASTPATH_S16;
   if (settings->bools.audio_time_stretch_lowpass)
      v |= AUDIO_SNAP_STRETCH_LPF;
   if (settings->bools.audio_pipeline_fill_cap)
      v |= AUDIO_SNAP_PIPE_CAP;
   {
      unsigned pace = runloop_state_get_ptr()->pace;
      if (pace & (RUNLOOP_PACE_VSYNC | RUNLOOP_PACE_SCANLINE
               | RUNLOOP_PACE_DISPLAY))
         v |= AUDIO_SNAP_DISPLAY_PACED;
      else if ((pace & RUNLOOP_PACE_AUDIO) && !(pace & RUNLOOP_PACE_TIMER))
         v |= AUDIO_SNAP_AUDIO_PACED;
   }
   if (audio_driver_st.writer_held)
      v |= AUDIO_SNAP_WRITER_HELD;
   audio_driver_st.writer_held = false;
   ratio = settings->floats.slowmotion_ratio;
   memcpy(&ratio_bits, &ratio, sizeof(ratio_bits));
   retro_atomic_store_release_int(
         &audio_driver_st.runloop_slowmotion_bits, ratio_bits);
   {
      /* The seed of the fast-forward estimate wants the ratio the
       * limiter runs the core at: the override's while one is
       * active, the setting's otherwise, resolved here where both
       * are the main thread's to read. */
      const struct retro_fastforwarding_override *o =
            &runloop_state_get_ptr()->fastmotion_override.current;
      ratio = (o->fastforward && o->ratio >= 0.0f)
            ? o->ratio : settings->floats.fastforward_ratio;
      memcpy(&ratio_bits, &ratio, sizeof(ratio_bits));
      retro_atomic_store_release_int(
            &audio_driver_st.runloop_ffratio_bits, ratio_bits);
   }
#ifdef HAVE_MENU
   if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
      v |= AUDIO_SNAP_MENU_ALIVE;
   if (settings->bools.menu_pause_libretro)
      v |= AUDIO_SNAP_MENU_PAUSES;
#ifdef HAVE_NETWORKING
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_ALLOW_PAUSE, NULL))
      v |= AUDIO_SNAP_ALLOW_PAUSE;
#else
   v |= AUDIO_SNAP_ALLOW_PAUSE;
#endif
#endif
#ifdef HAVE_MENU
   if (     !(rf & RUNLOOP_FLAG_CORE_RUNNING)
         || ((v & AUDIO_SNAP_MENU_ALIVE)
            && ((rf & RUNLOOP_FLAG_PAUSED)
               || ((v & AUDIO_SNAP_MENU_PAUSES) && (v & AUDIO_SNAP_ALLOW_PAUSE)))))
      v |= AUDIO_SNAP_MENU_FEEDS;
#endif
#if defined(HAVE_MENU) && defined(HAVE_THREADS)
   if (     (v & AUDIO_SNAP_MENU_FEEDS)
         && audio_driver_st.pipe_threaded && audio_driver_st.menu_source_enabled
         && !(AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_SUSPENDED))
   {
      if (!(retro_atomic_load_relaxed_int(&audio_driver_st.runloop_snapshot) & AUDIO_SNAP_MENU_SOURCE))
         retro_atomic_store_release_size(&audio_driver_st.pipe_menu_to,
               retro_atomic_load_relaxed_size(&audio_driver_st.pipe_ring.head));
      v |= AUDIO_SNAP_MENU_SOURCE;
   }
#endif
   {
      /* The pause the callback loop parks on, lifted: wake it */
      const int pause_bits = AUDIO_SNAP_PAUSED | AUDIO_SNAP_MENU_PAUSES
            | AUDIO_SNAP_MENU_ALIVE | AUDIO_SNAP_ALLOW_PAUSE;
      int old = retro_atomic_load_relaxed_int(&audio_driver_st.runloop_snapshot);
      retro_atomic_store_release_int(&audio_driver_st.runloop_snapshot, v);
      if ((old ^ v) & pause_bits)
         audio_driver_callback_park_notify();
   }
}

#ifdef HAVE_THREADS
/**
 * audio_driver_pipeline_pass_done:
 *
 * Audio thread. Says that ring space has opened, and with @drained
 * that the device is moving again if the producer had found it
 * stalled - false where that is not what happened: a pass dropped
 * while paused advances the generation so a waiting producer is not
 * left hanging, but it has not shown the device draining, and a
 * stop or reinit has not either.
 *
 * Exactly one of these per pass, which is the whole cadence of this
 * channel: what the producer waits for is a pass completing, so there
 * is nothing finer to report and nothing to batch. With no producer
 * parked the notify is a read-modify-write and a load.
 **/
static void audio_driver_pipeline_pass_done(audio_driver_state_t *audio_st,
      bool drained)
{
   /* Cleared before the generation it is read with: a producer woken by
    * the notify below re-reads both, and must not find the new
    * generation beside a stall that this pass has just disproved. */
   if (drained)
      retro_atomic_store_release_int(&audio_st->pipe_stalled, 0);
   retro_atomic_fetch_add_int(&audio_st->pipe_gen, 1);
   retro_eventcount_notify(&audio_st->pipe_space);
}
#endif

/**
 * audio_driver_pipeline_signal:
 *
 * Main thread. Wakes the consumer once for everything published since
 * its last wake. Called at the frame end and from the per-frame
 * producers that run without one (menu audio, rewind reversal), and before
 * a full-ring space wait that would otherwise prevent the frame from ending.
 **/
#ifdef HAVE_THREADS
/* A pause or resume the consumer has yet to carry out: a consumer
 * parked for data returns to audio_driver_callback() to do it. */
static bool audio_driver_pipeline_pause_pending(audio_driver_state_t *audio_st)
{
   return retro_atomic_load_acquire_int(&audio_st->pipe_tail_seq)
         != retro_atomic_load_relaxed_int(&audio_st->pipe_tail_seen)
      || retro_atomic_load_acquire_int(&audio_st->pipe_resume_seq)
         != retro_atomic_load_relaxed_int(&audio_st->pipe_resume_seen)
      || retro_atomic_load_acquire_int(&audio_st->pipe_rate_seq)
         != retro_atomic_load_relaxed_int(&audio_st->pipe_rate_seen)
      || retro_atomic_load_acquire_int(&audio_st->pipe_transport_seq)
         != retro_atomic_load_relaxed_int(&audio_st->pipe_transport_seen)
      || retro_atomic_load_acquire_int(&audio_st->pipe_format_seq)
         != retro_atomic_load_relaxed_int(&audio_st->pipe_format_seen);
}
#endif

static void audio_driver_pipeline_signal(audio_driver_state_t *audio_st)
{
#ifdef HAVE_THREADS
   if (!audio_st->pipe_threaded)
      return;
   retro_atomic_fetch_add_int(&audio_st->pipe_data_gen, 1);
   retro_eventcount_notify(&audio_st->pipe_data);
#else
   (void)audio_st;
#endif
}

/* What a backend without pointer atomics still takes the state lock
 * for; nothing where they are. */
#ifdef AUDIO_DRIVER_PASS_EPOCH
#define AUDIO_DRIVER_SHARED_LOCK()   do { } while (0)
#define AUDIO_DRIVER_SHARED_UNLOCK() do { } while (0)
#else
#define AUDIO_DRIVER_SHARED_LOCK()   audio_driver_state_lock()
#define AUDIO_DRIVER_SHARED_UNLOCK() audio_driver_state_unlock()
#endif

/**
 * audio_driver_state_lock:
 *
 * Brackets a pass: what reads the DSP filter, the record tap and the
 * device. A holder counts itself in pass_seq, which the filter and the
 * tap are retired against. Passes are one at a time by construction:
 * the consumer's, or with the threaded pipeline parked the main
 * thread's, or without it the inline holder's (audio_driver_inline_
 * claim()). Only a backend without pointer atomics makes the state
 * lock behind it a mutex.
 **/
static void audio_driver_state_lock(void)
{
#if defined(HAVE_THREADS) && !defined(AUDIO_DRIVER_PASS_EPOCH)
   if (audio_driver_st.state_lock)
      slock_lock(audio_driver_st.state_lock);
#endif
#ifdef AUDIO_DRIVER_PASS_EPOCH
   /* Fenced against a retire's: a pass counted after the retire looked
    * reads the pointer it cleared. */
   retro_atomic_fetch_add_int(&audio_driver_st.pass_seq, 1);
   retro_atomic_thread_fence_seq_cst();
#endif
}

static void audio_driver_state_unlock(void)
{
#ifdef AUDIO_DRIVER_PASS_EPOCH
   retro_atomic_fetch_add_int(&audio_driver_st.pass_seq, 1);
#endif
#if defined(HAVE_THREADS) && !defined(AUDIO_DRIVER_PASS_EPOCH)
   if (audio_driver_st.state_lock)
      slock_unlock(audio_driver_st.state_lock);
#endif
}

int audio_driver_record_tap_install(struct record_audio_tap *tap)
{
#if defined(HAVE_RECORD_MEDIACODEC) || defined(HAVE_PYROWAVE) || defined(RECORD_AUDIO_TAP_TEST)
   audio_driver_state_t *s = &audio_driver_st;
   struct record_audio_tap *cur;
   if (!tap)
      return -1;
#ifdef AUDIO_DRIVER_PASS_EPOCH
   /* Again once the pass under way is over. */
   if (retro_atomic_load_acquire_int(&s->pass_seq) & 1)
      return 0;
   /* Again once a tap coming out has ended. */
   if (s->record_tap_detached)
      return 0;
#elif defined(HAVE_THREADS)
   if (s->state_lock && !slock_try_lock(s->state_lock))
      return 0;
#endif
   cur = (struct record_audio_tap*)AUDIO_DRIVER_PTR_GET(&s->record_tap);
   if (cur != tap)
   {
      if (     cur
            || !(AUDIO_FLAGS_GET(s) & AUDIO_FLAG_ACTIVE)
            || s->out_rate != record_audio_tap_rate(tap)
            || !record_audio_tap_begin(tap))
         cur = NULL;
      else
      {
         /* Begun before the store that lets a pass see it. */
         AUDIO_DRIVER_PTR_SET(&s->record_tap, tap);
         cur = tap;
      }
   }
#if !defined(AUDIO_DRIVER_PASS_EPOCH) && defined(HAVE_THREADS)
   if (s->state_lock)
      slock_unlock(s->state_lock);
#endif
   return cur == tap ? 1 : -1;
#else
   (void)tap;
   return -1;
#endif
}

bool audio_driver_record_tap_remove(struct record_audio_tap *tap)
{
#if defined(HAVE_RECORD_MEDIACODEC) || defined(HAVE_PYROWAVE) || defined(RECORD_AUDIO_TAP_TEST)
   audio_driver_state_t *s = &audio_driver_st;
   bool ready;
   if (!tap)
      return true;
#ifdef AUDIO_DRIVER_PASS_EPOCH
   /* The pass under way pushes to the tap still; then it comes out, and
    * ends once no pass that could have seen it remains. */
   if (s->record_tap_detached != tap)
   {
      if (retro_atomic_load_acquire_int(&s->pass_seq) & 1)
         return false;
      if (retro_atomic_cas_ptr(&s->record_tap, tap, NULL))
         s->record_tap_detached = tap;
   }
   retro_atomic_thread_fence_seq_cst();
   if (retro_atomic_load_acquire_int(&s->pass_seq) & 1)
      return false;
   if (s->record_tap_detached == tap)
   {
      s->record_tap_detached = NULL;
      record_audio_tap_retire(tap, false);
   }
#else
#ifdef HAVE_THREADS
   if (s->state_lock && !slock_try_lock(s->state_lock))
      return false;
#endif
   if (s->record_tap == tap)
   {
      s->record_tap = NULL;
      record_audio_tap_retire(tap, false);
   }
#endif
   ready = record_audio_tap_end(tap, NULL);
#if !defined(AUDIO_DRIVER_PASS_EPOCH) && defined(HAVE_THREADS)
   if (s->state_lock)
      slock_unlock(s->state_lock);
#endif
   return ready;
#else
   return tap == NULL;
#endif
}

/* Converts to the device's format if it needs it, and writes. The pause
 * tail reaches the device outside audio_driver_flush()'s own conversion. */
static void audio_driver_write_float(audio_driver_state_t *audio_st,
      const audio_driver_t *audio, const float *data, size_t frames)
{
   if (frames < 1)
      return;
   if (frames > AUDIO_PAUSE_TAIL_FRAMES)
      frames = AUDIO_PAUSE_TAIL_FRAMES;
   if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_USE_FLOAT)
      audio_driver_write_frames(audio_st, audio, data, frames, true, false);
   else
   {
      int16_t *buf = audio_st->pause_scratch.tail.pcm;
      if (audio_st->out_channels == 2 && !audio_st->virtualize)
      {
         audio_driver_stage_write(audio_st, audio, audio_stage_narrow, data,
               frames, 2 * sizeof(int16_t), (uint8_t*)buf, false);
         return;
      }
      convert_float_to_s16(buf, data, frames * 2);
      audio_driver_write_frames(audio_st, audio, buf, frames, false, false);
   }
}

static unsigned audio_driver_pause_hist_idx(
      audio_driver_state_t *audio_st, unsigned age)
{
   return (audio_st->pause_hist_pos + AUDIO_PAUSE_HIST_FRAMES - age)
         % AUDIO_PAUSE_HIST_FRAMES;
}

/* The stereo frame 'age' frames back from the most recently played one; age
 * 1 is that frame itself. The caller checks the age against
 * pause_hist_fill. */
static const float *audio_driver_pause_hist_at(
      audio_driver_state_t *audio_st, unsigned age)
{
   return &audio_st->pause_hist[audio_driver_pause_hist_idx(audio_st, age) * 2];
}

/* Period, in output frames, that the pause tail should repeat: the lag whose
 * copy of the last AUDIO_PAUSE_TAIL_CORR_FRAMES frames matches them best.
 *
 * Fading the last sample as a constant is a decaying DC offset rather than a
 * decaying sound, and is heard as a thump. Repeating one period keeps the
 * spectrum of what was playing and only takes its level away - the same
 * concealment a packet-loss hider does.
 *
 * Returns 0 when there is not enough history to search, leaving the caller on
 * the DC ramp. */
static unsigned audio_driver_pause_tail_period(
      audio_driver_state_t *audio_st, float *mono)
{
   unsigned p;
   unsigned best      = AUDIO_PAUSE_TAIL_MIN_PERIOD;
   float    best_diff = 0.0f;
   unsigned max_p     = AUDIO_PAUSE_TAIL_MAX_PERIOD;
   unsigned k;

   if (audio_st->pause_hist_fill
         < AUDIO_PAUSE_TAIL_MIN_PERIOD + AUDIO_PAUSE_TAIL_CORR_FRAMES)
      return 0;
   /* Search only as far back as there is history for. */
   if (audio_st->pause_hist_fill < max_p + AUDIO_PAUSE_TAIL_CORR_FRAMES)
      max_p = audio_st->pause_hist_fill - AUDIO_PAUSE_TAIL_CORR_FRAMES;

   /* Matched on the channel sum: the two channels share a fundamental, and
    * scoring them together stops a quiet channel's noise choosing the period
    * for a loud one. The energy only decides whether there is anything here
    * worth matching. Check the rest only if the newest sum is silent. */
   {
      const float *f = audio_driver_pause_hist_at(audio_st, 1);
      float v = f[0] + f[1];
      if (v * v == 0.0f)
      {
         float e_ref = 0.0f;
         for (k = 1; k < AUDIO_PAUSE_TAIL_CORR_FRAMES; k++)
         {
            f = audio_driver_pause_hist_at(audio_st, 1 + k);
            v = f[0] + f[1];
            e_ref += v * v;
         }
         if (e_ref <= 0.0f)
            return 0;
      }
   }

   /* Seed both overlapping windows at the first lag. Later lags need only
    * one new channel sum each. Keep the original accumulation order. */
   for (k = 0; k < AUDIO_PAUSE_TAIL_CORR_FRAMES; k++)
   {
      const float *a = audio_driver_pause_hist_at(audio_st, 1 + k);
      const float *b = audio_driver_pause_hist_at(audio_st, 1 + best + k);
      float v = a[0] + a[1];
      float w = b[0] + b[1];
      float d = v - w;
      mono[k] = v;
      mono[best + k] = w;
      best_diff += d * d;
   }
   if (best_diff == 0.0f)
      return best;

   p = AUDIO_PAUSE_TAIL_MIN_PERIOD + 1;
#if defined(__SSE2__) && !defined(__FAST_MATH__) && !defined(_M_FP_FAST) \
      && !defined(__FMA__) && !defined(__FMA4__) \
      && (!defined(__i386__) || defined(__SSE_MATH__))
   /* Score eight consecutive lags in parallel. Each lane still adds
    * the squared differences in frame order. Visit the scores in lag
    * order too, so tied periods keep the shortest match. */
   if (audio_upmix_simd_enabled)
      for (; p + 7 <= max_p; p += 8)
      {
         float scores[8];
         __m128 lo = _mm_setzero_ps(), hi = _mm_setzero_ps();
         for (k = 0; k < 8; k++)
         {
            unsigned age = p + k + AUDIO_PAUSE_TAIL_CORR_FRAMES;
            const float *f = audio_driver_pause_hist_at(audio_st, age);
            mono[age - 1] = f[0] + f[1];
         }
         for (k = 0; k < AUDIO_PAUSE_TAIL_CORR_FRAMES; k++)
         {
            __m128 v = _mm_set1_ps(mono[k]);
            __m128 a = _mm_sub_ps(v, _mm_loadu_ps(mono + p + k));
            __m128 b = _mm_sub_ps(v, _mm_loadu_ps(mono + p + k + 4));
            lo = _mm_add_ps(lo, _mm_mul_ps(a, a));
            hi = _mm_add_ps(hi, _mm_mul_ps(b, b));
         }
         _mm_storeu_ps(scores, lo);
         _mm_storeu_ps(scores + 4, hi);
         for (k = 0; k < 8; k++)
            if (scores[k] < best_diff)
            {
               best = p + k;
               best_diff = scores[k];
               if (best_diff == 0.0f)
                  return best;
            }
      }
#endif
   for (; p <= max_p; p++)
   {
      float diff = 0.0f;
      const float *f = audio_driver_pause_hist_at(audio_st,
            p + AUDIO_PAUSE_TAIL_CORR_FRAMES);
      mono[p + AUDIO_PAUSE_TAIL_CORR_FRAMES - 1] = f[0] + f[1];
      for (k = 0; k < AUDIO_PAUSE_TAIL_CORR_FRAMES; k++)
      {
         float d = mono[k] - mono[p + k];
         diff += d * d;
      }
      /* Scored by distance rather than correlation: a normalised
       * correlation is blind to level, so the same phrase at half or twice
       * the volume scores a perfect 1.0 and repeating it steps the
       * waveform. */
      if (diff < best_diff)
      {
         best_diff = diff;
         best      = p;
         /* Squared distance cannot improve on an exact match. The
          * ascending search already selected the shortest tied period. */
         if (diff == 0.0f)
            break;
      }
   }

   /* No threshold on the score: content with no periodicity has no right
    * answer, and repeating the closest recent stretch of it still hands back
    * the right spectrum at the right level. The DC ramp is only for having no
    * history. */
   return best;
}

/* Answered on the ramp, not on RUNLOOP_FLAG_PAUSED: menu_pause_libretro
 * stops core_run() without setting it, so a core with its own audio thread
 * carries on after the tail, and a state load is not paused at all. Only
 * the core's own audio is gated; the menu filler and mixer share the flush. */
static bool audio_driver_core_silenced(void)
{
   return retro_atomic_load_acquire_int(
         &audio_driver_st.core_silenced) != 0;
}

static INLINE void audio_driver_pause_ramp(audio_driver_state_t *audio_st,
      float *ramp, const float *join, unsigned period, unsigned n)
{
#ifdef AUDIO_PAUSE_CACHE_COSINE
   /* For a power-of-two length, scaling the index by the same
    * power of two as the divisor preserves the rounded angle. */
   unsigned step = audio_pause_cosine_ready && n && !(n & (n - 1))
         ? AUDIO_PAUSE_TAIL_FRAMES / n : 0;
#endif
   unsigned i;
   for (i = 0; i < n; )
   {
      unsigned u;
      unsigned count = n - i;
      if (period && count > period)
         count = period;
      for (u = 0; u < count; u++, i++)
      {
         /* Raised cosine: a linear ramp still corners at both ends. */
#ifdef AUDIO_PAUSE_CACHE_COSINE
         float cosine = step ? audio_pause_cosine[(i + 1) * step - 1]
               : cosf((float)M_PI * (float)(i + 1) / (float)n);
         float g = 0.5f * (1.0f + cosine);
#else
         float g = 0.5f * (1.0f + cosf((float)M_PI * (float)(i + 1)
               / (float)n));
#endif
         if (period)
         {
            /* Age 'period' continues the waveform from where it stopped;
             * wrapping back to it repeats that cycle for as long as the
             * envelope lasts. */
            const float *f = audio_driver_pause_hist_at(audio_st, period - u);
            /* Over whichever is shorter, the join window or the period. The
             * correction must be spent by the time the repeat wraps: the
             * waveform steps by -join there and j returning to 1 is what
             * cancels it, so an undecayed remainder would recur every wrap as
             * a sawtooth at the period's own rate. */
            unsigned    jn = (AUDIO_PAUSE_TAIL_JOIN_FRAMES < period)
                  ? AUDIO_PAUSE_TAIL_JOIN_FRAMES : period - 1;
            float        j = (u < jn)
                  ? (1.0f - (float)u / (float)jn)
                  : 0.0f;
            ramp[(i * 2) + 0] = (f[0] + join[0] * j) * g;
            ramp[(i * 2) + 1] = (f[1] + join[1] * j) * g;
         }
         else
         {
            ramp[(i * 2) + 0] = audio_st->last_out[0] * g;
            ramp[(i * 2) + 1] = audio_st->last_out[1] * g;
         }
      }
   }
}

/* Ends the stream on a period-matched ramp, written to the device: the
 * thread that writes to it, under the state lock. */
static void audio_driver_pause_tail(audio_driver_state_t *audio_st,
      const audio_driver_t *audio, bool write)
{
   audio_st->fade_in_frames = 0;

   /* Only when something was playing is there a step to smooth. */
   if (     write
         && (  audio_st->last_out[0] != 0.0f
            || audio_st->last_out[1] != 0.0f))
   {
      float   *ramp = audio_st->pause_scratch.tail.ramp;
      void    *region = NULL;
      unsigned period;
      unsigned n      = AUDIO_PAUSE_TAIL_FRAMES;
      float    join[2];

      /* While fast-forward keeps a non-blocking device pinned full only a
       * fraction of the tail fits; fit the ramp to the room so it still
       * reaches silence. */
      if (     (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK)
            && audio->write_avail)
      {
         size_t fb   = audio_driver_dev_frame_bytes(audio_st);
         size_t room = audio->write_avail(audio_st->context_audio_data) / fb;
         if (room < n)
            n = (unsigned)room;
      }

      /* With room for one frame the envelope starts at its silent end.
       * Its waveform does not need a history search. */
      period = n > 1 ? audio_driver_pause_tail_period(audio_st,
            audio_st->pause_scratch.mono) : 0;

      /* However good the match, the repeat starts at its own value rather
       * than the one the stream stopped on, and that difference is a step at
       * the head of the ramp where the gain is still 1. Start the tail where
       * the audio actually stopped and let the correction decay away. The
       * same difference recurs at every wrap, so it is applied against the
       * position within the period rather than within the ramp. */
      if (period)
      {
         /* Age period+1, not period: the frame matching the last one played
          * is a whole period before it, and age period is already its
          * successor - the frame the tail opens on. */
         const float *f = audio_driver_pause_hist_at(audio_st, period + 1);
         join[0] = audio_st->last_out[0] - f[0];
         join[1] = audio_st->last_out[1] - f[1];
      }
      else
         join[0] = join[1] = 0.0f;

      if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_USE_FLOAT)
      {
         region = audio_driver_lend_stereo_block(audio_st, audio, n * 2 * sizeof(float));
         if (region)
            ramp = (float*)region;
      }
      /* Specialise the common full-length ramp at unit table stride. */
      if (n == AUDIO_PAUSE_TAIL_FRAMES)
         audio_driver_pause_ramp(audio_st, ramp, join, period, AUDIO_PAUSE_TAIL_FRAMES);
      else
         audio_driver_pause_ramp(audio_st, ramp, join, period, n);
      if (region)
         audio->write_end(audio_st->context_audio_data, n * 2 * sizeof(float));
      else
         audio_driver_write_float(audio_st, audio, ramp, n);
   }

   audio_st->last_out[0]       = 0.0f;
   audio_st->last_out[1]       = 0.0f;
   audio_st->pause_mute_frames = AUDIO_PAUSE_MUTE_FRAMES;
   /* The stretch holds its lookahead of stale audio at full level, and the
    * silence the menu feeds would push it out behind the ramp that just
    * ended the sound. Safe to discard here and nowhere else: the output is
    * going to silence either way. */
   audio_driver_inline_reset(audio_st);
}

/* What a resume resets: the stream comes back on a ramp from
 * audio_driver_flush(), and the device is refilled ahead of it when it
 * was down; see audio_driver_resume_topup(). */
static void audio_driver_resume_reset(audio_driver_state_t *audio_st,
      bool was_silenced)
{
   if (was_silenced)
      audio_st->resume_topup_pending = true;
   /* Whatever the pipeline was holding at the pause is long gone; do not
    * take the resumed audio for it. */
   audio_st->pause_mute_frames = 0;
}

#ifdef HAVE_THREADS
static void audio_driver_inline_format_apply(audio_driver_state_t *audio_st,
      bool floating, bool multi);

/* The main thread's pause, resume, format and reset requests, oldest
 * first; by the consumer before each pass, by the submitting thread
 * without the threaded pipeline, or by the main thread with neither
 * running (a stop, with the consumer parked, writes no tail into the
 * stopped device). Inside a pass. */
static void audio_driver_requests_apply(audio_driver_state_t *audio_st,
      bool write_tail)
{
   int seq[7], kind[7];
   int n    = 0;
   int done;
   bool deferred = false;
   int i, k;
   int tail   = retro_atomic_load_acquire_int(&audio_st->pipe_tail_seq);
   int resume = retro_atomic_load_acquire_int(&audio_st->pipe_resume_seq);
   int format = retro_atomic_load_acquire_int(&audio_st->inline_format_seq);
   int reset  = retro_atomic_load_acquire_int(&audio_st->inline_reset_seq);
   int rate   = retro_atomic_load_acquire_int(&audio_st->pipe_rate_seq);
   int trans  = retro_atomic_load_acquire_int(&audio_st->pipe_transport_seq);
   int format_src = retro_atomic_load_acquire_int(&audio_st->pipe_format_seq);
   if (tail != retro_atomic_load_relaxed_int(&audio_st->pipe_tail_seen))
   {  seq[n] = tail;   kind[n++] = 0; }
   if (resume != retro_atomic_load_relaxed_int(&audio_st->pipe_resume_seen))
   {  seq[n] = resume; kind[n++] = 1; }
   if (format != retro_atomic_load_relaxed_int(&audio_st->inline_format_seen))
   {  seq[n] = format; kind[n++] = 2; }
   if (reset != retro_atomic_load_relaxed_int(&audio_st->inline_reset_seen))
   {  seq[n] = reset;  kind[n++] = 3; }
   if (rate != retro_atomic_load_relaxed_int(&audio_st->pipe_rate_seen))
   {  seq[n] = rate;   kind[n++] = 4; }
   if (trans != retro_atomic_load_relaxed_int(&audio_st->pipe_transport_seen))
   {  seq[n] = trans;  kind[n++] = 5; }
   if (format_src != retro_atomic_load_relaxed_int(&audio_st->pipe_format_seen))
   {  seq[n] = format_src; kind[n++] = 6; }
   /* Oldest first; the sequence wraps, so compared by difference. */
   for (i = 1; i < n; i++)
      for (k = i; k > 0 && seq[k] - seq[k - 1] < 0; k--)
      {
         int t = seq[k];  seq[k]  = seq[k - 1];  seq[k - 1]  = t;
         t     = kind[k]; kind[k] = kind[k - 1]; kind[k - 1] = t;
      }
   for (i = 0; i < n; i++)
   {
      switch (kind[i])
      {
         case 0:
            /* Without the threaded pipeline the ramp's arming is the
             * submitter's, as is the rest of a pause and a resume. */
            if (!audio_st->pipe_threaded)
               retro_atomic_store_release_int(&audio_st->fade_in_pending, 0);
            audio_driver_pause_tail(audio_st, audio_st->current_audio,
                  write_tail);
            break;
         case 1:
            {
               bool topup = retro_atomic_load_acquire_int(
                     &audio_st->pipe_resume_topup) != 0;
               if (!audio_st->pipe_threaded && topup)
                  retro_atomic_store_release_int(&audio_st->fade_in_pending, 1);
               audio_driver_resume_reset(audio_st, topup);
            }
            break;
         case 2:
            {
               int f = retro_atomic_load_acquire_int(&audio_st->inline_format);
               audio_driver_inline_format_apply(audio_st, (f & 1) != 0,
                     (f & 2) != 0);
            }
            break;
         case 3:
            audio_driver_inline_reset(audio_st);
            audio_driver_reset_resamplers(audio_st);
            break;
         case 4:
            audio_driver_rate_install();
            break;
         case 5:
            deferred = !audio_driver_transport_install(audio_st);
            break;
         default:
            audio_driver_format_install(audio_st);
            break;
      }
   }
   /* Done up to the newest request seen: one numbered but not yet in its
    * word is still pending, and is carried out once it is. */
   done = tail;
   if (resume - done > 0) done = resume;
   if (format - done > 0) done = format;
   if (reset  - done > 0) done = reset;
   if (rate   - done > 0) done = rate;
   if (trans  - done > 0) done = trans;
   if (format_src - done > 0) done = format_src;
   retro_atomic_store_release_int(&audio_st->pipe_format_seen, format_src);
   /* A transport change left for the next pass keeps the check open. */
   if (deferred)
      done = trans - 1;
   else
      retro_atomic_store_release_int(&audio_st->pipe_transport_seen, trans);
   retro_atomic_store_release_int(&audio_st->pipe_tail_seen,     tail);
   retro_atomic_store_release_int(&audio_st->pipe_resume_seen,   resume);
   retro_atomic_store_release_int(&audio_st->inline_format_seen, format);
   retro_atomic_store_release_int(&audio_st->inline_reset_seen,  reset);
   retro_atomic_store_release_int(&audio_st->pipe_rate_seen,     rate);
   retro_atomic_store_release_int(&audio_st->inline_req_done,    done);
}

/* The consumer's, before each pass. */
static void audio_driver_pipeline_pause_apply(audio_driver_state_t *audio_st,
      bool write_tail)
{
   if (     retro_atomic_load_acquire_int(&audio_st->pipe_pause_seq)
         == retro_atomic_load_relaxed_int(&audio_st->inline_req_done))
      return;
   audio_driver_state_lock();
   audio_driver_requests_apply(audio_st, write_tail);
   audio_driver_state_unlock();
}

/* Without the threaded pipeline: holds the inline state for the calling
 * thread, the one that submits, and carries out what the main thread
 * has asked for. False when the main thread is carrying a request out
 * itself; the caller drops what it was handing over rather than wait.
 * Nests on the thread that holds it. */
static bool audio_driver_inline_claim(audio_driver_state_t *audio_st)
{
#ifdef AUDIO_DRIVER_PASS_EPOCH
   size_t me = (size_t)sthread_get_current_thread_id();
   if (retro_atomic_load_acquire_size(&audio_st->inline_holder) == me)
   {
      audio_st->inline_depth++;
      return true;
   }
   if (retro_atomic_load_relaxed_size(&audio_st->inline_owner) != me)
      retro_atomic_store_release_size(&audio_st->inline_owner, me);
   if (!retro_atomic_cas_int(&audio_st->inline_busy, 0, 1))
      return false;
   retro_atomic_store_release_size(&audio_st->inline_holder, me);
   audio_st->inline_depth = 1;
#endif
   audio_driver_state_lock();
   if (     retro_atomic_load_acquire_int(&audio_st->pipe_pause_seq)
         != retro_atomic_load_relaxed_int(&audio_st->inline_req_done))
      audio_driver_requests_apply(audio_st, true);
   return true;
}

static void audio_driver_inline_release(audio_driver_state_t *audio_st)
{
#ifdef AUDIO_DRIVER_PASS_EPOCH
   if (--audio_st->inline_depth)
      return;
#endif
   audio_driver_state_unlock();
#ifdef AUDIO_DRIVER_PASS_EPOCH
   /* The holder cleared first, so no other thread takes itself for one. */
   retro_atomic_store_release_size(&audio_st->inline_holder, 0);
   retro_atomic_store_release_int(&audio_st->inline_busy, 0);
#endif
}

#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static void audio_driver_inline_settle_now(audio_driver_state_t *audio_st)
{
   if (     !audio_st->pipe_threaded
         &&    retro_atomic_load_acquire_int(&audio_st->pipe_pause_seq)
            != retro_atomic_load_relaxed_int(&audio_st->inline_req_done)
         && audio_driver_inline_claim(audio_st))
      audio_driver_inline_release(audio_st);
}

/* A submit's way in, before its own gates: requests are carried out
 * while the core's audio is silenced too. */
#define audio_driver_inline_settle(audio_st) \
   audio_driver_inline_settle_now(audio_st)

/* The main thread, once a request is published: carried out here when
 * this is the thread that submits, or no thread has yet; otherwise by
 * that thread. */
static void audio_driver_inline_kick(audio_driver_state_t *audio_st)
{
#ifdef AUDIO_DRIVER_PASS_EPOCH
   size_t owner = retro_atomic_load_acquire_size(&audio_st->inline_owner);
   if (owner && owner != (size_t)sthread_get_current_thread_id())
      return;
#endif
   if (audio_driver_inline_claim(audio_st))
      audio_driver_inline_release(audio_st);
}

/* Publishes a request word; the caller carries it out or kicks. */
static void audio_driver_request_post(audio_driver_state_t *audio_st,
      retro_atomic_int_t *word)
{
   retro_atomic_store_release_int(word,
         retro_atomic_fetch_add_int(&audio_st->pipe_pause_seq, 1) + 1);
}
#else
/* One thread does everything. */
#define audio_driver_inline_claim(st)      (true)
#define audio_driver_inline_release(st)    ((void)0)
#define audio_driver_inline_settle(st)     ((void)0)
#define audio_driver_inline_settle_now(st) ((void)0)
#endif

void audio_driver_pause_fade(bool paused)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   const audio_driver_t *audio    = audio_st->current_audio;
   bool was_silenced;

   /* The paused interval is not a flush interval. Asked of whichever
    * thread measures (see audio_driver_ff_mult_invalidate()). */
   audio_driver_ff_mult_invalidate(audio_st);

   if (     !audio
         || !audio->write
         || !audio_st->context_audio_data
         || !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE))
      return;

   /* Whether the stream is already down decides what a resume has to do, so
    * read it before the store below overwrites it. */
   was_silenced = audio_driver_core_silenced();

   /* Published first, so a core delivering on a thread of its own stops
    * handing audio over at once. See audio_driver_core_silenced(). */
   retro_atomic_store_release_int(&audio_st->core_silenced, paused ? 1 : 0);
   if (!paused)
      audio_driver_callback_park_notify();
   /* A pause drains the device itself; its resume refills it */
   if (paused)
      retro_atomic_store_release_int(&audio_st->ff_drain_frames, 0);

#ifdef HAVE_THREADS
   if (paused)
   {
      /* Nothing published so far reaches the device: the tail ends the
       * stream, and the consumer takes the ring out up to here. */
      retro_atomic_store_release_size(&audio_st->pipe_discard_to,
            retro_atomic_load_acquire_size(&audio_st->pipe_ring.head));
      retro_atomic_fetch_add_int(&audio_st->pipe_discard_gen, 1);
      audio_driver_pipe_fade_publish(audio_st, false, 0);
   }

   /* The consumer writes the tail and resets for the resume, or without
    * the threaded pipeline the thread that submits: nothing here waits
    * for it, nor writes to the device beside it. */
   if (!paused)
      retro_atomic_store_release_int(&audio_st->pipe_resume_topup,
            was_silenced ? 1 : 0);
   if (audio_st->pipe_threaded)
   {
      /* Only when the stream was actually taken down: a resume can
       * arrive without its pause (menu_pause_libretro turned off from
       * inside the menu it paused), and ramping audio that never
       * stopped is a dip in the middle of it. */
      if (paused)
         retro_atomic_store_release_int(&audio_st->fade_in_pending, 0);
      else if (was_silenced)
         retro_atomic_store_release_int(&audio_st->fade_in_pending, 1);
      audio_driver_request_post(audio_st,
            paused ? &audio_st->pipe_tail_seq : &audio_st->pipe_resume_seq);
      audio_driver_pipeline_signal(audio_st);
      return;
   }
   audio_driver_request_post(audio_st,
         paused ? &audio_st->pipe_tail_seq : &audio_st->pipe_resume_seq);
   audio_driver_inline_kick(audio_st);
#else
   if (paused)
   {
      retro_atomic_store_release_int(&audio_st->fade_in_pending, 0);
      audio_driver_pause_tail(audio_st, audio, true);
   }
   else
   {
      /* Ramp the first frames of whatever comes back, in audio_driver_flush;
       * only when the stream was actually taken down. */
      if (was_silenced)
         retro_atomic_store_release_int(&audio_st->fade_in_pending, 1);
      audio_driver_resume_reset(audio_st, was_silenced);
   }
#endif
}

bool audio_driver_jump_fade_begin(void)
{
   if (audio_driver_core_silenced())
      return false;
   audio_driver_pause_fade(true);
   return true;
}

void audio_driver_jump_fade_end(bool ramped)
{
   if (ramped)
      audio_driver_pause_fade(false);
}

void audio_driver_fastforward_end(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   bool ramped                    = audio_driver_jump_fade_begin();
   /* The ring's share goes with the fade; the device's can only be
    * played down. At most one buffer of it. */
   if (     ramped
         && audio_st->buffer_size
         && audio_st->src_ratio_orig > 0.0)
      retro_atomic_store_release_int(&audio_st->ff_drain_frames,
            (int)((double)audio_st->buffer_size
               / audio_driver_dev_frame_bytes(audio_st)
               / audio_st->src_ratio_orig));
   audio_driver_jump_fade_end(ramped);
}

/* On the thread that writes the device - the consumer, or inline under
 * the claim: whether to drop this batch because the device still holds
 * fast-forward's queue. Dropped until the device is down to rate
 * control's setpoint, in the silence the fade left, which the resume
 * must not then refill. */
static bool audio_driver_ff_drain(audio_driver_state_t *audio_st,
      size_t frames)
{
   const audio_driver_t *audio = audio_st->current_audio;
   int budget = retro_atomic_load_acquire_int(&audio_st->ff_drain_frames);
   if (!budget)
      return false;
   audio_st->resume_topup_pending = false;
   if (     (size_t)budget > frames
         && audio
         && audio->write_avail
         && audio_st->context_audio_data
         && audio->write_avail(audio_st->context_audio_data)
            < audio_st->buffer_size / 2)
   {
      retro_atomic_store_release_int(&audio_st->ff_drain_frames,
            budget - (int)frames);
      return true;
   }
   retro_atomic_store_release_int(&audio_st->ff_drain_frames, 0);
   return false;
}

/* Takes the resume ramp owed, if one is: armed on the main thread,
 * taken on the thread that submits, by fetch-and with zero (exchange is
 * not on every retro_atomic.h backend). */
static INLINE bool audio_driver_fade_take(audio_driver_state_t *audio_st)
{
   return retro_atomic_load_acquire_int(&audio_st->fade_in_pending)
      && retro_atomic_fetch_and_int(&audio_st->fade_in_pending, 0);
}

/* Arms the resume ramp owed since the last resume. Under the state lock,
 * on the flush that carries the core's first audio. */
static void audio_driver_arm_resume(audio_driver_state_t *audio_st)
{
   if (audio_driver_fade_take(audio_st))
      audio_st->fade_in_frames  = AUDIO_PAUSE_TAIL_FRAMES;
}

/* The wrapper's park while a callback core owns audio; main thread
 * only, set, cleared and notified - see audio_driver.h. */
static retro_eventcount_t *audio_driver_cb_park;

void audio_driver_callback_park_set(retro_eventcount_t *park)
{
   audio_driver_cb_park = park;
}

void audio_driver_callback_park_clear(retro_eventcount_t *park)
{
   if (audio_driver_cb_park == park)
      audio_driver_cb_park = NULL;
}

/* A resume, or a snapshot that stopped saying paused: the callback
 * loop is parked on the guard, waiting for this. */
static void audio_driver_callback_park_notify(void)
{
#ifdef HAVE_THREADS
   if (audio_driver_cb_park)
      retro_eventcount_notify(audio_driver_cb_park);
#endif
}

/* The guard on a paused callback core's park: the resume notifies, so
 * this only bounds a wait whose notify never came. */
#define AUDIO_CALLBACK_PAUSED_WAIT_US 250000

/* Whether the callback core is paused, as audio_driver_callback()
 * decides it: the silenced word, current when the snapshot is not, or
 * the snapshot's pause. */
static INLINE bool audio_driver_callback_paused(int snap)
{
   return audio_driver_core_silenced()
      || (snap & AUDIO_SNAP_PAUSED)
      || (   (snap & AUDIO_SNAP_MENU_PAUSES)
          && (snap & AUDIO_SNAP_MENU_ALIVE)
          && (snap & AUDIO_SNAP_ALLOW_PAUSE));
}

int64_t audio_driver_callback_idle_us(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   int     snap = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
   size_t  fb;
   int64_t us;
   if (audio_driver_callback_paused(snap))
      return AUDIO_CALLBACK_PAUSED_WAIT_US;
   /* A quarter of the device's buffer: the chunk a pull device takes
    * at a time, so the core is asked again when the device would ask.
    * A millisecond at the least, as the flat interval was, and never
    * past 20 ms, so a large buffer does not make a core that has just
    * produced nothing wait long for its next turn. */
   fb = audio_driver_dev_frame_bytes(audio_st);
   if (!audio_st->buffer_size || !fb || !audio_st->out_rate)
      return 1000;
   us = (int64_t)(audio_st->buffer_size / fb / 4) * 1000000
      / (int64_t)audio_st->out_rate;
   if (us < 1000)
      return 1000;
   return us > 20000 ? 20000 : us;
}

void audio_driver_pipeline_wake(void)
{
#ifdef HAVE_THREADS
   audio_driver_state_t *audio_st = &audio_driver_st;
   if (!audio_st->pipe_park_ready)
      return;
   /* Sticky first, then the generation, then the notify: a consumer
    * woken by it re-reads both and must not find the new generation
    * beside a wake that has not been raised yet. */
   retro_atomic_store_release_int(&audio_st->pipe_wake, 1);
   retro_atomic_fetch_add_int(&audio_st->pipe_data_gen, 1);
   retro_eventcount_notify(&audio_st->pipe_data);
   /* Outside the lock, because the space channel does not take one.
    * A stop or a reinit is not a pass, so the stall is left as it was:
    * whether the device drains again is for a pass to say. */
   audio_driver_pipeline_pass_done(audio_st, false);
#endif
}

void audio_driver_set_nonblock_state(bool nonblock)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   if (nonblock)
      AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_NONBLOCK);
   else
      AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_NONBLOCK);
   if (     audio_st->current_audio
         && audio_st->current_audio->set_nonblock_state
         && audio_st->context_audio_data)
      audio_st->current_audio->set_nonblock_state(
            audio_st->context_audio_data, nonblock);
}

#ifdef HAVE_THREADS
/* The most one consumer pass may put into the device, in device bytes.
 * A quarter of the buffer, which on a driver that sets its own IO
 * period from the buffer - CoreAudio takes a quarter - is one period.
 *
 * It was a half. The consequence of the fraction is not the size of the
 * write, it is where the device's fill sits: the pass waits for room
 * for a whole chunk before it takes one, so the fill runs between the
 * buffer less a chunk and the buffer, and the chunk is therefore the
 * margin the consumer thread is given to wake up and finish. Half left
 * half the buffer - 4 ms at an 8 ms setting - to absorb a late wake,
 * 250 times a second. The inline path has no such band: its write
 * blocks inside the driver and holds the device near full, which is the
 * whole of the buffer as margin, and is why the inline path is clean on
 * hardware where the threaded one is not.
 *
 * A quarter raises the floor from half the buffer to three quarters of
 * it and makes each pass one device period, at the cost of twice as
 * many passes - the same rate the device's own callback already runs
 * at. */
static size_t audio_driver_pipe_chunk_bytes(audio_driver_state_t *audio_st)
{
   return audio_st->buffer_size / 4;
}

/* What the pipe ring is to hold on purpose, in core frames. With a
 * blocking writer no margin beyond the publish in flight: the device's
 * buffer is the margin and the writer waits on it. With a non-blocking
 * writer a late frame is dropped, not waited for, so the pipe holds
 * another buffer's worth ahead of the device - the setting's worth of
 * margin against a core that delivers late, at the setting's worth of
 * latency on top of the device's - within what the ring can hold with
 * a publish in flight.
 *
 * The one-publish floor below applies to both. It used to be reached
 * only by the non-blocking side, the blocking one returning zero here
 * before it: a pipe that is to hold nothing. It cannot hold nothing.
 * The core publishes a frame's worth at once and the consumer can only
 * move it at the device's pace, so a publish is in the pipe for most
 * of every frame whatever the writer does - and this number is rate
 * control's setpoint for the fill, which subtracts what the pipe holds
 * (see pipe_ctrl_avail). Against a setpoint of zero the pipe's own
 * contents read as overfill: several times the device buffer of it,
 * so the controller's free space clamped to zero and stayed there,
 * correcting downward at its full delta until the pipe drained. Empty,
 * it read as no error again, so the loop turned around - and at the
 * drained end of that cycle the consumer waits for data between
 * publishes, with only the device's own buffer behind it, which is
 * shorter than a video frame at the low latency settings. That is a
 * gap at the frame rate, and it is what the threaded pipeline was
 * doing on CoreAudio at 8 ms while the inline path was clean. */
/* How long the producer may wait for the consumer to complete a pass.
 * That pass is paced by the device draining the source the ring holds,
 * so the bound is the ring's own playing time at the speed it is being
 * pulled at - shorter in fast-forward, where the pull is faster and
 * where this wait is now reached at all. Flat, it was a second, and a
 * device that had stopped draining cost the frontend every bit of it
 * before the stall was latched. */
static retro_time_t audio_driver_pipe_wait_us(audio_driver_state_t *audio_st)
{
   double us, mult = 1.0;
   size_t frames;
   if (!audio_st->pipe_frame_bytes || !(audio_st->input > 0.0f))
      return AUDIO_PIPE_WAIT_MAX_US;
   if (retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
         & AUDIO_SNAP_FASTMOTION)
   {
      mult = (double)retro_atomic_load_acquire_int(&audio_st->pipe_ff_mult_q16)
         / 65536.0;
      if (!(mult > 0.0) || mult > 1.0)
         mult = 1.0;
   }
   frames = audio_st->pipe_ring.capacity / audio_st->pipe_frame_bytes;
   us     = (double)frames * mult * AUDIO_PIPE_WAIT_FILLS * 1000000.0
      / (double)audio_st->input;
   if (us < AUDIO_PIPE_WAIT_MIN_US)
      return AUDIO_PIPE_WAIT_MIN_US;
   if (us > AUDIO_PIPE_WAIT_MAX_US)
      return AUDIO_PIPE_WAIT_MAX_US;
   return (retro_time_t)us;
}

/* What the threaded pipe and the device keep between them just after
 * a publish where nothing regulates the fill - no rate control - and
 * audio_pipeline_fill_cap is on: the latency setting's worth, as the
 * frame-synchronous path keeps in the device's buffer, so the threaded
 * pipeline never holds more than that path does at the same setting.
 *
 * Never over two publishes, which is what the pipe kept whatever the
 * setting said: one that is played out by the next, and one for a
 * frame up to a frame late. And never under a publish and a quarter:
 * the publish arrives whole, and with nothing past it a frame late by
 * any amount is silence. Between the two the setting decides how late
 * a frame may be, as it does on the frame-synchronous path. In core
 * frames. */
static size_t audio_driver_pipe_keep_frames(audio_driver_state_t *audio_st)
{
   size_t pass = audio_st->pipe_pass_frames;
   size_t keep = (size_t)((double)audio_st->input
         * (double)audio_st->pipe_latency / 1000.0);
   /* A setting under a publish is not one about this: it sizes the
    * device's buffer, which is counted inside whatever is kept, and
    * the frame-synchronous path cannot run there at all */
   if (keep < pass || keep > 2 * pass)
      return 2 * pass;
   if (keep < pass + pass / 4)
      keep = pass + pass / 4;
   return keep;
}

static size_t audio_driver_pipe_target_frames(audio_driver_state_t *audio_st)
{
   size_t frame_bytes, target, ring_max;
   int snap = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
   if (!audio_st->buffer_size)
      return 0;
   /* A non-blocking writer's pipe holds a device buffer ahead of the
    * device, as cushion against a late core; audio_pipeline_fill_cap
    * gives that up for the publish floors below, as Audio Sync has. */
   if (snap & (AUDIO_SNAP_SYNC | AUDIO_SNAP_PIPE_CAP))
      target      = 0;
   else
   {
      frame_bytes = audio_driver_dev_frame_bytes(audio_st);
      target      = (size_t)((double)audio_st->buffer_size / frame_bytes
            / audio_st->src_ratio_orig);
   }
   /* Never under one publish: the core delivers a frame at a time, and
    * a pipe holding less than that between publishes is a device that
    * runs dry between them whatever its own buffer holds.
    *
    * And where nothing regulates the fill - no rate control - one
    * publish is no margin at all: the pipe holds a frame just after
    * the core hands one over and nothing just before the next, so a
    * frame late by any amount reaches the device as silence.  Two
    * publishes there, so a frame's worth is held at the worst phase,
    * which is what a late frame costs. */
   if (target < audio_st->pipe_pass_frames)
      target = audio_st->pipe_pass_frames;
   if (!(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_CONTROL))
   {
      /* With the fill cap, as much of the two as the latency setting
       * asks for (audio_driver_pipe_keep_frames()) */
      size_t keep = (snap & AUDIO_SNAP_PIPE_CAP)
         ? audio_driver_pipe_keep_frames(audio_st)
         : 2 * audio_st->pipe_pass_frames;
      if (target < keep)
         target = keep;
      /* What underruns have shown this core needs on top */
      target   += (size_t)retro_atomic_load_acquire_int(
            &audio_st->pipe_late_slack_passes) * audio_st->pipe_pass_frames;
   }
   /* Within the ring less two publishes: one arriving, one of swing
    * in the fill between the core's publish and the consumer's pass. */
   ring_max    = audio_st->pipe_ring.capacity / audio_st->pipe_frame_bytes;
   if (ring_max > 2 * audio_st->pipe_pass_frames)
      ring_max -= 2 * audio_st->pipe_pass_frames;
   else
      ring_max  = 0;
   return target < ring_max ? target : ring_max;
}

/* How far the producer may fill the pipe, in frames, where it is to
 * stop short of a full ring; zero where it is not.
 *
 * With Audio Sync on and nothing else pacing the core - no vsync, or a
 * display that does not hold it - the core runs a frame, publishes,
 * and is held only when the ring has no room left. So the ring sits
 * full, and every sample published waits behind all of it: the whole
 * ring of latency on top of the device's buffer, where a core paced by
 * the display keeps the pipe near its target. Holding the core once
 * the pipe holds what the consumer moves in a pass puts the queue where
 * a blocking inline write leaves it: the device's buffer and a chunk.
 *
 * Only with Audio Sync, where the producer blocks at all, and with
 * audio_pipeline_fill_cap, on by default; off, the core is held by a
 * full ring.
 *
 * A display-paced core never reaches the cap, but priming does: it
 * waits for the target and the device's buffer on top, and is held
 * under the cap (audio_driver_pipe_prime_frames()). Rate control keeps
 * the pipe near where it started, so there the cap trims the device's
 * worth that priming used to leave in the pipe for good.
 * samples/audio/pipeline_clocked measures both, with JITTER_US for a
 * late display-paced core. */
static size_t audio_driver_pipe_cap_frames(audio_driver_state_t *audio_st)
{
   size_t target;
   int snap = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
   if ((snap & (AUDIO_SNAP_SYNC | AUDIO_SNAP_PIPE_CAP))
         != (AUDIO_SNAP_SYNC | AUDIO_SNAP_PIPE_CAP))
      return 0;
   if (!(target = audio_driver_pipe_target_frames(audio_st)))
      return 0;
   /* Paced by the display as well, two publishes over the target:
    * the fill swings by a publish with the phase between the core's
    * publish and the consumer's pass, and at one publish over the target that swing
    * held a display-paced core for part of a pass now and then - time
    * the display pacing hold measures as the core's and reserves. Two
    * clear the swing, so only a core running ahead of the device is
    * held, as a full ring held it. */
   if (snap & AUDIO_SNAP_DISPLAY_PACED)
      return target + 2 * audio_st->pipe_pass_frames;
   /* Paced by audio alone, the device's buffer is the cushion, as it is
    * for an inline write that blocks until the frame is in it: the pipe
    * need only hold what the consumer moves in one pass, a chunk of the
    * device's buffer. The core is held through its publish a chunk at a
    * time and leaves it with that much queued past the device. */
   target = (size_t)((double)audio_driver_pipe_chunk_bytes(audio_st)
         / audio_driver_dev_frame_bytes(audio_st) / audio_st->src_ratio_orig);
   return target < 32 ? 32 : target;
}

/* The device ran dry. With rate control off, two publishes hold a
 * frame's worth at the pipe's low point, just before a publish - so a
 * core late by a whole refresh, a display-paced core that misses a
 * vblank and catches up on the next, empties it, and does so at every
 * miss: a frame that nearly fits misses at a steady beat, and the
 * silences come at regular intervals. Each such underrun adds a
 * publish to the target, up to AUDIO_PIPE_LATE_SLACK_MAX, so a core
 * that keeps time pays nothing and one that does not pays a frame or
 * two of latency instead of a hole at every miss. Kept until the
 * driver is started again.
 *
 * An underrun the clocks made is not that, and is not paid for so:
 * see sink_drift_q. Consumer thread. The estimate is the core's
 * thread's: it retakes the steering's reference fill when it sees the
 * cushion change, or the bias would bleed the new cushion back off. */
static void audio_driver_pipe_late_grow(audio_driver_state_t *audio_st)
{
   int slack;
   if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_CONTROL)
      return;
   retro_atomic_fetch_add_int(&audio_st->sink_drift_underruns, 1);
   /* The clocks, not a late core: the line through the fill was
    * falling or rising when it ran dry. The core's thread, which owns
    * the estimate, sets the bias from it at its next publish, and no
    * cushion is owed - the frames were not late. */
   {
      int q = retro_atomic_load_acquire_int(&audio_st->sink_drift_q);
      if (     q >=  (int)(AUDIO_SINK_DRIFT_MIN * 1e8)
            || q <= -(int)(AUDIO_SINK_DRIFT_MIN * 1e8))
      {
         retro_atomic_store_release_int(&audio_st->sink_drift_take, 1);
         return;
      }
   }
   slack = retro_atomic_load_acquire_int(&audio_st->pipe_late_slack_passes);
   if (slack >= AUDIO_PIPE_LATE_SLACK_MAX)
      return;
   /* The core's thread sees the change and draws the line again from
    * the new fill (audio_driver_sink_window()). */
   retro_atomic_store_release_int(&audio_st->pipe_late_slack_passes, slack + 1);
}

/* What priming fills the pipe to: the target and the device's buffer
 * on top, since the device starts empty and the pipe is to hold a
 * buffer's worth ahead of it.  The same figure is the line above which
 * audio is late after an underrun: trimming to the target alone threw
 * the device's share away on the first pass after every prime, and the
 * pipe then ran a device buffer short of what it had just been filled
 * to.  Zero when there is no target. */
static size_t audio_driver_pipe_prime_frames(audio_driver_state_t *audio_st)
{
   size_t target = audio_driver_pipe_target_frames(audio_st);
   size_t frame_bytes, device, room, limit;
   if (!target)
      return 0;
   frame_bytes = audio_driver_dev_frame_bytes(audio_st);
   device      = (size_t)((double)audio_st->buffer_size / frame_bytes
         / audio_st->src_ratio_orig);
   room        = audio_st->pipe_ring.capacity / audio_st->pipe_frame_bytes;
   limit       = room > audio_st->pipe_pass_frames
      ? room - audio_st->pipe_pass_frames : 1;
   /* Never past where the producer stops: the device's buffer is not
    * waited for in the pipe when the pipe is not let hold it, and a
    * priming wait for more than the cap allows would never end. The
    * device fills from the pipe in its first passes instead; with the
    * cap on, the core is paced by the device and keeps up. */
   {
      size_t cap = audio_driver_pipe_cap_frames(audio_st);
      if (cap && cap < limit)
         limit = cap;
   }
   /* With the fill cap, what rate control holds it to just after a
    * publish: half the device's buffer, or a publish where that is
    * less, and the publish on top. Primed to the setpoint alone, the
    * device started on one publish and held next to nothing at each of
    * the next for a second and more, while the controller climbed at
    * its half percent; any deeper, it takes as long to bleed off. */
   if (     retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
         & AUDIO_SNAP_PIPE_CAP)
   {
      /* The target already includes the capped initial fill and any
       * extra publishes earned on underruns. Recomputing the initial
       * fill here would trim away that cushion on the next catch-up. */
      if (!(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_CONTROL))
         return target > limit ? limit : target;
      target = device / 2;
      if (target < audio_st->pipe_pass_frames)
         target = audio_st->pipe_pass_frames;
      target += audio_st->pipe_pass_frames;
      return target > limit ? limit : target;
   }
   target     += device;
   return target > limit ? limit : target;
}

/* What priming waits for in the pipe, and in @pad what it then puts
 * ahead of that in the device as silence.
 *
 * The core publishes a frame at a time, so a wait for a publish and a
 * part ends with two in the pipe: what priming leaves is whole
 * publishes, whatever was asked. Where the figure is the latency
 * setting's (audio_driver_pipe_keep_frames()) the part is the point of
 * it, so the wait is for the whole publishes alone and the part goes
 * to the device as silence in front of them: the audio plays that much
 * later, which is all a cushion is, and the device starts that far from
 * empty. Before the first sample or in the silence of an underrun, so
 * nothing is heard of it. Consumer thread. */
static size_t audio_driver_pipe_prime_wait_frames(
      audio_driver_state_t *audio_st, size_t *pad)
{
   size_t prime = audio_driver_pipe_prime_frames(audio_st);
   size_t pass  = audio_st->pipe_pass_frames;
   *pad         = 0;
   if (     prime > pass && pass && (prime % pass)
         && !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_CONTROL)
         && (retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
            & AUDIO_SNAP_PIPE_CAP))
   {
      *pad   = prime % pass;
      prime -= *pad;
   }
   return prime;
}

/* The silence audio_driver_pipe_prime_wait_frames() leaves to the
 * device: @frames of the core's, as much of it as the device has room
 * for. Zero bytes are silence in either sample format. */
static void audio_driver_pipe_prime_pad(audio_driver_state_t *audio_st,
      size_t frames)
{
   static const float pad_zeros[1024 * 2] = {0};
   const audio_driver_t *audio = audio_st->current_audio;
   size_t frame_bytes, bytes, room;
   if (     !frames || !audio || !audio->write || !audio->write_avail
         || !audio_st->context_audio_data || !audio_st->buffer_size)
      return;
   frame_bytes = audio_driver_dev_frame_bytes(audio_st);
   if (!frame_bytes)
      return;
   bytes = (size_t)((double)frames * audio_st->src_ratio_orig) * frame_bytes;
   room  = audio->write_avail(audio_st->context_audio_data);
   room -= room % frame_bytes;
   if (bytes > room)
      bytes = room;
   while (bytes)
   {
      size_t n = bytes < sizeof(pad_zeros) ? bytes : sizeof(pad_zeros);
      n       -= n % frame_bytes;
      if (!n || audio->write(audio_st->context_audio_data, pad_zeros, n) <= 0)
         break;
      bytes   -= n;
   }
}

/* What the pipe holds of a stalled core's catch-up. After an underrun
 * the core delivers the frames it missed a frame at a time, a
 * millisecond or two apart, and the pass that saw the silence may have
 * woken on the first: the rest land after its discard, and kept they
 * play late for good, rate control pinned against the backlog. So for
 * a publish's time after the underrun, what the pipe and the device
 * hold together past the prime and a publish is late too: no more is
 * held just after an on-time publish. The device is counted: the
 * pass after a prime writes its share straight into the emptied device,
 * and the pipe alone then reads under the line with the catch-up still
 * to come. Consumer thread. */
static size_t audio_driver_pipe_late_excess(audio_driver_state_t *audio_st,
      size_t held)
{
   const audio_driver_t *audio = audio_st->current_audio;
   size_t prime, device = 0;
   if (!audio_st->pipe_late_until)
      return 0;
   if (cpu_features_get_time_usec() >= audio_st->pipe_late_until)
   {
      audio_st->pipe_late_until = 0;
      return 0;
   }
   prime = audio_driver_pipe_prime_frames(audio_st);
   if (audio->write_avail && audio_st->buffer_size)
   {
      size_t room = audio->write_avail(audio_st->context_audio_data);
      if (room < audio_st->buffer_size)
         device = (size_t)((double)(audio_st->buffer_size - room)
               / audio_driver_dev_frame_bytes(audio_st)
               / audio_st->src_ratio_orig);
   }
   /* and the publish on top: a core on time has just added one */
   prime += audio_st->pipe_pass_frames;
   return held + device > prime ? held + device - prime : 0;
}

/* Opens that window at an underrun: a publish's time. */
static void audio_driver_pipe_late_open(audio_driver_state_t *audio_st)
{
   retro_time_t span = 0;
   if (audio_st->input > 0.0f)
      span = (retro_time_t)((double)audio_st->pipe_pass_frames
            * 1000000.0 / (double)audio_st->input);
   audio_st->pipe_late_until = cpu_features_get_time_usec() + span + 1;
}
#endif

/* The threaded pipe's; samples/audio/extra_capacity drives it on its
 * own, without threads, through AUDIO_DRIVER_PIPE_TEST */
#if defined(HAVE_THREADS) || defined(AUDIO_DRIVER_PIPE_TEST)
/* Input and output do not overlap. Convert only the two populated slots. */
#ifdef AUDIO_HAVE_NEON
static AUDIO_NEON_TARGET void audio_driver_widen_stereo_neon(float *dst,
      const int16_t *src, size_t frames, unsigned channels)
{
   for (; frames >= 2; frames -= 2, src += 4, dst += 2 * channels)
   {
      float32x4_t pairs = vcvtq_n_f32_s32(vmovl_s16(vld1_s16(src)), 15);
      vst1_f32(dst, vget_low_f32(pairs));
      vst1_f32(dst + channels, vget_high_f32(pairs));
   }
}
#endif

static AUDIO_SIMD_BASE INLINE void audio_driver_pipe_widen_stereo_block(void *output, const void *input,
      size_t frames, unsigned channels, bool input_float, bool output_float)
{
   size_t f;
   size_t sample = output_float ? sizeof(float) : sizeof(int16_t);
   if (channels == AUDIO_PIPE_CANON_CHANNELS && input_float == output_float &&
         audio_driver_pipe_widen_prefix(output, input, frames, 2,
               AUDIO_LAYOUT_STEREO, input_float))
      return;
   memset(output, 0, frames * channels * sample);
   if (input_float == output_float)
   {
      for (f = 0; f < frames; f++)
         memcpy((uint8_t*)output + f * channels * sample,
               (const uint8_t*)input + f * 2 * sample, 2 * sample);
   }
   else if (output_float)
   {
      float *dst = (float*)output;
      const int16_t *src = (const int16_t*)input;
#ifdef __SSE2__
      if (audio_upmix_simd_enabled && channels == AUDIO_PIPE_CANON_CHANNELS)
      {
         const __m128 scale = _mm_set1_ps(1.0f / 2147483648.0f);
         /* Shift signed PCM into the high half of each lane. */
         for (; frames >= 4; frames -= 4, src += 8, dst += 4 * AUDIO_PIPE_CANON_CHANNELS)
         {
            __m128i pcm = _mm_loadu_si128((const __m128i*)src);
            __m128 lo = _mm_mul_ps(scale, _mm_cvtepi32_ps(
                     _mm_unpacklo_epi16(_mm_setzero_si128(), pcm)));
            __m128 hi = _mm_mul_ps(scale, _mm_cvtepi32_ps(
                     _mm_unpackhi_epi16(_mm_setzero_si128(), pcm)));
            _mm_storel_epi64((__m128i*)dst, _mm_castps_si128(lo));
            _mm_storeh_pi((__m64*)(dst + AUDIO_PIPE_CANON_CHANNELS), lo);
            _mm_storel_epi64((__m128i*)(dst + 2 * AUDIO_PIPE_CANON_CHANNELS), _mm_castps_si128(hi));
            _mm_storeh_pi((__m64*)(dst + 3 * AUDIO_PIPE_CANON_CHANNELS), hi);
         }
      }
#elif defined(AUDIO_HAVE_NEON)
      if (audio_upmix_simd_enabled)
      {
         audio_driver_widen_stereo_neon(dst, src, frames, channels);
         f = frames & ~(size_t)1;
         dst += f * channels;
         src += f * 2;
         frames -= f;
      }
#endif
      for (f = 0; f < frames; f++)
      {
         dst[f * channels]     = src[2 * f] * (1.0f / 32768.0f);
         dst[f * channels + 1] = src[2 * f + 1] * (1.0f / 32768.0f);
      }
   }
   else
   {
      int16_t *dst = (int16_t*)output;
      const float *src = (const float*)input;
      for (f = 0; f < frames; f++)
      {
         dst[f * channels]     = (int16_t)audio_float_to_s16_sat(src[2 * f]);
         dst[f * channels + 1] = (int16_t)audio_float_to_s16_sat(src[2 * f + 1]);
      }
   }
}

static AUDIO_SIMD_BASE INLINE void audio_driver_pipe_widen_stereo(void *output, const void *input,
      size_t frames, unsigned channels, bool input_float, bool output_float)
{
   /* Clear and convert 11 KiB at a time so the front pairs are
    * written while the cleared output is still in cache. */
   enum { block_frames = 256 };
   if (!input_float && output_float && channels == AUDIO_PIPE_CANON_CHANNELS)
      while (frames > block_frames)
      {
         audio_driver_pipe_widen_stereo_block(output, input, block_frames,
               AUDIO_PIPE_CANON_CHANNELS, false, true);
         output = (float*)output + block_frames * AUDIO_PIPE_CANON_CHANNELS;
         input  = (const int16_t*)input + block_frames * 2;
         frames -= block_frames;
      }
   audio_driver_pipe_widen_stereo_block(output, input, frames, channels, input_float, output_float);
}
#endif

/**
 * audio_driver_submit:
 *
 * Producer-side entry for one block of int16 stereo core audio. With
 * the threaded pipeline it publishes the block into pipe_ring for the
 * audio thread; otherwise it runs the pipeline inline, exactly as
 * before. When the ring is full the producer waits unless the driver
 * is in its non-blocking state (audio_sync off, or a fast-forward the
 * consumer does not pull at a limited speed), in
 * which case the remainder is dropped - the same choice a full device
 * buffer forces on a non-blocking write. This is the only place the
 * main thread ever waits on audio, and it waits on the device draining,
 * not on a lock.
 **/
static void audio_driver_submit_width(audio_driver_state_t *audio_st,
      float slowmotion_ratio, const void *data, size_t samples, bool is_float,
      bool is_slowmotion, bool is_fastforward, bool from_core,
      unsigned canon_width);
static void audio_driver_sample_accum_flush(audio_driver_state_t *audio_st);

/* A publish of stereo frames, samples = frames * 2, from the classic
 * entries and the accumulator. from_core says the audio is the core's
 * own rather than the menu's filler; see audio_driver_arm_resume(). */
static void audio_driver_submit(audio_driver_state_t *audio_st,
      float slowmotion_ratio, const void *data, size_t samples, bool is_float,
      bool is_slowmotion, bool is_fastforward, bool from_core)
{
   if (audio_st->pipe_channels > 2)
      audio_st->pipe_layout = AUDIO_LAYOUT_STEREO;
   audio_driver_submit_width(audio_st, slowmotion_ratio, data, samples, is_float,
         is_slowmotion, is_fastforward, from_core, 2);
}

#ifdef HAVE_THREADS
/* layout == 0 means already canonical. No input/output alias is permitted. */
static AUDIO_SIMD_BASE void audio_driver_pipe_map(void *dst, const void *src, size_t frames,
      unsigned channels, unsigned pc, unsigned layout, const unsigned *slots,
      bool input_float, bool output_float)
{
   size_t f;
   unsigned c;
   size_t sample = output_float ? sizeof(float) : sizeof(int16_t);
   if (!layout)
   {
      if (input_float == output_float)
         memcpy(dst, src, frames * channels * sample);
      else if (input_float)
         convert_float_to_s16((int16_t*)dst, (const float*)src, frames * channels);
      else
         convert_s16_to_float((float*)dst, (const int16_t*)src, frames * channels, 1.0f);
      return;
   }
   if (channels == 2 && layout == AUDIO_LAYOUT_STEREO)
   {
      audio_driver_pipe_widen_stereo(dst, src, frames, pc, input_float, output_float);
      return;
   }
#if defined(__SSE2__) || defined(AUDIO_HAVE_NEON)
   if (pc == AUDIO_PIPE_CANON_CHANNELS && !input_float && output_float &&
         audio_upmix_widen_canonical((float*)dst, (const int16_t*)src,
               frames, channels, layout))
      return;
#endif
   if (pc == AUDIO_PIPE_CANON_CHANNELS && input_float == output_float &&
         audio_driver_pipe_widen_prefix(dst,
            src, frames, channels, layout, input_float))
      return;
   memset(dst, 0, frames * pc * sample);
   for (f = 0; f < frames; f++)
      for (c = 0; c < channels; c++)
      {
         size_t in = f * channels + c, out = f * pc + slots[c];
         if (output_float)
            ((float*)dst)[out] = input_float ? ((const float*)src)[in]
               : ((const int16_t*)src)[in] * (1.0f / 32768.0f);
         else if (input_float)
            ((int16_t*)dst)[out] = (int16_t)audio_float_to_s16_sat(((const float*)src)[in]);
         else
            ((int16_t*)dst)[out] = ((const int16_t*)src)[in];
      }
}

/* Narrow into the reservation's packed prefix. Both the frames and
 * the ascending speaker slots expand toward higher addresses, so
 * filling them from the end preserves every unread packed sample. */
static AUDIO_SIMD_BASE void audio_driver_pipe_narrow_mapped(int16_t *dst, const float *src,
      size_t frames, unsigned channels, unsigned pc, unsigned layout,
      const unsigned *slots)
{
#if defined(__SSE2__) || defined(AUDIO_HAVE_NEON)
   if (pc == AUDIO_PIPE_CANON_CHANNELS &&
         audio_upmix_narrow_canonical(dst, src, frames, channels, layout))
      return;
#endif
   /* For up to three occupied slots, map directly as for a split ring
    * frame. Wider layouts benefit from the bulk converter below. */
   if (channels <= 3 && pc == AUDIO_PIPE_CANON_CHANNELS && layout)
   {
      audio_driver_pipe_map(dst, src, frames, channels, pc, layout, slots,
            true, false);
      return;
   }
   convert_float_to_s16(dst, src, frames * channels);
   while (frames)
   {
      unsigned c = channels;
      unsigned slot = pc;
      const int16_t *packed;
      int16_t *out;
      frames--;
      packed = dst + frames * channels;
      out    = dst + frames * pc;
      while (slot)
      {
         slot--;
         if (c && slot == slots[c - 1])
            out[slot] = packed[--c];
         else
            out[slot] = 0;
      }
   }
}

static size_t audio_driver_pipe_write_mapped(audio_driver_state_t *audio_st,
      const void *data, size_t frames, unsigned channels, unsigned layout,
      const unsigned *slots, bool floating)
{
   const unsigned pc = audio_st->pipe_channels ? audio_st->pipe_channels : 2;
   const size_t fb = audio_st->pipe_frame_bytes;
   const size_t input_fb = channels * (floating ? sizeof(float) : sizeof(int16_t));
   size_t done = 0;
   while (done < frames)
   {
      void *dst;
      size_t span = retro_spsc_write_begin(&audio_st->pipe_ring, &dst);
      size_t n = span / fb;
      const uint8_t *src = (const uint8_t*)data + done * input_fb;
      if (n > frames - done) n = frames - done;
      if (n && !((uintptr_t)dst % (audio_st->pipe_float ? sizeof(float) : sizeof(int16_t))))
      {
         if (layout && floating && !audio_st->pipe_float)
            audio_driver_pipe_narrow_mapped((int16_t*)dst, (const float*)src,
                  n, channels, pc, layout, slots);
         else
            audio_driver_pipe_map(dst, src, n, channels, pc, layout, slots,
                  floating, audio_st->pipe_float);
         retro_spsc_write_end(&audio_st->pipe_ring, n * fb);
      }
      else
      {
         union { float f[AUDIO_PIPE_CANON_CHANNELS]; int16_t i[AUDIO_PIPE_CANON_CHANNELS]; } frame;
         retro_spsc_write_end(&audio_st->pipe_ring, 0);
         /* A packed prefix needs no staging at wrap. Publish the
          * source and silent suffix together, or neither if full. */
         if (floating == audio_st->pipe_float && pc == AUDIO_PIPE_CANON_CHANNELS &&
               channels <= pc && layout == (1u << channels) - 1u)
         {
            static const uint8_t silence[AUDIO_PIPE_CANON_CHANNELS * sizeof(float)] = {0};
            if (!retro_spsc_write_pair(&audio_st->pipe_ring, src, input_fb,
                     silence, fb - input_fb))
               break;
            done++;
            continue;
         }
         if (retro_spsc_write_avail(&audio_st->pipe_ring) < fb) break;
         /* A physical wrap can split a logical frame. Publish it atomically
          * through the frame writer; never expose a partial frame. */
         audio_driver_pipe_map(&frame, src, 1, channels, pc, layout, slots,
               floating, audio_st->pipe_float);
         n = retro_spsc_write_frames(&audio_st->pipe_ring, &frame, 1, fb);
         if (!n) break;
      }
      done += n;
   }
   return done * fb;
}

/* Fold directly into the front slots of each reserved frame. */
static size_t audio_driver_pipe_write_folded(audio_driver_state_t *audio_st,
      const void *data, size_t frames, unsigned channels, unsigned layout,
      bool floating)
{
   const unsigned pc     = audio_st->pipe_channels ? audio_st->pipe_channels : 2;
   const size_t fb       = audio_st->pipe_frame_bytes;
   const size_t input_fb = channels * (floating ? sizeof(float) : sizeof(int16_t));
   size_t done           = 0;
   while (done < frames)
   {
      union {
         float f[AUDIO_PIPE_CANON_CHANNELS];
         int16_t i[AUDIO_PIPE_CANON_CHANNELS];
      } frame;
      void *dst;
      size_t span = retro_spsc_write_begin(&audio_st->pipe_ring, &dst);
      size_t n = span / fb;
      bool contiguous = n && !((uintptr_t)dst %
            (audio_st->pipe_float ? sizeof(float) : sizeof(int16_t)));
      const uint8_t *src = (const uint8_t*)data + done * input_fb;

      if (!contiguous)
      {
         /* A split or unaligned frame must be published as a whole. */
         retro_spsc_write_end(&audio_st->pipe_ring, 0);
         if (retro_spsc_write_avail(&audio_st->pipe_ring) < fb)
            break;
         dst = &frame;
         n = 1;
      }
      else if (n > frames - done)
         n = frames - done;

      if (pc > 2)
         audio_downmix_wide(dst, audio_st->pipe_float, src, floating,
               n, layout, channels, pc);
      else if (floating == audio_st->pipe_float)
      {
         if (floating)
            audio_downmix_f32((float*)dst, (const float*)src, n, layout, channels);
         else
            audio_downmix_s16((int16_t*)dst, (const int16_t*)src, n, layout, channels);
      }
      else if (!floating)
         audio_downmix_s16_to_float((float*)dst, (const int16_t*)src,
               n, layout, channels, 1.0f);
      else
         audio_downmix_f32_to_s16((int16_t*)dst, (const float*)src,
               n, layout, channels);
      if (contiguous)
         retro_spsc_write_end(&audio_st->pipe_ring, n * fb);
      else if (!retro_spsc_write_frames(&audio_st->pipe_ring, dst, 1, fb))
         break;
      done += n;
   }
   return done * fb;
}

/* Publishes bytes already in the ring at p, the span lent to the frame's
 * single samples. Returns the bytes published. */
static size_t audio_driver_pipe_commit_lent(audio_driver_state_t *audio_st,
      const uint8_t *p, size_t bytes)
{
   void *dst;
   if (     !retro_spsc_write_reserve(&audio_st->pipe_ring, &dst, bytes)
         || dst != (const void*)p)
      return 0;
   retro_spsc_write_end(&audio_st->pipe_ring, bytes);
   return bytes;
}
#endif

/* Publish native frames. A packed width smaller than the wide ring maps
 * the producer layout into canonical slots; stereo always uses FL/FR. */
static void audio_driver_submit_width(audio_driver_state_t *audio_st,
      float slowmotion_ratio, const void *data, size_t samples, bool is_float,
      bool is_slowmotion, bool is_fastforward, bool from_core,
      unsigned canon_width)
{
#ifdef HAVE_THREADS
   if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_PIPELINE_THREADED)
   {
      const uint8_t *p = (const uint8_t*)data;
      const unsigned pc = audio_st->pipe_channels ? audio_st->pipe_channels : 2;
      size_t frames    = samples / canon_width;
      size_t len       = frames * audio_st->pipe_frame_bytes;
      size_t input_fb  = canon_width * (is_float ? sizeof(float) : sizeof(int16_t));
      unsigned slots[AUDIO_PIPE_CANON_CHANNELS], bit, count = 0;
      unsigned source_layout = canon_width != pc && pc > 2
            && !audio_st->pipe_fold_layout ? audio_st->pipe_layout : 0;
      size_t cap_bytes = 0;
      bool mapped, lent;
      /* The frame's lent samples go first; the ring is theirs until then. */
      if (audio_st->sample_lent && data != (const void*)audio_st->sample_out)
         audio_driver_sample_accum_flush(audio_st);
      lent = audio_st->sample_lent;
      /* The consumer has a rate or a format change to install: the
       * ring, the slice, the ratio and the format are its until it has. */
      if (        retro_atomic_load_relaxed_int(&audio_st->pipe_rate_seq)
               != retro_atomic_load_acquire_int(&audio_st->pipe_rate_seen)
            ||    retro_atomic_load_relaxed_int(&audio_st->pipe_format_seq)
               != retro_atomic_load_acquire_int(&audio_st->pipe_format_seen))
         return;
      if (source_layout)
      {
         for (bit = 0; bit < pc; bit++)
            if (source_layout & (1u << bit)) slots[count++] = bit;
         if (count != canon_width) return;
         audio_st->pipe_layout = source_layout;
      }
      mapped = source_layout || is_float != audio_st->pipe_float;

      /* Rate control's fill, before this frame goes in; see
       * pipe_ctrl_avail. */
      if (     (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_CONTROL)
            && audio_st->current_audio->write_avail
            && audio_st->context_audio_data
            && audio_st->buffer_size
            && retro_atomic_load_relaxed_int(&audio_st->pipe_first_publish)
            && retro_atomic_exchange_int(&audio_st->pipe_first_publish, 0))
      {
         /* the device's frame: the pipe's frames and the target are
          * put into the device's bytes, which write_avail() and
          * buffer_size are in - a 5.1 device's are three times a
          * stereo one's, and taken as stereo the target read as a
          * third of the buffer, an occupancy the fifo could never
          * reach: rate control pinned at its bound, "underrun 100%" */
         size_t frame_bytes = audio_driver_dev_frame_bytes(audio_st);
         double pipe_frames = (double)retro_spsc_read_avail(&audio_st->pipe_ring)
               / audio_st->pipe_frame_bytes;
         double pipe_bytes  = pipe_frames * audio_st->src_ratio_orig * frame_bytes;
         double target      = (double)audio_driver_pipe_target_frames(audio_st)
               * audio_st->src_ratio_orig * frame_bytes;
         /* Free space as the controller reads it: the device's, plus
          * enough that the band the consumer actually holds it in reads
          * as no error, plus the pipe target so the pipe holding that
          * much reads as none either, less what the pipe holds.
          *
          * That band is the buffer less a chunk up to the buffer, so
          * the free space averages half a chunk and the controller
          * wants half the buffer; the difference between the two is the
          * correction. It was written out as a quarter of the buffer,
          * which is that difference for a chunk of half the buffer and
          * for no other - a constant that silently depended on the cap
          * in a different function. Derived from the chunk instead, so
          * changing one moves the other. */
         double band = (double)audio_st->buffer_size / 2.0
               - (double)audio_driver_pipe_chunk_bytes(audio_st) / 2.0;
         double eff;
         /* audio_pipeline_fill_cap: the frame-synchronous path's
          * setpoint - the device and the pipe together half the buffer
          * before the publish, as the device alone is before an inline
          * write - but never under the publish itself, which the
          * device must be able to play out while the next is made. */
         if (     retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
               & AUDIO_SNAP_PIPE_CAP)
         {
            double publish = (double)audio_st->pipe_pass_frames
                  * audio_st->src_ratio_orig * frame_bytes;
            double half    = (double)audio_st->buffer_size / 2.0;
            band           = publish > half ? publish - half : 0.0;
            target         = 0.0;
         }
         eff = (double)audio_st->current_audio->write_avail(
                  audio_st->context_audio_data)
               + band + target - pipe_bytes;
         if (eff < 0.0)
            eff = 0.0;
         else if (eff > (double)audio_st->buffer_size)
            eff = (double)audio_st->buffer_size;
         retro_atomic_store_release_int(&audio_st->pipe_ctrl_avail, (int)eff);

      }
      /* Count before the ring write so dropped source still contributes.
       * Measure once at frame end, independently of publish granularity. */
      if (is_fastforward && audio_driver_ff_follows(audio_st,
               (retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
                & AUDIO_SNAP_FF_SPEEDUP) != 0))
      {
         /* The first frame of a hold publishes the seed, so the tempo
          * lands with this frame's source rather than a frame later.
          * Known from this thread's own state: the measurement is the
          * main thread's. */
         if (!audio_st->pipe_ff_held)
         {
            double ratio = audio_driver_snapshot_ffratio(audio_st);
            audio_st->pipe_ff_held = true;
            if (ratio > 1.0)
               retro_atomic_store_release_int(&audio_st->pipe_ff_mult_q16,
                     (int)(65536.0 / ratio));
         }
         retro_atomic_fetch_add_size(&audio_st->pipe_ff_frames, frames);
      }
      else
      {
         /* Out of the hold: the measurement is asked to start again. */
         audio_st->pipe_ff_held = false;
         audio_driver_ff_mult_invalidate(audio_st);
      }
      if (len && (audio_st->pipe_transport_follow & AUDIO_TRANSPORT_UPDATE)
            && !audio_driver_transport_update_runloop(audio_st))
         len = 0;
      /* Never publish samples without their preceding layout boundary. */
      if (pc > 2 && len && !audio_pipeline_layout_publish(&audio_st->pipe_layouts,
               retro_atomic_load_relaxed_size(&audio_st->pipe_ring.head),
               audio_st->pipe_layout))
         len = 0;

      /* The resume ramp belongs to the core's first audio, not to
       * whatever the consumer flushes next: mark where that starts. */
      if (from_core && audio_driver_fade_take(audio_st))
      {
         audio_driver_pipe_fade_publish(audio_st, true,
               retro_atomic_load_relaxed_size(&audio_st->pipe_ring.head));
      }

      /* Where the producer stops short of a full ring; see
       * audio_driver_pipe_cap_frames(). Only where it would wait at all:
       * a non-blocking producer drops at a full ring, and a held one is
       * what the cap is. */
      if (     len
            && !is_fastforward
            && !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK))
         cap_bytes = audio_driver_pipe_cap_frames(audio_st)
            * audio_st->pipe_frame_bytes;

      while (len)
      {
         int gen;
         size_t n, want = len;
         bool capped    = false;
         if (cap_bytes)
         {
            size_t held = retro_spsc_read_avail(&audio_st->pipe_ring);
            size_t room = held < cap_bytes ? cap_bytes - held : 0;
            room       -= room % audio_st->pipe_frame_bytes;
            if (want > room)
            {
               want   = room;
               capped = true;
            }
         }
         n = !want ? 0 : audio_st->pipe_fold_layout
            ? audio_driver_pipe_write_folded(audio_st, p,
                  want / audio_st->pipe_frame_bytes, canon_width,
                  audio_st->pipe_fold_layout, is_float)
            : mapped
            ? audio_driver_pipe_write_mapped(audio_st, p,
                  want / audio_st->pipe_frame_bytes, canon_width, source_layout, slots, is_float)
            : pc > 2 ? retro_spsc_write_frames(&audio_st->pipe_ring, p,
                  want / audio_st->pipe_frame_bytes, audio_st->pipe_frame_bytes)
                  * audio_st->pipe_frame_bytes
            : lent ? audio_driver_pipe_commit_lent(audio_st, p, want)
            : retro_spsc_write(&audio_st->pipe_ring, p, want);
         /* The sink estimate's source count: what entered the ring,
          * at the nominal ratio. Counted here, on the thread that
          * closes its windows, so a window holds whole publishes and
          * neither the ring nor what it refused is in the measure. */
         audio_driver_sink_count(audio_st, n / audio_st->pipe_frame_bytes, 0);
         p       += (n / audio_st->pipe_frame_bytes) * input_fb;
         len     -= n;
         if (!len)
            break;
         /* Only wait on a consumer that can make progress: the driver
          * is started, and blocking or, in fast-forward, pulling at the
          * core's speed. A driver reinit from inside
          * retro_run() (SET_SYSTEM_AV_INFO) creates the wrapper thread
          * parked until the runloop starts it, and the runloop is us;
          * a wrapper whose device write failed exits its loop and will
          * never drain again, and says so through pipe_consumer_gone.
          * Not through the driver's alive(): the wrapper implements
          * that by parking and resuming its thread, which stops and
          * restarts the device every call. */
         if (is_fastforward
               ? !audio_driver_pipe_ff_waits(audio_st)
               : (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK) != 0)
            break;
         if (     !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_STARTED)
               || retro_atomic_load_acquire_int(
                     &audio_st->pipe_consumer_gone))
            break;
         /* Sleep until the consumer has completed a pass. The
          * generation is taken first, then the wait window is opened
          * on pipe_space, then the generation is read again inside it:
          * a pass that finished anywhere across that window is either
          * seen by the re-check or stops the commit from sleeping, so
          * a pass between the failed write and the park cannot be
          * missed. No lock is involved - the generation is an atomic
          * and the eventcount only parks.
          *
          * The timed wait bounds the stall if the device stops
          * draining, and a stall found once is not waited on again
          * until a pass completes - otherwise a device that never
          * drains costs every frame the full wait. */
         gen = retro_atomic_load_acquire_int(&audio_st->pipe_gen);
         if (retro_atomic_load_acquire_int(&audio_st->pipe_stalled))
            break;
         /* At the cap, wait for a pass exactly as at a full ring: the
          * pass is what makes room under either. */
         if (     capped
               || retro_spsc_write_avail(&audio_st->pipe_ring) < audio_st->pipe_frame_bytes)
         {
            /* One deadline for the whole wait, not one per iteration.
             * The eventcount reports a spurious return as a wake, as a
             * condition variable does, so a bound applied per iteration
             * would be a bound on nothing: enough of them and the
             * frontend sits here for multiples of it. */
            retro_time_t deadline = cpu_features_get_time_usec()
                  + audio_driver_pipe_wait_us(audio_st);
            audio_st->writer_held = true;
            /* The frame-end signal cannot arrive while its producer waits
             * here. Wake a consumer parked for data before waiting for space. */
            audio_driver_pipeline_signal(audio_st);
            while (retro_atomic_load_acquire_int(&audio_st->pipe_gen) == gen)
            {
               retro_time_t now;
               int key = retro_eventcount_prepare_wait(&audio_st->pipe_space);
               /* Re-read inside the window: a pass that completed
                * between the check above and the registration notifies
                * an eventcount that now has a waiter on it, so this
                * either sees the new generation or the commit below
                * returns at once. Neither can be missed. */
               if (retro_atomic_load_acquire_int(&audio_st->pipe_gen) != gen)
               {
                  retro_eventcount_cancel_wait(&audio_st->pipe_space);
                  break;
               }
               now = cpu_features_get_time_usec();
               if (now >= deadline)
               {
                  retro_eventcount_cancel_wait(&audio_st->pipe_space);
                  break;
               }
               retro_eventcount_commit_wait_timeout(&audio_st->pipe_space,
                     key, (int64_t)(deadline - now));
            }
            if (retro_atomic_load_acquire_int(&audio_st->pipe_gen) == gen)
            {
               retro_atomic_store_release_int(&audio_st->pipe_stalled, 1);
               RARCH_WARN("[Audio] Device stopped draining; dropping audio until it resumes.\n");
               break;
            }
         }
      }
      /* What is left found no room. Fast-forward's surplus is not the
       * source's clock, and is not counted. */
      if (len && !is_fastforward)
         audio_driver_sink_count(audio_st, 0, len / audio_st->pipe_frame_bytes);
      audio_driver_sink_poll(audio_st);
      /* No wake here: the consumer is woken once per frame by
       * audio_driver_pipeline_signal(), from the frame end and from the
       * other per-frame producers. Waking per publish would have a core
       * that batches per scanline wake it hundreds of times a frame,
       * and a consumer that outranks the main thread would then run a
       * scanline-sized pass each time. */
      return;
   }
#endif
   /* Dropped while the main thread carries out a request itself. */
   if (!audio_driver_inline_claim(audio_st))
      return;
   if (audio_driver_ff_drain(audio_st, samples / canon_width))
   {
      audio_driver_inline_release(audio_st);
      return;
   }
   if (from_core)
      audio_driver_arm_resume(audio_st);
   if (!audio_st->inline_transport
         || !audio_driver_inline_flush(audio_st, slowmotion_ratio, data, samples,
            is_float, is_slowmotion, is_fastforward))
      audio_driver_flush(audio_st, slowmotion_ratio, data, samples, is_float,
            is_slowmotion, is_fastforward);
   audio_driver_inline_release(audio_st);
}

#ifdef HAVE_PYROWAVE
static bool audio_driver_pyrowave_position(record_pyrowave_audio_clock_t *clock,
      audio_presentation_position_t *device, record_pyrowave_clock_position_t *source)
{
   audio_driver_state_t *st = &audio_driver_st;
   const audio_driver_t *audio = st->current_audio;
   if (!audio || !st->context_audio_data || !audio->presentation_position
         || !audio->presentation_position(st->context_audio_data, device))
   { record_pyrowave_audio_clock_fail(clock); return false; }
   return record_pyrowave_audio_clock_observe(clock, device, source);
}

bool audio_driver_pyrowave_poll(record_pyrowave_audio_clock_t *clock,
      record_pyrowave_clock_position_t *source)
{
   audio_driver_state_t *st = &audio_driver_st;
   const audio_driver_t *audio = st->current_audio;
   audio_presentation_position_t device;
   bool result;
   if (!source || !clock) return false;
   memset(source, 0, sizeof(*source));
   if (!(AUDIO_FLAGS_GET(st) & AUDIO_FLAG_ACTIVE) || !audio_driver_inline_claim(st)) return false;
   result = audio_driver_pyrowave_position(clock, &device, source);
   if (result && audio_driver_pyrowave_pending == clock && st->pipe_pending_bytes
         && record_pyrowave_audio_clock_writable(clock))
   {
      size_t fb = audio_driver_dev_frame_bytes(st);
      size_t bytes = st->pipe_pending_bytes;
      ssize_t written;
      size_t room = audio->wait_writable ? audio->wait_writable(st->context_audio_data, bytes) : 0;
      if (room > bytes) room = bytes;
      room -= room % fb;
      if (room)
      {
         audio_driver_pyrowave_output = clock;
         written = audio->write(st->context_audio_data, st->pipe_pending, room);
         audio_driver_pyrowave_written(st, written, fb);
         audio_driver_pyrowave_output = NULL;
         if (written < 0 || (size_t)written > room || (size_t)written % fb)
            record_pyrowave_audio_clock_fail(clock);
         else if (written)
         {
            st->pipe_pending += written; st->pipe_pending_bytes -= written;
            st->sink_accepted += (uint64_t)written / fb;
         }
         if (!st->pipe_pending_bytes)
         { st->pipe_pending = NULL; audio_driver_pyrowave_pending = NULL; }
         result = audio_driver_pyrowave_position(clock, &device, source);
      }
   }
   audio_driver_inline_release(st);
   return result;
}

ssize_t audio_driver_pyrowave_submit(record_pyrowave_audio_clock_t *clock,
      const int16_t *samples, size_t frames, unsigned channels, uint64_t first)
{
   audio_driver_state_t *st = &audio_driver_st;
   audio_presentation_position_t device;
   record_pyrowave_clock_position_t source;
   size_t n, i;
   if (!clock || !samples || !frames || (channels != 1 && channels != 2)) return -1;
   if (!audio_driver_pyrowave_poll(clock, &source))
      return record_pyrowave_audio_clock_failed(clock) ? -1 : 0;
   if (record_pyrowave_audio_clock_pending(clock)) return 0;
   if (st->pipe_threaded || st->inline_transport || !st->input_data || !st->output_samples_buf
#ifdef HAVE_DSP_FILTER
         || AUDIO_DRIVER_PTR_GET(&st->dsp)
#endif
         || (st->pipe_pending_bytes && audio_driver_pyrowave_pending != clock))
   { record_pyrowave_audio_clock_fail(clock); return -1; }
   if (audio_driver_core_silenced() || (retro_atomic_load_acquire_int(&st->runloop_snapshot)
            & AUDIO_SNAP_PAUSED) || !audio_driver_inline_claim(st)) return 0;
   if (!audio_driver_pyrowave_position(clock, &device, &source))
   { audio_driver_inline_release(st); return -1; }
   n = st->input_data_length / (2 * sizeof(float));
   if (n > 512) n = 512;
   if (n > frames) n = frames;
   if (!n || !record_pyrowave_audio_clock_begin(clock, first, (uint32_t)n))
   { audio_driver_inline_release(st); return 0; }
   /* One conversion, including mono duplication, into owned SRC input. */
   for (i = 0; i < n; i++)
   {
      st->input_data[2 * i] = samples[channels * i] * (1.0f / 32768.0f);
      st->input_data[2 * i + 1] = samples[channels * i + channels - 1] * (1.0f / 32768.0f);
   }
   audio_driver_pyrowave_lend = device.lend_complete;
   audio_driver_pyrowave_output = clock;
   audio_driver_arm_resume(st);
   audio_driver_flush(st, 1.0f, st->input_data, n * 2, true, false, false);
   audio_driver_pyrowave_output = NULL;
   if (st->pipe_pending_bytes) audio_driver_pyrowave_pending = clock;
   else if (record_pyrowave_audio_clock_pending(clock)) record_pyrowave_audio_clock_fail(clock);
   audio_driver_inline_release(st);
   return record_pyrowave_audio_clock_failed(clock) ? -1 : (ssize_t)n;
}

ssize_t audio_driver_pyrowave_silence(record_pyrowave_audio_clock_t *clock)
{
   audio_driver_state_t *st = &audio_driver_st;
   audio_presentation_position_t device;
   record_pyrowave_clock_position_t source;
   size_t frames, fb;
   ssize_t written;
   if (!audio_driver_pyrowave_poll(clock, &source))
      return record_pyrowave_audio_clock_failed(clock) ? -1 : 0;
   if (record_pyrowave_audio_clock_pending(clock) || !audio_driver_inline_claim(st)) return 0;
   if (!audio_driver_pyrowave_position(clock, &device, &source))
   { audio_driver_inline_release(st); return -1; }
   if (device.silence_continuous)
   { audio_driver_inline_release(st); return 0; }
   if (!st->output_samples_buf || !st->output_samples_buf_length)
   {
      record_pyrowave_audio_clock_fail(clock);
      audio_driver_inline_release(st); return -1;
   }
   frames = st->output_samples_buf_length / (2 * sizeof(float));
   if (frames > 256) frames = 256;
   memset(st->output_samples_buf, 0, frames * 2 * sizeof(float));
   audio_driver_flush_finish(st, st->output_samples_buf, frames, true, AUDIO_FLAGS_GET(st));
   fb = audio_driver_dev_frame_bytes(st);
   written = audio_driver_write_frames(st, st->current_audio, st->output_samples_buf, frames, true, true);
   if (written < 0 || (size_t)written % fb) record_pyrowave_audio_clock_fail(clock);
   else st->sink_accepted += (uint64_t)written / fb;
   audio_driver_inline_release(st);
   return record_pyrowave_audio_clock_failed(clock) ? -1 : written;
}

void audio_driver_pyrowave_detach(record_pyrowave_audio_clock_t *clock)
{
   if (audio_driver_pyrowave_pending == clock)
   {
      audio_driver_st.pipe_pending = NULL; audio_driver_st.pipe_pending_bytes = 0;
      audio_driver_pyrowave_pending = NULL;
   }
}
#endif

#ifdef HAVE_THREADS
static void audio_driver_pipeline_wait_for_room(audio_driver_state_t *audio_st)
{
   /* No write can pace this retry. A control wake yields the pass
    * immediately; otherwise wait briefly for the next opportunity. */
   if (retro_atomic_load_acquire_int(&audio_st->pipe_wake))
      retro_atomic_store_release_int(&audio_st->pipe_wake, 0);
   else
   {
      int key = retro_eventcount_prepare_wait(&audio_st->pipe_data);
      if (retro_atomic_load_acquire_int(&audio_st->pipe_wake))
      {
         retro_eventcount_cancel_wait(&audio_st->pipe_data);
         retro_atomic_store_release_int(&audio_st->pipe_wake, 0);
      }
      else
         retro_eventcount_commit_wait_timeout(&audio_st->pipe_data, key, 1000);
   }
}

/* Keep infrequent retries out of the steady-state consumer's code path. */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static void audio_driver_pipeline_retry(audio_driver_state_t *audio_st)
{
   const audio_driver_t *audio = audio_st->current_audio;
   int snap;
   snap = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
#ifdef HAVE_MENU
   if (audio_st->pipe_menu_active && (snap & AUDIO_SNAP_MENU_SOURCE))
      snap &= ~AUDIO_SNAP_PAUSED;
#endif
   if ((snap & AUDIO_SNAP_PAUSED)
         || !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
         || (audio->underruns && !(snap & AUDIO_SNAP_SYNC)
            && audio->underruns(audio_st->context_audio_data) != audio_st->pipe_underruns_seen))
   {
      audio_st->pipe_pending = NULL;
      audio_st->pipe_pending_bytes = 0;
      audio_driver_state_lock();
      audio_driver_reset_resamplers(audio_st);
      audio_driver_state_unlock();
      return;
   }
   else
   {
      size_t bytes = audio_st->pipe_pending_bytes;
      size_t ready = audio->wait_writable(audio_st->context_audio_data, bytes);
      ssize_t written;
      if (!ready)
      {
         if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK)
            goto no_progress;
         return;
      }
      if (bytes > ready) bytes = ready;
      audio_driver_state_lock();
      written = audio->write(audio_st->context_audio_data, audio_st->pipe_pending, bytes);
      if (written > 0 && (size_t)written <= bytes)
      {
         size_t fb = audio_driver_dev_frame_bytes(audio_st);
         size_t before = (audio_st->pipe_pending_bytes + fb - 1) / fb;
         audio_st->pipe_pending += written;
         audio_st->pipe_pending_bytes -= written;
         audio_st->sink_accepted += before
            - (audio_st->pipe_pending_bytes + fb - 1) / fb;
      }
      else if (written < 0 || (size_t)written > bytes)
         audio_st->pipe_pending_bytes = 0;
      if (!audio_st->pipe_pending_bytes) audio_st->pipe_pending = NULL;
      audio_driver_state_unlock();
      if (written)
         return;
   }

no_progress:
   audio_driver_pipeline_wait_for_room(audio_st);
}

/* Caller owns this native block and has resolved pending device output.
 * Wide source must not overlap the stereo scratch used for channel splitting. */
static INLINE void audio_driver_pipeline_render(audio_driver_state_t *audio_st,
      const void *source, size_t have, uint32_t layout, int snap)
{
   struct audio_record_source span;
   struct audio_front_view view;
   const struct audio_front_view *borrowed = NULL;
   const void *front = source;
   audio_driver_state_lock();
#ifdef HAVE_MENU
   if (audio_st->pipe_menu_reset)
   {
      audio_driver_reset_resamplers(audio_st);
      audio_st->pipe_menu_reset = false;
   }
#endif
   /* A pause that landed since this chunk was taken has already ended
    * the stream; the chunk is stale behind its tail. */
   if (retro_atomic_load_acquire_int(&audio_st->pipe_discard_gen)
         != audio_st->pipe_discard_seen)
   {
      audio_st->pipe_arm_fade = false;
#ifdef HAVE_MENU
      if (snap & AUDIO_SNAP_MENU_SOURCE)
         audio_st->pipe_discard_seen = retro_atomic_load_acquire_int(&audio_st->pipe_discard_gen);
      else
#endif
      {
         audio_driver_state_unlock();
         return;
      }
   }
   if (audio_st->pipe_arm_fade)
   {
      audio_st->fade_in_frames = AUDIO_PAUSE_TAIL_FRAMES;
      audio_st->pipe_arm_fade  = false;
   }
   if (audio_st->pipe_channels > 2)
   {
      const unsigned pc = audio_st->pipe_channels;
      audio_driver_render_extras(audio_st, &span, source, have, have, pc,
            layout, audio_st->pipe_float, false);
      borrowed = audio_driver_render_fronts(&view, audio_st->pipe_scratch, source, pc);
      front = audio_st->pipe_scratch;
   }
   audio_driver_flush_view(audio_st,
         (snap & AUDIO_SNAP_SLOWMOTION)
               ? audio_driver_snapshot_slowmotion(audio_st) : 1.0f,
         front, have * 2, audio_st->pipe_float,
         (snap & AUDIO_SNAP_SLOWMOTION) ? true : false,
         (snap & AUDIO_SNAP_FASTMOTION) ? true : false, borrowed);
   audio_driver_render_extras_done(audio_st);
   audio_driver_state_unlock();
}

static bool audio_driver_pipeline_transport_request_speed(uint32_t tempo_q16,
      bool active, bool reset, bool lowpass)
{
   return audio_driver_pipeline_transport_request(tempo_q16, active, reset,
         lowpass ? audio_speed_lpf_cutoff(audio_driver_st.pipe_transport_rate,
            tempo_q16) : 0);
}

static bool audio_driver_transport_runloop_tempo(uint32_t *tempo)
{
   settings_t *settings = config_get_ptr();
   uint32_t flags = runloop_get_flags();
   uint64_t bits;
   double duration = 1.0;
   if (!(flags & RUNLOOP_FLAG_PAUSED))
   {
      if (flags & RUNLOOP_FLAG_SLOWMOTION)
         duration *= settings->floats.slowmotion_ratio;
      /* Same rule as audio_driver_publish_runloop(): fast-forward
       * does not touch a callback core's device-paced audio unless
       * the person opted in. */
      if ((flags & RUNLOOP_FLAG_FASTMOTION)
            && (   !audio_driver_st.callback.callback
                || settings->bools.audio_fastforward_callback)
            && audio_driver_ff_follows(&audio_driver_st,
               settings->bools.audio_fastforward_speedup))
         duration *= retro_atomic_load_acquire_int(
               &audio_driver_st.pipe_ff_mult_q16) / 65536.0;
   }
   /* Check before converting: also rejects NaN, infinities and an unseeded
    * fast-forward estimate. Unsupported duration needs caller fallback. */
   memcpy(&bits, &duration, sizeof(bits));
   if (bits >= UINT64_C(0x7ff0000000000000)
         || !(duration >= 1.0 / 32.0 && duration <= 4.0)) return false;
   *tempo = (uint32_t)(65536.0 / duration + 0.5);
   return true;
}

/* The submit path's variant: the tempo from the published snapshot,
 * so a callback core's audio thread never reads the runloop or
 * settings. Configure-time callers keep the live derivation above. */
static bool audio_driver_transport_snapshot_tempo(uint32_t *tempo)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   int snap = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
   uint64_t bits;
   double duration = 1.0;
   if (!(snap & AUDIO_SNAP_PAUSED))
   {
      if (snap & AUDIO_SNAP_SLOWMOTION)
         duration *= audio_driver_snapshot_slowmotion(audio_st);
      if ((snap & AUDIO_SNAP_FASTMOTION) && audio_driver_ff_follows(audio_st,
               (snap & AUDIO_SNAP_FF_SPEEDUP) != 0))
         duration *= retro_atomic_load_acquire_int(
               &audio_st->pipe_ff_mult_q16) / 65536.0;
   }
   memcpy(&bits, &duration, sizeof(bits));
   if (bits >= UINT64_C(0x7ff0000000000000)
         || !(duration >= 1.0 / 32.0 && duration <= 4.0)) return false;
   *tempo = (uint32_t)(65536.0 / duration + 0.5);
   return true;
}

bool audio_driver_pipeline_transport_request_runloop(bool reset, bool lowpass)
{
   uint32_t tempo;
   if (!audio_driver_transport_runloop_tempo(&tempo)) return false;
   return audio_driver_pipeline_transport_request_speed(tempo,
         !audio_driver_st.transport_lpf_only && tempo != 65536, reset, lowpass);
}

static bool audio_driver_transport_update_runloop(audio_driver_state_t *audio_st)
{
   uint32_t tempo;
   if (!audio_driver_transport_snapshot_tempo(&tempo))
   {
      if (     audio_st->pipe_transport_mode == AUDIO_TRANSPORT_RUNNING
            && !audio_driver_transport_recover(false, 65536))
         return false;
      audio_st->pipe_transport_follow &= ~AUDIO_TRANSPORT_UPDATE;
      return true;
   }
   if (audio_st->pipe_transport_mode == AUDIO_TRANSPORT_SUSPENDED)
   {
      /* Keep publishing legacy source until both queues can hand over. */
      if (retro_spsc_read_avail(&audio_st->pipe_ring)
            || !audio_driver_transport_recover(true, tempo))
      {
         audio_st->pipe_transport_follow &= ~AUDIO_TRANSPORT_UPDATE;
         return true;
      }
   }
   if (!audio_driver_pipeline_transport_publish(tempo,
            !audio_st->transport_lpf_only && tempo != 65536, false,
            (audio_st->pipe_transport_follow & AUDIO_TRANSPORT_LOWPASS)
            ? audio_speed_lpf_cutoff(audio_st->pipe_transport_rate, tempo) : 0,
            true))
      return false;
   audio_st->pipe_transport_follow &= ~AUDIO_TRANSPORT_UPDATE;
   return true;
}

static bool audio_driver_pipeline_transport_publish(uint32_t tempo_q16,
      bool active, bool reset, uint32_t cutoff, bool engage_ahead)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   audio_pipeline_layout_t *metadata = &audio_st->pipe_layouts;
   size_t head, position;
   bool result;
   if (     !audio_st->pipe_threaded
         || audio_st->pipe_transport_mode != AUDIO_TRANSPORT_RUNNING)
      return false;
   head     = retro_atomic_load_relaxed_size(&metadata->head);
   position = retro_atomic_load_relaxed_size(&audio_st->pipe_ring.head);
   /* Entering fast-forward the ring holds a few frames of 1x source.
    * Positioned behind it, the tempo would only take effect once that
    * played out at 1x, with the core running ahead into a full ring
    * meanwhile; put it at the consumer's position instead, when no
    * earlier event is pending so the queue stays in order. */
   if (     engage_ahead && active && tempo_q16 > 65536
         && !(metadata->published_control & AUDIO_PIPELINE_STRETCH)
         && head == retro_atomic_load_acquire_size(&metadata->tail))
      position = retro_atomic_load_acquire_size(&audio_st->pipe_ring.tail);
   result = audio_pipeline_layout_publish_processing(metadata, position,
         metadata->published_layout, tempo_q16, active, reset, cutoff);
   if (retro_atomic_load_relaxed_size(&metadata->head) != head)
      audio_driver_pipeline_signal(audio_st);
   return result;
}

static bool audio_driver_pipeline_transport_request(uint32_t tempo_q16,
      bool active, bool reset, uint32_t cutoff)
{
   return audio_driver_pipeline_transport_publish(tempo_q16, active, reset,
         cutoff, false);
}

static bool audio_driver_transport_discard(size_t frames, bool draining)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   if (!audio_st->pipe_transport
         || !audio_pipeline_stretch_discard(audio_st->pipe_transport, frames))
      return false;
   audio_st->pipe_pending = NULL;
   audio_st->pipe_pending_bytes = 0;
   audio_driver_state_lock();
   audio_driver_reset_resamplers(audio_st);
   audio_driver_state_unlock();
   if (frames)
   {
      audio_driver_pipeline_pass_done(audio_st, draining);
   }
   return true;
}

static bool audio_driver_pipeline_transport_discard(size_t frames)
{
   return audio_driver_transport_discard(frames, true);
}

enum audio_transport_pass_result
{
   AUDIO_TRANSPORT_NO_PROGRESS,
   AUDIO_TRANSPORT_NO_ROOM,
   AUDIO_TRANSPORT_PROGRESS
};

static bool audio_driver_pipeline_transport_run(struct audio_pipeline_stretch *stage,
      uint32_t *serial, size_t input_budget, size_t output_budget,
      bool finishing, bool *complete, enum audio_transport_pass_result *result)
{
   int snap;
   double ratio;
   size_t frame_bytes, cap, released;
   struct audio_pipeline_stretch_block block;
#ifdef HAVE_MENU
   bool menu_source;
#endif
   audio_driver_state_t *audio_st = &audio_driver_st;
   const audio_driver_t *audio    = audio_st->current_audio;
   *result = AUDIO_TRANSPORT_NO_PROGRESS;
   if (!stage || !serial || !complete || !audio_st->pipe_threaded
         || !audio || !audio->wait_writable || !audio_st->context_audio_data)
      return false;
   *complete = false;
   if (!output_budget) return true;
   snap = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
#ifdef HAVE_MENU
   menu_source = (snap & AUDIO_SNAP_MENU_SOURCE) != 0;
   if (menu_source)
      snap &= ~(AUDIO_SNAP_PAUSED | AUDIO_SNAP_SLOWMOTION | AUDIO_SNAP_FASTMOTION);
#endif
   if ((snap & AUDIO_SNAP_PAUSED)
         || !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
         || !audio_st->output_samples_buf
         || (audio->underruns && !(snap & AUDIO_SNAP_SYNC)
            && audio->underruns(audio_st->context_audio_data) != audio_st->pipe_underruns_seen))
      return false;
   if (audio_st->pipe_pending_bytes)
   {
      audio_driver_pipeline_retry(audio_st);
      *result = AUDIO_TRANSPORT_PROGRESS;
      return true;
   }
   /* WSOLA owns duration only when pitch preservation is selected. A
    * filter-only pass keeps the ordinary SRC ratio and device-space bound. */
   if (!audio_st->transport_lpf_only)
   {
      snap &= ~(AUDIO_SNAP_SLOWMOTION | AUDIO_SNAP_FASTMOTION);
      ratio = audio_driver_effective_ratio(audio_st, false, 1.0f, 1.0);
   }
   else
      ratio = audio_driver_effective_ratio(audio_st,
            (snap & AUDIO_SNAP_SLOWMOTION) != 0,
            (snap & AUDIO_SNAP_SLOWMOTION)
                  ? audio_driver_snapshot_slowmotion(audio_st) : 1.0f,
            ((snap & AUDIO_SNAP_FASTMOTION)
             && (snap & AUDIO_SNAP_FF_SPEEDUP))
               ? audio_driver_ff_mult(audio_st, input_budget) : 1.0);
#ifdef HAVE_MENU
   if (menu_source && output_budget > sizeof(audio_menu_silence_float) / audio_st->pipe_frame_bytes)
      output_budget = sizeof(audio_menu_silence_float) / audio_st->pipe_frame_bytes;
#endif
   frame_bytes = audio_driver_dev_frame_bytes(audio_st);
   if (output_budget > audio_st->pipe_pass_frames)
      output_budget = audio_st->pipe_pass_frames;
   if (audio_st->buffer_size)
   {
      cap = audio_driver_input_bound(ratio,
            audio_driver_pipe_chunk_bytes(audio_st) / frame_bytes);
      if (cap < 32) cap = 32;
      if (output_budget > cap) output_budget = cap;
   }
   if (!output_budget) return true;
   if (!audio->wait_writable(audio_st->context_audio_data,
            audio_driver_output_bound(ratio, output_budget) * frame_bytes))
   {
      *result = AUDIO_TRANSPORT_NO_ROOM;
      return true;
   }
   if (finishing)
   {
      if (!audio_pipeline_stretch_finish(stage, output_budget, &block, complete))
         return false;
   }
   else if (!audio_pipeline_stretch_next(stage, input_budget, output_budget, &block))
      return false;
   if (*serial != block.reset_serial)
   {
      audio_driver_state_lock();
      audio_driver_reset_resamplers(audio_st);
      audio_driver_state_unlock();
      *serial = block.reset_serial;
   }
#ifdef HAVE_MENU
   if (menu_source && !block.frames)
   {
      audio_driver_pipeline_render(audio_st, audio_st->pipe_float
            ? (const void*)audio_menu_silence_float : (const void*)audio_menu_silence_int16, output_budget,
            AUDIO_LAYOUT_STEREO, snap);
      *result = AUDIO_TRANSPORT_PROGRESS;
      return true;
   }
#endif
   released = block.input_used;
   if (released || block.frames)
      *result = AUDIO_TRANSPORT_PROGRESS;
   if (block.frames)
   {
      audio_driver_pipeline_render(audio_st, block.data, block.frames,
            block.layout, snap);
      if (!audio_pipeline_stretch_consume(stage, block.frames)) return false;
      if (block.passthrough) released += block.frames;
   }
   if (released)
   {
      audio_driver_pipeline_pass_done(audio_st, true);
   }
   return true;
}

bool audio_driver_pipeline_transport_step(struct audio_pipeline_stretch *stage,
      uint32_t *serial, size_t input_budget, size_t output_budget,
      bool finishing, bool *complete)
{
   enum audio_transport_pass_result result;
   return audio_driver_pipeline_transport_run(stage, serial, input_budget,
         output_budget, finishing, complete, &result);
}

static bool audio_driver_transport_wait(audio_driver_state_t *st, size_t need,
      unsigned metadata_threshold)
{
   size_t events;
   bool ready;
   int key;
   if (retro_atomic_load_acquire_int(&st->pipe_wake))
   {
      retro_atomic_store_release_int(&st->pipe_wake, 0);
      return false;
   }
   if (audio_driver_pipeline_pause_pending(st))
      return false;
   events = retro_atomic_load_acquire_size(&st->pipe_layouts.head)
      - retro_atomic_load_relaxed_size(&st->pipe_layouts.tail);
   ready = retro_spsc_read_avail(&st->pipe_ring) >= need
      || (metadata_threshold && events >= metadata_threshold);
   if (ready)
      return true;
   /* Registered before the conditions are read again, so a publish or a
    * wake that lands from here on either shows up in the re-check or
    * makes the commit below return at once. */
   key    = retro_eventcount_prepare_wait(&st->pipe_data);
   events = retro_atomic_load_acquire_size(&st->pipe_layouts.head)
      - retro_atomic_load_relaxed_size(&st->pipe_layouts.tail);
   if (    retro_spsc_read_avail(&st->pipe_ring) >= need
        || (metadata_threshold && events >= metadata_threshold)
        || retro_atomic_load_acquire_int(&st->pipe_wake)
        || audio_driver_pipeline_pause_pending(st))
      retro_eventcount_cancel_wait(&st->pipe_data);
   else
      retro_eventcount_commit_wait_timeout(&st->pipe_data, key,
            AUDIO_PIPE_WAIT_MAX_US);
   if (retro_atomic_load_acquire_int(&st->pipe_wake))
   {
      retro_atomic_store_release_int(&st->pipe_wake, 0);
      return false;
   }
   events = retro_atomic_load_acquire_size(&st->pipe_layouts.head)
      - retro_atomic_load_relaxed_size(&st->pipe_layouts.tail);
   return retro_spsc_read_avail(&st->pipe_ring) >= need
      || (metadata_threshold && events >= metadata_threshold);
}

static void audio_driver_transport_consume(audio_driver_state_t *st)
{
   enum audio_transport_pass_result result;
   bool complete;
   const audio_driver_t *audio = st->current_audio;
   size_t input_budget         = st->pipe_pass_frames;
   size_t held = retro_spsc_read_avail(&st->pipe_ring) / st->pipe_frame_bytes;
   int snap    = retro_atomic_load_acquire_int(&st->runloop_snapshot);
#ifdef HAVE_MENU
   if ((snap & AUDIO_SNAP_MENU_SOURCE) || st->pipe_menu_active)
   {
      bool menu_source = (snap & AUDIO_SNAP_MENU_SOURCE) != 0;
      if (menu_source != st->pipe_menu_active)
      {
         if (!audio_driver_transport_discard(menu_source
                  ? audio_driver_menu_discard_bytes(st) / st->pipe_frame_bytes : 0, false)) return;
         st->pipe_menu_active = menu_source;
         st->pipe_priming = !menu_source;
      }
      if (menu_source)
      {
         if (audio->underruns)
            st->pipe_underruns_seen = audio->underruns(st->context_audio_data);
         audio_driver_pipeline_transport_run(st->pipe_transport,
               &st->pipe_transport_serial, 0, st->pipe_pass_frames,
               false, &complete, &result);
         return;
      }
   }
#endif
   if ((snap & AUDIO_SNAP_PAUSED) || !(AUDIO_FLAGS_GET(st) & AUDIO_FLAG_ACTIVE)
         || !st->output_samples_buf)
   {
      if (held > st->pipe_pass_frames) held = st->pipe_pass_frames;
      audio_driver_transport_discard(held, false);
      if (!held) audio_driver_transport_wait(st, st->pipe_frame_bytes, 0);
      return;
   }

   if (audio->underruns && !(snap & AUDIO_SNAP_SYNC))
   {
      size_t seen = audio->underruns(st->context_audio_data);
      if (seen != st->pipe_underruns_seen)
      {
         size_t target;
         audio_driver_pipe_late_grow(st);
         target = audio_driver_pipe_prime_frames(st);
         if (!audio_driver_pipeline_transport_discard(held > target ? held - target : 0))
            return;
         st->pipe_underruns_seen = seen;
         audio_driver_pipe_late_open(st);
         held = retro_spsc_read_avail(&st->pipe_ring) / st->pipe_frame_bytes;
         /* Silence with the pipe short is the core having been late,
          * and the cushion the pipe held ahead of the device is what
          * the stall burned.  Nothing rebuilds it on this path - no
          * rate control, and a core paced to the display never runs
          * ahead - so from here every ordinary bit of jitter would be
          * a hole.  Prime again: the same wait the first pass made,
          * while the device is silent anyway, so the next stall meets
          * a full cushion. */
         if (held < target)
            st->pipe_priming = true;
      }
      /* The rest of the core's catch-up */
      else if (!st->pipe_priming)
      {
         size_t late = audio_driver_pipe_late_excess(st, held);
         if (late > held)
            late = held;
         if (late)
         {
            audio_driver_pipeline_transport_discard(late);
            return;
         }
      }
   }
   if (st->pipe_priming)
   {
      size_t pad;
      size_t need = audio_driver_pipe_prime_wait_frames(st, &pad);
      if (!need)
         need = 1;
      if (!audio_driver_transport_wait(st, need * st->pipe_frame_bytes,
               AUDIO_PIPELINE_LAYOUT_CAPACITY))
         return;
      st->pipe_priming = false;
      audio_driver_pipe_prime_pad(st, pad);
   }
   else if (!held && !st->pipe_pending_bytes
         && audio_pipeline_stretch_needs_input(st->pipe_transport)
         && !audio_driver_transport_wait(st, st->pipe_frame_bytes, 1))
      return;
   /* What a pause left in the ring is stale behind its tail, and so is
    * what the stage holds: taken out unplayed, up to where the pause was
    * published. */
   {
      size_t tail = retro_atomic_load_relaxed_size(&st->pipe_ring.tail);
      int    gen  = retro_atomic_load_acquire_int(&st->pipe_discard_gen);
      if (gen != st->pipe_discard_seen)
      {
         size_t to = retro_atomic_load_acquire_size(&st->pipe_discard_to);
         if (audio_driver_pipe_ahead(st, tail, to))
         {
            size_t frames = (to - tail) / st->pipe_frame_bytes;
            if (frames > held)
               frames = held;
            if (frames > st->pipe_pass_frames)
               frames = st->pipe_pass_frames;
            audio_driver_transport_discard(frames, false);
            return;
         }
         audio_driver_transport_discard(0, false);
         st->pipe_discard_seen = gen;
      }
      /* Never across the point the core's audio resumes at: there the
       * stage drops the silence it holds and the ramp is armed for what
       * it renders next. */
      {
         size_t   at;
         unsigned seq;
         if (audio_driver_pipe_fade_pending(st, &at, &seq))
         {
            if (audio_driver_pipe_ahead(st, tail, at))
            {
               size_t upto = (at - tail) / st->pipe_frame_bytes;
               if (input_budget > upto)
                  input_budget = upto;
            }
            else
            {
               audio_driver_transport_discard(0, false);
               st->pipe_arm_fade     = true;
               st->pipe_fade_in_seen = seq;
            }
         }
      }
   }
   if (!audio_driver_pipeline_transport_run(st->pipe_transport,
            &st->pipe_transport_serial, input_budget,
            st->pipe_pass_frames, false, &complete, &result))
      return;
   /* Drain retained synthesis before sleeping for more source. */
   if (result == AUDIO_TRANSPORT_NO_ROOM && (AUDIO_FLAGS_GET(st) & AUDIO_FLAG_NONBLOCK))
      audio_driver_pipeline_wait_for_room(st);
   else if (result != AUDIO_TRANSPORT_PROGRESS && !st->pipe_pending_bytes)
      audio_driver_transport_wait(st, st->pipe_frame_bytes, 1);
}

/**
 * audio_driver_pipeline_consume:
 *
 * Consumer side of the threaded pipeline, called from the wrapper
 * thread's loop. Pulls up to one slice out of pipe_ring and runs the
 * pipeline on it; the write at the end goes to the real driver through
 * the wrapper and blocks when the device is full, which is what paces
 * this loop. With nothing to pull it parks on the pipe_data
 * eventcount rather than spin, with a bound so a missed notify costs a
 * millisecond rather than the stream.
 *
 * The producer does notify it - once per frame, from
 * audio_driver_pipeline_signal(), and not per publish. Some cores hand
 * over audio a scanline at a time, and notifying on every
 * retro_spsc_write() would turn one frame's audio into hundreds of
 * tiny passes; pipeline_wakeups measures exactly that, and measures
 * 3.0 wakes a frame against 211 for the per-publish shape. The ring
 * carries the data, so a publish needs no announcement.
 **/
static void audio_driver_pipeline_consume(audio_driver_state_t *audio_st)
{
   int      snap;
   double   out_ratio;
   size_t   frame_bytes, out_bytes, have;
   size_t   wait_margin = 0;
   const audio_driver_t *audio = audio_st->current_audio;
#ifdef HAVE_MENU
   bool menu_source = (retro_atomic_load_acquire_int(&audio_st->runloop_snapshot)
         & AUDIO_SNAP_MENU_SOURCE) != 0;
#endif

   if (audio_st->pipe_pending_bytes)
   {
      audio_driver_pipeline_retry(audio_st);
      return;
   }

#ifdef HAVE_MENU
   if (menu_source != audio_st->pipe_menu_active)
   {
      size_t held = menu_source ? audio_driver_menu_discard_bytes(audio_st) : 0;
      if (held) retro_spsc_skip(&audio_st->pipe_ring, held);
      audio_st->pipe_menu_reset = true;
      if (held) audio_driver_pipeline_pass_done(audio_st, false);
      audio_st->pipe_menu_active = menu_source;
      audio_st->pipe_priming = !menu_source;
   }
   if (menu_source)
   {
      if (!(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE) || !audio_st->output_samples_buf) return;
      if (audio->underruns && audio_st->context_audio_data)
         audio_st->pipe_underruns_seen = audio->underruns(audio_st->context_audio_data);
      have = sizeof(audio_menu_silence_float) / audio_st->pipe_frame_bytes;
      if (have > audio_st->pipe_pass_frames) have = audio_st->pipe_pass_frames;
      goto menu_device_bound;
   }
#endif

   /* First wait: enough published audio for a pass. The producer
    * advances pipe_data_gen and notifies once per frame, not once per
    * publish - the paragraph on audio_driver_pipeline_consume() above
    * says why, and this comment used to say the opposite of it.
    *
    * The wait window is opened on pipe_data before the ring and the
    * generation are read again, so a frame published between the first
    * test and the park cannot be slept through. No lock is involved.
    *
    * A timed wait is only a guard against a stopped producer: the
    * wrapper parks this thread when the driver is stopped, so in
    * normal operation nothing here ever times out. */
   /* The first pass waits for the pipe's target and the device's
    * buffer, not just a frame: with a non-blocking writer the pipe is
    * to hold a buffer's worth ahead of a device that starts empty, and
    * it is cheaper to start that far behind once than to have rate
    * control build it at half a percent. */
   {
      size_t need = audio_st->pipe_frame_bytes;
      size_t pad  = 0;
      bool   primed = audio_st->pipe_priming;
      if (audio_st->pipe_priming)
      {
         size_t prime = audio_driver_pipe_prime_wait_frames(audio_st, &pad);
         if (prime)
            need = prime * audio_st->pipe_frame_bytes;
      }
   while (retro_spsc_read_avail(&audio_st->pipe_ring) < need)
   {
      int gen, key;
#ifdef HAVE_MENU
      if (retro_atomic_load_acquire_int(&audio_st->runloop_snapshot) & AUDIO_SNAP_MENU_SOURCE)
         return;
#endif
      /* Taken again each lap while priming: the fill cap turned on
       * mid-wait lowers it, and a wait for the old figure would hold a
       * producer stopped at the cap until its stall bound. */
      if (audio_st->pipe_priming)
      {
         size_t pad_now;
         size_t prime = audio_driver_pipe_prime_wait_frames(audio_st,
               &pad_now);
         if (prime && prime * audio_st->pipe_frame_bytes < need)
         {
            need = prime * audio_st->pipe_frame_bytes;
            pad  = pad_now;
            continue;
         }
      }
      /* A wake means the wrapper wants this thread back at its loop -
       * stop, free, or a reinit - not that there is data. Return so it
       * can see why. */
      if (retro_atomic_load_acquire_int(&audio_st->pipe_wake))
      {
         retro_atomic_store_release_int(&audio_st->pipe_wake, 0);
         return;
      }
      /* A full metadata queue must not deadlock startup priming. */
      if (audio_st->pipe_channels > 2
            && retro_atomic_load_acquire_size(&audio_st->pipe_layouts.head)
             - retro_atomic_load_relaxed_size(&audio_st->pipe_layouts.tail)
                  == AUDIO_PIPELINE_LAYOUT_CAPACITY)
      {
         size_t bytes = retro_spsc_read_avail(&audio_st->pipe_ring);
         if (bytes >= audio_st->pipe_frame_bytes) break;
         audio_pipeline_layout_limit(&audio_st->pipe_layouts,
               retro_atomic_load_relaxed_size(&audio_st->pipe_ring.tail),
               0, audio_st->pipe_ring.capacity);
      }
      if (audio_driver_pipeline_pause_pending(audio_st))
         return;
      gen = retro_atomic_load_acquire_int(&audio_st->pipe_data_gen);
      key = retro_eventcount_prepare_wait(&audio_st->pipe_data);
      /* The re-check the condition variable used to get from holding
       * the lock across it: a frame signalled between the ring test
       * above and this registration cannot be slept through. */
      if (    retro_spsc_read_avail(&audio_st->pipe_ring) >= need
           || retro_atomic_load_acquire_int(&audio_st->pipe_wake)
           || retro_atomic_load_acquire_int(&audio_st->pipe_data_gen) != gen
           || audio_driver_pipeline_pause_pending(audio_st))
      {
         retro_eventcount_cancel_wait(&audio_st->pipe_data);
         continue;
      }
      {
         bool woken = retro_eventcount_commit_wait_timeout(&audio_st->pipe_data,
               key, AUDIO_PIPE_WAIT_MAX_US);
         if (!woken)
         {
            /* Nothing came within the bound. A producer that has
             * stopped is the wrapper's business, not this pass's. */
            if (retro_atomic_load_acquire_int(&audio_st->pipe_data_gen) == gen)
               return;
         }
      }
   }
   audio_st->pipe_priming = false;
   if (primed)
      audio_driver_pipe_prime_pad(audio_st, pad);
   }

   have  = retro_spsc_read_avail(&audio_st->pipe_ring) / audio_st->pipe_frame_bytes;
   if (have > audio_st->pipe_pass_frames)
      have = audio_st->pipe_pass_frames;

   /* Never write more than half the device buffer in one pass, so the
    * room waited for below exists at any fill and a small buffer never
    * has to drain to empty before it can take a chunk. Whatever is left
    * stays in the ring and goes on the next pass without waiting. */
   /* The device's frame, whatever the layout: taken as stereo on a
    * 5.1 device, the cap was three times half the buffer and the room
    * waited for a third of what the write needed, so a chunk could
    * arrive at a fifo without room for it - and a driver that frames
    * its output, as the AC-3 path does, then wrote part of a burst. */
#ifdef HAVE_MENU
menu_device_bound:
#endif
   frame_bytes = audio_driver_dev_frame_bytes(audio_st);
   /* The ratio the flush will use, needed here as well as at the wait
    * below: the cap and the room asked for have to be the same
    * arithmetic or the driver is asked to accept more than the cap was
    * sized for. On this path the fast-forward multiplier is a value the
    * producer published and does not depend on the frame count passed
    * to it, so taking it before the cap is the same number as after. */
   snap        = retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
#ifdef HAVE_MENU
   if (menu_source) snap &= ~(AUDIO_SNAP_PAUSED | AUDIO_SNAP_SLOWMOTION | AUDIO_SNAP_FASTMOTION);
#endif
   out_ratio   = audio_driver_effective_ratio(audio_st,
         (snap & AUDIO_SNAP_SLOWMOTION) ? true : false,
         (snap & AUDIO_SNAP_SLOWMOTION)
               ? audio_driver_snapshot_slowmotion(audio_st) : 1.0f,
         (   (snap & AUDIO_SNAP_FASTMOTION)
          && (snap & AUDIO_SNAP_FF_SPEEDUP))
            ? audio_driver_ff_mult(audio_st, have) : 1.0);
   if (audio_st->buffer_size)
   {
      /* The cap is the inverse of the bound, not the ratio: what this
       * pass may take is whatever the write it turns into still fits in
       * the chunk. Dividing by the ratio alone left the bound's
       * sixteen-frame margin outside the cap, so out_bytes came out a
       * little over the chunk on every pass - and a driver whose
       * wait_writable() tops the request out then had to either block
       * inside the write or drop the tail, neither of which the pass
       * had waited for.
       *
       * Applied whatever it works out to, with a floor rather than an
       * escape: it used to be skipped entirely below 32 frames, which
       * on a small buffer left have at a whole publish and asked the
       * driver to wait for a chunk larger than its ring - a wait that
       * can only end with the device empty. */
      size_t chunk = audio_driver_pipe_chunk_bytes(audio_st);
      size_t cap;
      /* A driver with a queue and a thread of its own takes a whole
       * pass where nothing reads the device's fill: the passes, and
       * this thread's wakes, then come at the core's rate rather than
       * at a fraction of a small device buffer's. */
      if (audio->set_pass_bytes)
      {
         bool ask = !(snap & AUDIO_SNAP_SYNC)
               && !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_CONTROL);
         if (ask != audio_st->pipe_dev_pass_asked)
         {
            audio_st->pipe_dev_pass_asked = ask;
            audio_st->pipe_dev_pass_bytes = audio->set_pass_bytes(
                  audio_st->context_audio_data, ask
                  ? audio_driver_output_bound(audio_st->src_ratio_orig,
                     audio_st->pipe_pass_frames) * frame_bytes
                  : 0);
         }
         if (ask && audio_st->pipe_dev_pass_bytes > chunk)
            chunk = audio_st->pipe_dev_pass_bytes;
      }
      /* A synchronized PCM producer waits for this pass to finish.
       * Keep its output within one device wake. Reserve half the
       * reduction as free space to retain the previous mean fill. */
      if (   (snap & AUDIO_SNAP_SYNC)
          && !(snap & (AUDIO_SNAP_FASTMOTION | AUDIO_SNAP_SLOWMOTION
                     | AUDIO_SNAP_PAUSED | AUDIO_SNAP_MENU_SOURCE))
          && audio_st->device_period_frames
          && audio_driver_input_bound(out_ratio, audio_st->device_period_frames) >= 32
          && audio_st->device_period_frames < chunk / frame_bytes)
      {
         size_t period_bytes = audio_st->device_period_frames * frame_bytes;
         wait_margin = ((chunk - period_bytes) / frame_bytes / 2) * frame_bytes;
         chunk = period_bytes;
      }
      cap = audio_driver_input_bound(out_ratio, chunk / frame_bytes);
      if (cap < 32)
         cap = 32;
      if (have > cap)
         have = cap;
   }

#ifdef HAVE_MENU
   if (menu_source) goto menu_device_write;
#endif

   /* Late audio is not kept. A core that stalls leaves the device
    * playing silence for the stall, then delivers the frames it missed
    * in a burst; kept, they would play late, the output behind by the
    * stall for good, rate control pinned against the backlog, the ring
    * filling until it dropped. When the driver says it has played
    * silence since the last pass, what the pipe holds past its target
    * arrived after that silence and is discarded here, on the thread
    * that reads the ring. On no other occasion is anything dropped:
    * the pipe's fill swings by a chunk with the phase between the
    * core's publish and this pass, and a threshold on it alone dropped
    * healthy audio at some phases and none at others. */
   if (     audio->underruns && audio_st->context_audio_data
         && !(snap & AUDIO_SNAP_SYNC))
   {
      size_t seen = audio->underruns(audio_st->context_audio_data);
      if (seen != audio_st->pipe_underruns_seen)
      {
         size_t target, held;
         bool discarded = false;
         audio_driver_pipe_late_grow(audio_st);
         target = audio_driver_pipe_prime_frames(audio_st) * audio_st->pipe_frame_bytes;
         held   = retro_spsc_read_avail(&audio_st->pipe_ring);
         audio_st->pipe_underruns_seen = seen;
         audio_driver_pipe_late_open(audio_st);
         while (held > target)
         {
            size_t take = held - target;
            if (take > audio_st->pipe_pass_frames * audio_st->pipe_frame_bytes)
               take = audio_st->pipe_pass_frames * audio_st->pipe_frame_bytes;
            /* Discarded, not consumed: skip the bytes in place rather
             * than copy them out to be thrown away. */
            if (!retro_spsc_skip(&audio_st->pipe_ring, take))
               break;
            held -= take;
            discarded = true;
         }
         if (discarded)
         {
            audio_driver_state_lock();
            audio_driver_reset_resamplers(audio_st);
            audio_driver_state_unlock();
         }
         /* Silence with the pipe short is the core having been late,
          * and what the stall burned is the cushion the pipe held
          * ahead of the device; nothing on this path rebuilds it.
          * Prime again on the next pass - the wait the first pass
          * made, while the device is silent anyway - so the next
          * stall meets a full cushion rather than an empty pipe. */
         if (held < target)
         {
            audio_st->pipe_priming = true;
            return;
         }
         if (have > held / audio_st->pipe_frame_bytes)
            have = held / audio_st->pipe_frame_bytes;
      }
      /* The rest of the core's catch-up */
      else
      {
         size_t held  = retro_spsc_read_avail(&audio_st->pipe_ring);
         size_t late  = audio_driver_pipe_late_excess(audio_st,
               held / audio_st->pipe_frame_bytes) * audio_st->pipe_frame_bytes;
         bool discarded = false;
         if (late > held)
            late = held;
         while (late)
         {
            size_t take = late;
            if (take > audio_st->pipe_pass_frames * audio_st->pipe_frame_bytes)
               take = audio_st->pipe_pass_frames * audio_st->pipe_frame_bytes;
            if (!retro_spsc_skip(&audio_st->pipe_ring, take))
               break;
            held -= take;
            late -= take;
            discarded = true;
         }
         if (discarded)
         {
            audio_driver_state_lock();
            audio_driver_reset_resamplers(audio_st);
            audio_driver_state_unlock();
            if (have > held / audio_st->pipe_frame_bytes)
               have = held / audio_st->pipe_frame_bytes;
         }
      }
   }

   /* Discards can cross boundaries and reduce the earlier availability. */
   {
      size_t bytes = have * audio_st->pipe_frame_bytes;
      if (audio_st->pipe_channels > 2)
      {
         size_t limited = audio_pipeline_layout_limit(&audio_st->pipe_layouts,
               retro_atomic_load_relaxed_size(&audio_st->pipe_ring.tail),
               bytes, audio_st->pipe_ring.capacity);
         if (limited < bytes) have = limited / audio_st->pipe_frame_bytes;
      }
      if (!have)
      {
         audio_driver_pipeline_pass_done(audio_st, true);
         return;
      }
   }

   /* What a pause left in the ring is stale behind its tail: taken out
    * unplayed, up to where the pause was published. */
   {
      size_t tail = retro_atomic_load_relaxed_size(&audio_st->pipe_ring.tail);
      int    gen  = retro_atomic_load_acquire_int(&audio_st->pipe_discard_gen);
      if (gen != audio_st->pipe_discard_seen)
      {
         size_t to = retro_atomic_load_acquire_size(&audio_st->pipe_discard_to);
         if (audio_driver_pipe_ahead(audio_st, tail, to))
         {
            size_t stale = to - tail;
            size_t avail = retro_spsc_read_avail(&audio_st->pipe_ring);
            retro_spsc_skip(&audio_st->pipe_ring, stale < avail ? stale : avail);
            audio_driver_state_lock();
            audio_driver_reset_resamplers(audio_st);
            audio_driver_state_unlock();
            audio_driver_pipeline_pass_done(audio_st, false);
            return;
         }
         audio_st->pipe_discard_seen = gen;
      }
      /* Never across the point the core's audio resumes at: the ramp is
       * armed for the chunk that starts there. */
      {
         size_t   at;
         unsigned seq;
         if (audio_driver_pipe_fade_pending(audio_st, &at, &seq))
         {
            if (audio_driver_pipe_ahead(audio_st, tail, at))
            {
               size_t upto = (at - tail) / audio_st->pipe_frame_bytes;
               if (have > upto)
                  have = upto;
            }
            else
            {
               audio_st->pipe_arm_fade     = true;
               audio_st->pipe_fade_in_seen = seq;
            }
         }
      }
   }

   if (audio_driver_ff_drain(audio_st, have))
   {
      retro_spsc_skip(&audio_st->pipe_ring, have * audio_st->pipe_frame_bytes);
      audio_driver_pipeline_pass_done(audio_st, false);
      return;
   }

   if (    (snap & AUDIO_SNAP_PAUSED)
        || !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
        || !audio_st->output_samples_buf)
   {
      /* Nothing is going to the device while paused; the chunk is
       * dropped so the ring keeps flowing for the producer.  Skipped
       * in place - nothing reads it, so nothing needs the copy. */
      retro_spsc_skip(&audio_st->pipe_ring, have * audio_st->pipe_frame_bytes);
      audio_driver_state_lock();
      audio_driver_reset_resamplers(audio_st);
      audio_driver_state_unlock();
      audio_driver_pipeline_pass_done(audio_st, false);
      return;
   }

   /* Second wait: room for this chunk, so the write inside flush()
    * returns at once and the fill rate control reads before it is the
    * device's real fill, as it is for the inline path. The chunk is
    * one publish's worth resampled, so a little more than have*ratio;
    * wait for that with a small margin.
    *
    * Waited for before the chunk leaves the ring. A device that makes
    * no room gets nothing taken on its behalf: the ring stays full, the
    * producer's one bounded wait finds it so, and it drops at full
    * frame rate until a pass completes. Taking the chunk first and then
    * finding no room threw it away while telling the producer the ring
    * had drained, and paced the frontend at one frame per failed pass. */
   /* What this chunk will produce at the ratio the flush will use -
    * slow motion and fast-forward's speedup in, the same composition -
    * so the room waited for is the room the write needs. */
#ifdef HAVE_MENU
menu_device_write:
#endif
   out_bytes   = audio_driver_output_bound(out_ratio, have) * frame_bytes;
   if (!audio->wait_writable(audio_st->context_audio_data, out_bytes + wait_margin))
   {
      /* Menu silence already parks in the wrapper when it makes no progress. */
      if ((AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK)
#ifdef HAVE_MENU
            && !menu_source
#endif
         )
         audio_driver_pipeline_wait_for_room(audio_st);
      return;
   }
#ifdef HAVE_MENU
   if (menu_source)
   {
      audio_driver_pipeline_render(audio_st, audio_st->pipe_float
            ? (const void*)audio_menu_silence_float : (const void*)audio_menu_silence_int16, have,
            AUDIO_LAYOUT_STEREO, snap & ~(AUDIO_SNAP_PAUSED
               | AUDIO_SNAP_SLOWMOTION | AUDIO_SNAP_FASTMOTION));
      return;
   }
#endif

   /* Zero-copy drain: the chunk is rendered where it lies in the ring,
    * span by span, and a frame the physical wrap splits is staged alone,
    * as the transport's reader does. Each span returns to the producer
    * as it is released; the pass notify stays one. */
   {
      size_t fb     = audio_st->pipe_frame_bytes;
      size_t sample = audio_st->pipe_float ? sizeof(float) : sizeof(int16_t);
      while (have)
      {
         const void *span_data = NULL;
         size_t span = retro_spsc_peek_span(&audio_st->pipe_ring, &span_data);
         if (span < fb || ((uintptr_t)span_data & (sample - 1)))
         {
            union { float f[AUDIO_PIPE_CANON_CHANNELS]; int16_t i[AUDIO_PIPE_CANON_CHANNELS]; } frame;
            if (retro_spsc_read(&audio_st->pipe_ring, &frame, fb) != fb)
               break;
            audio_driver_pipeline_render(audio_st, &frame, 1,
                  audio_st->pipe_layouts.current_layout, snap);
            have--;
         }
         else
         {
            size_t n = span / fb;
            if (n > have)
               n = have;
            audio_driver_pipeline_render(audio_st, span_data, n,
                  audio_st->pipe_layouts.current_layout, snap);
            retro_spsc_read_end(&audio_st->pipe_ring, n * fb);
            have -= n;
         }
         /* A short write parked a tail; the rest of the chunk stays in
          * the ring for the pass after the retry, so a second render
          * cannot overwrite what the tail points at. */
         if (audio_st->pipe_pending_bytes)
            break;
      }
   }

   /* Let a throttled producer know ring space has opened - and that
    * the device is draining again, if it had been found stalled. */
   audio_driver_pipeline_pass_done(audio_st, true);
}
#endif

struct audio_record_conversion
{
   const void *data;
   uint32_t layout, output_layout;
   unsigned channels;
   bool floating;
};

static void audio_driver_record_convert(int16_t *dst, const void *context,
      size_t first, size_t frames)
{
   const struct audio_record_conversion *src = (const struct audio_record_conversion*)context;
   size_t offset = first * src->channels;
   if (!src->floating)
      audio_layout_remap_s16(dst, src->output_layout,
            (const int16_t*)src->data + offset, src->layout, frames);
   else if (src->output_layout == src->layout)
      convert_float_to_s16(dst, (const float*)src->data + offset, frames * src->channels);
   else
      audio_layout_remap_f32_to_s16(dst, src->output_layout,
            (const float*)src->data + offset, src->layout, frames);
}

/* Recording keeps its native int16 bypass; conversion/remap uses one chunk. */
static void audio_driver_record_push(audio_driver_state_t *audio_st,
      const void *data, size_t frames, unsigned channels, uint32_t layout, bool is_float)
{
   recording_state_t *record_st = recording_state_get_ptr();
   struct record_audio_data ffemu_data;
   struct audio_record_conversion conversion;
   uint32_t rlayout   = record_st->layout ? record_st->layout : AUDIO_LAYOUT_STEREO;
   unsigned rchannels = record_st->channels ? record_st->channels : 2;
   size_t capacity, need;
   if (!record_st->data || !record_st->driver || !record_st->driver->push_audio)
      return;
   if (audio_st->record_source)
   {
      const struct audio_record_source *source = audio_st->record_source;
      if (frames > source->frames) return;
      data = source->data;
      channels = source->channels;
      layout = source->layout;
      is_float = source->floating;
      /* record_multi already slices to one flush. The surround stage
       * reads this same span after the recorder returns. */
   }
   if (!is_float && rlayout == layout)
   {
      ffemu_data.data   = data;
      ffemu_data.frames = frames;
      record_st->driver->push_audio(record_st->data, &ffemu_data);
      return;
   }
   if (!frames) return;
   capacity = frames > (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1)
      ? (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1) : frames;
   need = capacity * (channels > rchannels ? channels : rchannels);
   conversion.layout = layout;
   conversion.output_layout = rlayout;
   conversion.channels = channels;
   conversion.floating = is_float;
   while (frames)
   {
      size_t n = frames > capacity ? capacity : frames;
      enum record_audio_convert_result result = RECORD_CONVERT_FALLBACK;
      conversion.data = data;
      if (record_st->driver->push_audio_convert)
         result = record_st->driver->push_audio_convert(record_st->data, n, rchannels,
               audio_driver_record_convert, &conversion);
      if (result == RECORD_CONVERT_FAILED)
         return;
      if (result == RECORD_CONVERT_FALLBACK)
      {
         if (!audio_st->record_remap || need > audio_st->record_remap_frames)
            return;
         audio_driver_record_convert(audio_st->record_remap, &conversion, 0, n);
         ffemu_data.data   = audio_st->record_remap;
         ffemu_data.frames = n;
         record_st->driver->push_audio(record_st->data, &ffemu_data);
      }
      data = (const uint8_t*)data + n * channels * (is_float ? sizeof(float) : sizeof(int16_t));
      frames -= n;
   }
}

#ifdef HAVE_THREADS
/* Lends the frame's single samples a span of an int16 stereo ring. The
 * ring takes nothing else while it is out: any other publish flushes it
 * first. Declined, the samples go to the accumulator. */
static void audio_driver_sample_lend(audio_driver_state_t *audio_st)
{
   void *dst;
   size_t span;
   if (     audio_st->pipe_float
         || audio_st->pipe_channels != 2
         ||    retro_atomic_load_relaxed_int(&audio_st->pipe_rate_seq)
            != retro_atomic_load_acquire_int(&audio_st->pipe_rate_seen)
         ||    retro_atomic_load_relaxed_int(&audio_st->pipe_format_seq)
            != retro_atomic_load_acquire_int(&audio_st->pipe_format_seen))
      return;
   /* Whole stereo frames, at most what the accumulator would hold, and
    * not so few that the frame is mostly overflow flushes. */
   span = retro_spsc_write_begin(&audio_st->pipe_ring, &dst)
      / (2 * sizeof(int16_t)) * 2;
   if (span > AUDIO_SAMPLE_ACCUM_INT16S)
      span = AUDIO_SAMPLE_ACCUM_INT16S;
   if (span < AUDIO_SAMPLE_ACCUM_INT16S / 4 || ((uintptr_t)dst % sizeof(int16_t)))
   {
      retro_spsc_write_end(&audio_st->pipe_ring, 0);
      return;
   }
   audio_st->sample_out             = (int16_t*)dst;
   audio_st->sample_out_cap         = span;
   audio_st->sample_lent            = true;
   audio_st->sample_lend_head       =
         retro_atomic_load_relaxed_size(&audio_st->pipe_ring.head);
   audio_st->sample_lend_rate_seq   =
         retro_atomic_load_relaxed_int(&audio_st->pipe_rate_seq);
   audio_st->sample_lend_format_seq =
         retro_atomic_load_relaxed_int(&audio_st->pipe_format_seq);
}

/* Ends the lend: the span is abandoned, and what it holds is kept in
 * the accumulator unless the publish took it. */
static void audio_driver_sample_unlend(audio_driver_state_t *audio_st,
      bool keep)
{
   if (keep)
      memcpy(audio_st->sample_accum, audio_st->sample_out,
            audio_st->data_ptr * sizeof(int16_t));
   retro_spsc_write_end(&audio_st->pipe_ring, 0);
   audio_st->sample_out     = audio_st->sample_accum;
   audio_st->sample_out_cap = AUDIO_SAMPLE_ACCUM_INT16S;
   audio_st->sample_lent    = false;
}
#endif

/**
 * audio_driver_sample_accum_flush:
 *
 * Hands everything the single-sample callback has accumulated to
 * recording and to audio_driver_flush(), then empties the accumulator.
 * Shared by the overflow guard in audio_driver_sample(), the frame-end
 * flush on the main thread and the post-callback flush on the audio
 * thread, so the three sites cannot drift apart in what they check.
 * The caller guarantees data_ptr > 0 and that it runs on the thread
 * that filled the accumulator.
 **/
static void audio_driver_sample_accum_flush(audio_driver_state_t *audio_st)
{
   /* Runs on the main thread from the frame end, or on the audio thread
    * for a core with its own audio callback; the snapshot is right for
    * both, the runloop's own flag word only for the first. */
   int snap                        = retro_atomic_load_acquire_int(
         &audio_st->runloop_snapshot);
   const int16_t *src              = audio_st->sample_accum;
#ifdef HAVE_THREADS
   if (audio_st->sample_lent)
   {
      /* Published in place only into the ring it was lent from, as it
       * was: anything that moved the head or changed the ring's rate or
       * format takes the samples through the accumulator. */
      if (     retro_atomic_load_relaxed_size(&audio_st->pipe_ring.head)
                  != audio_st->sample_lend_head
            ||    retro_atomic_load_relaxed_int(&audio_st->pipe_rate_seq)
               != audio_st->sample_lend_rate_seq
            ||    retro_atomic_load_relaxed_int(&audio_st->pipe_format_seq)
               != audio_st->sample_lend_format_seq
            || audio_st->pipe_float || audio_st->pipe_channels != 2)
         audio_driver_sample_unlend(audio_st, true);
      else
         src = audio_st->sample_out;
   }
#endif
   audio_driver_inline_settle(audio_st);
   audio_driver_record_push(audio_st, src,
         audio_st->data_ptr / 2, 2, AUDIO_LAYOUT_STEREO, false);

   if (!(    (snap & AUDIO_SNAP_PAUSED)
         ||  audio_driver_core_silenced()
         || AUDIO_OUTPUT_DOWN(AUDIO_FLAGS_GET(audio_st))
         || !(audio_st->output_samples_buf)))
      audio_driver_submit(audio_st,
            (snap & AUDIO_SNAP_SLOWMOTION)
                  ? audio_driver_snapshot_slowmotion(audio_st) : 1.0f,
            src, audio_st->data_ptr, false,
            (snap & AUDIO_SNAP_SLOWMOTION) ? true : false,
            (snap & AUDIO_SNAP_FASTMOTION) ? true : false, true);

#ifdef HAVE_THREADS
   if (audio_st->sample_lent)
      audio_driver_sample_unlend(audio_st, false);
#endif
   audio_st->data_ptr = 0;
}

/* The int16 batch's recording and submit, in its chunks. The caller has
 * checked for a suspended frame and an empty batch. Returns the frames
 * it took, counted: the batch callback tail-calls it, and clang keeps a
 * returned argument live across the call instead. Out of line, as the
 * budgets measure it, though the batch callback is its one caller. */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static size_t audio_driver_batch_submit(audio_driver_state_t *audio_st,
      int aflags, const int16_t *data, size_t frames)
{
   uint32_t runloop_flags;
   bool recording_push_audio      = false;
   bool flush_audio               = false;
   size_t frames_remaining        = frames;
   size_t frames_done             = 0;
   recording_state_t *record_st   = recording_state_get_ptr();
   float slowmotion_ratio;

   audio_driver_inline_settle(audio_st);

   runloop_flags                  = (uint32_t)retro_atomic_load_acquire_int(
         &audio_st->runloop_snapshot);
   slowmotion_ratio               = (runloop_flags & AUDIO_SNAP_SLOWMOTION)
         ? audio_driver_snapshot_slowmotion(audio_st) : 1.0f;
   flush_audio                    = !((runloop_flags & AUDIO_SNAP_PAUSED)
            ||  audio_driver_core_silenced()
            || AUDIO_OUTPUT_DOWN(aflags)
            || !(audio_st->output_samples_buf));
   recording_push_audio           = record_st->data
           && record_st->driver
           && record_st->driver->push_audio;

#ifdef HAVE_THREADS
   /* The ring takes the batch whole, as one publish. */
   if (aflags & AUDIO_FLAG_PIPELINE_THREADED)
   {
      if (recording_push_audio)
         audio_driver_record_push(audio_st, data, frames, 2, AUDIO_LAYOUT_STEREO, false);
      if (flush_audio)
         audio_driver_submit(audio_st, slowmotion_ratio, data,
               frames << 1, false,
               (runloop_flags & AUDIO_SNAP_SLOWMOTION) ? true : false,
               (runloop_flags & AUDIO_SNAP_FASTMOTION) ? true : false,
               true);
      return frames;
   }
#endif

   /* We want to run this loop at least once, so use a
    * do...while (do...while has only a single conditional
    * jump, as opposed to for and while which have a
    * conditional jump and an unconditional jump). Note,
    * however, that this is only relevant for compilers
    * that are poor at optimisation... */

   do
   {
      size_t frames_to_write =
            (frames_remaining > (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1))
                  ? (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1)
                  : frames_remaining;

      if (recording_push_audio)
         audio_driver_record_push(audio_st, data, frames_to_write, 2, AUDIO_LAYOUT_STEREO, false);

      if (flush_audio)
         audio_driver_submit(audio_st, slowmotion_ratio, data,
               frames_to_write << 1, false,
               (runloop_flags & AUDIO_SNAP_SLOWMOTION) ? true : false,
               (runloop_flags & AUDIO_SNAP_FASTMOTION) ? true : false,
               true);

      frames_remaining -= frames_to_write;
      frames_done      += frames_to_write;
      data             += frames_to_write << 1;
   } while (frames_remaining > 0);

   return frames_done;
}

/* Two of console 0's frames: room for a console a frame ahead of it */
static size_t audio_driver_session_frames(void)
{
   const struct retro_system_timing *timing =
         &video_state_get_ptr()->av_info.timing;

   if (timing->fps > 0.0 && timing->sample_rate > 0.0)
      return 2 * (size_t)ceil(timing->sample_rate / timing->fps);
   return 0;
}

void audio_driver_session_begin(unsigned consoles)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   size_t frames                  = audio_driver_session_frames();

   audio_st->session_mix          = frames
         ? (float*)calloc(frames * 2, sizeof(float)) : NULL;
   audio_st->session_mix_storage  = audio_st->session_mix;
   audio_st->session_mix_frames   = audio_st->session_mix ? frames : 0;
   audio_st->session_mix_capacity = audio_st->session_mix_frames;
   audio_st->session_mix_used     = 0;
   memset(audio_st->session_cursor, 0, sizeof(audio_st->session_cursor));
   audio_st->session_left_out     = 0;
   audio_st->session_consoles     = consoles;
   if (consoles >= 2)
      AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_SESSION);
}

/* Each submit needs one contiguous span. Reclaim a consumed prefix only
 * when a new batch would run off the end of the allocation. */
static INLINE void audio_driver_session_room(audio_driver_state_t *st,
      size_t end)
{
   if (st->session_mix != st->session_mix_storage &&
         st->session_mix > st->session_mix_storage +
               (st->session_mix_capacity - end) * 2)
   {
      memmove(st->session_mix_storage, st->session_mix,
            st->session_mix_used * 2 * sizeof(float));
      st->session_mix = st->session_mix_storage;
   }
}

/* The queued frames, cursors and left-out consoles are kept; a shrink
 * drops what lies past the new end, as the mix drops a console that
 * runs past it. The allocation only grows: a shrink, or a move back to
 * a size it has held, allocates nothing. */
void audio_driver_session_resize(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   size_t frames                  = audio_driver_session_frames();
   size_t had                     = audio_st->session_mix_frames;
   unsigned k;

   if (!frames || frames == had || !audio_st->session_mix)
      return;
   if (frames > audio_st->session_mix_capacity)
   {
      size_t offset = audio_st->session_mix - audio_st->session_mix_storage;
      float *mix = (float*)realloc(audio_st->session_mix_storage,
            frames * 2 * sizeof(float));
      if (!mix)
         return;
      audio_st->session_mix_storage  = mix;
      audio_st->session_mix          = mix + offset;
      audio_st->session_mix_capacity = frames;
   }
   if (audio_st->session_mix_used > frames)
      audio_st->session_mix_used = frames;
   for (k = 0; k < audio_st->session_consoles; k++)
      if (audio_st->session_cursor[k] > frames)
         audio_st->session_cursor[k] = frames;
   audio_st->session_mix_frames   = frames;
}

void audio_driver_session_end(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;

   AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_SESSION);
   audio_st->session_consoles     = 0;
   free(audio_st->session_mix_storage);
   audio_st->session_mix_storage  = NULL;
   audio_st->session_mix          = NULL;
   audio_st->session_mix_frames   = 0;
   audio_st->session_mix_capacity = 0;
   audio_st->session_mix_used     = 0;
   memset(audio_st->session_cursor, 0, sizeof(audio_st->session_cursor));
   audio_st->session_left_out     = 0;
}

void audio_driver_session_leave_out(unsigned console)
{
   if (console < AUDIO_SESSION_CONSOLES)
      audio_driver_st.session_left_out |= 1u << console;
}

/* A left-out console's cursor kept counting its frames, so it adds in
 * step with the others again */
void audio_driver_session_take_in(unsigned console)
{
   if (console < AUDIO_SESSION_CONSOLES)
      audio_driver_st.session_left_out &= ~(1u << console);
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* Every slot's samples while a session runs */
#define AUDIO_DRIVER_SESSION(audio_st) ((audio_st)->session_consoles >= 2)

/* A left-out console's frames are not heard but still counted, so
 * console 0's count goes out, as silence where nothing else adds. */
static size_t audio_driver_session_skip(audio_driver_state_t *audio_st,
      unsigned console, size_t frames)
{
   size_t room = audio_st->session_mix_frames
         - audio_st->session_cursor[console];

   size_t end = audio_st->session_cursor[console] + MIN(frames, room);
   if (end > audio_st->session_mix_used)
   {
      audio_driver_session_room(audio_st, end);
      memset(audio_st->session_mix + audio_st->session_mix_used * 2, 0,
            (end - audio_st->session_mix_used) * 2 * sizeof(float));
      audio_st->session_mix_used = end;
   }
   audio_st->session_cursor[console] = end;
   return frames;
}

/* Summed into the mix at the console's cursor, saturating as the synth
 * sum does; frames past the mix are dropped. Out of line, so a normal
 * launch's sample callbacks keep their size. */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static size_t audio_driver_session_add(audio_driver_state_t *audio_st,
      unsigned console, const int16_t *data, size_t frames)
{
   size_t cursor = audio_st->session_cursor[console];
   size_t n      = audio_st->session_mix_frames - cursor;
   float *mix;
   size_t i, overlap;

   if (audio_st->session_left_out & (1u << console))
      return audio_driver_session_skip(audio_st, console, frames);
   if (n > frames)
      n = frames;
   if (!n)
      return frames;
   audio_driver_session_room(audio_st, cursor + n);
   mix = audio_st->session_mix + cursor * 2;
   overlap = MIN(n, audio_st->session_mix_used - cursor);
   for (i = 0; i < overlap * 2; i++)
   {
      float v = mix[i] + data[i] * (1.0f / 32768.0f);
      if      (v >  1.0f) v =  1.0f;
      else if (v < -1.0f) v = -1.0f;
      mix[i] = v;
   }
   for (; i < n * 2; i++)
      mix[i] = data[i] * (1.0f / 32768.0f);
   if (n > overlap)
      audio_st->session_mix_used = cursor + n;
   audio_st->session_cursor[console] = cursor + n;
   return frames;
}

/* As audio_driver_session_add, from a float batch: summed as it is */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static size_t audio_driver_session_add_float(audio_driver_state_t *audio_st,
      unsigned console, const float *data, size_t frames)
{
   size_t cursor = audio_st->session_cursor[console];
   size_t n      = audio_st->session_mix_frames - cursor;
   float *mix;
   size_t i, overlap;

   if (audio_st->session_left_out & (1u << console))
      return audio_driver_session_skip(audio_st, console, frames);
   if (n > frames)
      n = frames;
   if (!n)
      return frames;
   audio_driver_session_room(audio_st, cursor + n);
   mix = audio_st->session_mix + cursor * 2;
   overlap = MIN(n, audio_st->session_mix_used - cursor);
   for (i = 0; i < overlap * 2; i++)
   {
      float v = mix[i] + data[i];
      if      (v >  1.0f) v =  1.0f;
      else if (v < -1.0f) v = -1.0f;
      mix[i] = v;
   }
   for (; i < n * 2; i++)
   {
      float v = 0.0f + data[i];
      if      (v >  1.0f) v =  1.0f;
      else if (v < -1.0f) v = -1.0f;
      mix[i] = v;
   }
   if (n > overlap)
      audio_st->session_mix_used = cursor + n;
   audio_st->session_cursor[console] = cursor + n;
   return frames;
}

/* Out of line: the pair's buffer would put a stack guard on every
 * sample of a normal launch. */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static void audio_driver_session_sample(audio_driver_state_t *audio_st,
      unsigned console, int16_t left, int16_t right)
{
   int16_t samples[2];
   samples[0] = left;
   samples[1] = right;
   audio_driver_session_add(audio_st, console, samples, 1);
}

#ifdef HAVE_REWIND
static void audio_driver_session_reverse(float *mix, size_t frames)
{
   float *lo = mix;
   float *hi = mix + (frames - 1) * 2;
   while (lo < hi)
   {
      float l = lo[0];
      float r = lo[1];
      lo[0]     = hi[0];
      lo[1]     = hi[1];
      hi[0]     = l;
      hi[1]     = r;
      lo       += 2;
      hi       -= 2;
   }
}
#endif

/* The mix's recording and submit, as audio_driver_batch_submit does an
 * int16 batch's, but float: the resampler takes it as it is. */
static void audio_driver_session_submit(audio_driver_state_t *audio_st,
      int aflags, const float *data, size_t frames)
{
   uint32_t runloop_flags         = (uint32_t)retro_atomic_load_acquire_int(
         &audio_st->runloop_snapshot);
   recording_state_t *record_st   = recording_state_get_ptr();
   float slowmotion_ratio         = (runloop_flags & AUDIO_SNAP_SLOWMOTION)
         ? audio_driver_snapshot_slowmotion(audio_st) : 1.0f;
   bool flush_audio               = !((runloop_flags & AUDIO_SNAP_PAUSED)
            ||  audio_driver_core_silenced()
            || AUDIO_OUTPUT_DOWN(aflags)
            || !(audio_st->output_samples_buf));
   bool recording_push_audio      = record_st->data
           && record_st->driver
           && record_st->driver->push_audio;
   size_t chunk                   = frames;

#ifdef HAVE_THREADS
   /* the ring takes it whole, as one publish */
   if (!(aflags & AUDIO_FLAG_PIPELINE_THREADED))
#endif
      chunk = AUDIO_CHUNK_SIZE_NONBLOCKING >> 1;
   audio_driver_inline_settle(audio_st);
   while (frames)
   {
      size_t n = frames > chunk ? chunk : frames;
      if (recording_push_audio)
         audio_driver_record_push(audio_st, data, n, 2,
               AUDIO_LAYOUT_STEREO, true);
      if (flush_audio)
         audio_driver_submit(audio_st, slowmotion_ratio, data, n << 1, true,
               (runloop_flags & AUDIO_SNAP_SLOWMOTION) ? true : false,
               (runloop_flags & AUDIO_SNAP_FASTMOTION) ? true : false,
               true);
      frames -= n;
      data   += n << 1;
   }
}

/* Console 0's frame count, through the batch's submit; a console
 * ahead of it keeps its surplus for the next iteration. A rewound frame
 * plays backwards, every console's sound at once. Out of line, so a
 * normal launch's frame end keeps its size. */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static void audio_driver_session_flush(audio_driver_state_t *audio_st)
{
   size_t n    = audio_st->session_cursor[0];
   size_t carry;
   unsigned k;

   if (!n)
      return;
#ifdef HAVE_REWIND
   if (state_manager_frame_is_reversed())
      audio_driver_session_reverse(audio_st->session_mix, n);
#endif
   audio_driver_session_submit(audio_st, AUDIO_FLAGS_GET(audio_st),
         audio_st->session_mix, n);
   carry = audio_st->session_mix_used - n;
   audio_st->session_mix_used = carry;
   if (!carry)
      audio_st->session_mix = audio_st->session_mix_storage;
   else
   {
      audio_st->session_mix += n * 2;
      /* Compact before mixing if another batch of this size won't fit. */
      audio_driver_session_room(audio_st, n + carry);
   }
   for (k = 0; k < audio_st->session_consoles; k++)
      audio_st->session_cursor[k] = audio_st->session_cursor[k] > n
            ? audio_st->session_cursor[k] - n : 0;
}
#endif

static void audio_driver_sample_inst(unsigned slot,
      int16_t left, int16_t right)
{
   audio_driver_state_t *audio_st  = &audio_driver_st;
   CORE_INSTANCE_PROBE("audio_sample", NULL, slot);
   if (AUDIO_FLAGS_GET(audio_st) & (AUDIO_FLAG_SUSPENDED | AUDIO_FLAG_SESSION))
   {
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      if (     AUDIO_DRIVER_SESSION(audio_st)
            && !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED))
         audio_driver_session_sample(audio_st,
               CORE_INSTANCE_SLOT_CONSOLE(slot), left, right);
#endif
      return;
   }
   if (!audio_st->sample_accum)
      return;
#ifdef HAVE_THREADS
   if (     !audio_st->data_ptr
         && (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_PIPELINE_THREADED))
      audio_driver_sample_lend(audio_st);
#endif
   audio_st->sample_out[audio_st->data_ptr++] = left;
   audio_st->sample_out[audio_st->data_ptr++] = right;

   /* Overflow guard only: the frame's audio is normally flushed as one
    * unit by audio_driver_frame_end() once retro_run() returns. */
   if (audio_st->data_ptr < audio_st->sample_out_cap)
      return;

   audio_driver_sample_accum_flush(audio_st);
}

void audio_driver_sample(int16_t left, int16_t right)
{
   audio_driver_sample_inst(CORE_INSTANCE_MAIN_SLOT, left, right);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static void audio_driver_sample_shadow(int16_t left, int16_t right)
{
   audio_driver_sample_inst(CORE_INSTANCE_SHADOW_SLOT, left, right);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define AUDIO_DRIVER_SAMPLE_CONSOLE(k) \
static void audio_driver_sample_console##k(int16_t left, int16_t right) \
{ \
   audio_driver_sample_inst(CORE_INSTANCE_CONSOLE_SLOT(k), left, right); \
}
CORE_INSTANCE_FOR_CONSOLES(AUDIO_DRIVER_SAMPLE_CONSOLE)
#endif

void audio_driver_frame_end(void)
{
   audio_driver_state_t *audio_st  = &audio_driver_st;

   audio_driver_publish_runloop();
#ifdef HAVE_AUDIOMIXER
   audio_driver_mixer_reap();
#endif
#ifdef HAVE_DSP_FILTER
   audio_driver_dsp_reap(audio_st);
#endif

   /* A core audio callback fills the accumulator on the audio thread and
    * audio_driver_callback() flushes it there; touching it here would
    * race that thread. The frame boundary itself is still this thread's
    * to measure - it is the only cadence fast-forward changes for a
    * callback core. */
   if (audio_st->callback.callback)
   {
      audio_driver_ff_callback_frame_end(audio_st);
      return;
   }

   /* A suspended frame (run-ahead, preemptive frames) produced nothing
    * and flushes nothing, so arming here would leave the flag to be
    * consumed by a mid-frame guard flush of the next audible frame and
    * that frame's own flush would then recompute a second time. */
   {
      int aflags = AUDIO_FLAGS_GET(audio_st);
      if (aflags & AUDIO_FLAG_SUSPENDED)
         return;

      /* The threaded pipeline samples its fill on the producer's first
       * publish after the frame end instead; see pipe_first_publish. */
      if (     (aflags & AUDIO_FLAG_CONTROL)
            && !(aflags & AUDIO_FLAG_PIPELINE_THREADED))
         audio_st->drc_pending = true;
   }

#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (AUDIO_DRIVER_SESSION(audio_st))
      audio_driver_session_flush(audio_st);
#endif
   if (audio_st->data_ptr)
      audio_driver_sample_accum_flush(audio_st);

#ifdef HAVE_THREADS
   /* Armed for the next frame, so after this one's flush. */
   retro_atomic_store_release_int(&audio_st->pipe_first_publish, 1);
#endif
   audio_driver_ff_frame_end(audio_st);
   audio_driver_pipeline_signal(audio_st);
}

static size_t audio_driver_sample_batch_inst(unsigned slot,
      const int16_t *data, size_t frames)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   int aflags                     = AUDIO_FLAGS_GET(audio_st);

   CORE_INSTANCE_PROBE("audio_batch", NULL, slot);
   if (aflags & (AUDIO_FLAG_SUSPENDED | AUDIO_FLAG_SESSION))
   {
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      if (     AUDIO_DRIVER_SESSION(audio_st)
            && !(aflags & AUDIO_FLAG_SUSPENDED))
         return audio_driver_session_add(audio_st,
               CORE_INSTANCE_SLOT_CONSOLE(slot), data, frames);
#endif
      return frames;
   }
   if (frames < 1)
      return frames;
   if (audio_st->data_ptr)
      audio_driver_sample_accum_flush(audio_st);
   return audio_driver_batch_submit(audio_st, aflags, data, frames);
}

size_t audio_driver_sample_batch(const int16_t *data, size_t frames)
{
   return audio_driver_sample_batch_inst(CORE_INSTANCE_MAIN_SLOT, data, frames);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static size_t audio_driver_sample_batch_shadow(const int16_t *data,
      size_t frames)
{
   return audio_driver_sample_batch_inst(CORE_INSTANCE_SHADOW_SLOT, data,
         frames);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define AUDIO_DRIVER_SAMPLE_BATCH_CONSOLE(k) \
static size_t audio_driver_sample_batch_console##k(const int16_t *data, \
      size_t frames) \
{ \
   return audio_driver_sample_batch_inst(CORE_INSTANCE_CONSOLE_SLOT(k), \
         data, frames); \
}
CORE_INSTANCE_FOR_CONSOLES(AUDIO_DRIVER_SAMPLE_BATCH_CONSOLE)
#endif

static size_t audio_driver_sample_batch_float_inst(unsigned slot,
      const float *data, size_t frames);

/* Multichannel batches use bounded native staging before the classic
 * stereo entry. Discrete layouts carry extras beside the front pair;
 * other layouts fold to stereo. */
static bool audio_driver_multi_fold_room(audio_driver_state_t *audio_st,
      size_t frames, size_t sample)
{
   /* The region is carved out of arena_float by
    * audio_driver_init_internal() at AUDIO_MULTI_FOLD_FRAMES frames;
    * callers slice to that bound, so this is a check, never a grow. */
   (void)sample;
   return audio_st->multi_fold && frames <= audio_st->multi_fold_frames;
}

static bool audio_driver_multi_layout_ok(unsigned channels, unsigned layout)
{
   return audio_layout_known(layout)
       && channels >= 1 && channels <= 8
       && audio_layout_channels(layout) == channels;
}

/* Whether a batch of this layout goes discretely: a device wider than
 * stereo, the front pair present (the pipeline is that pair), and no
 * threaded ring in between (it carries stereo). Otherwise the fold. */
static bool audio_driver_multi_discrete(audio_driver_state_t *audio_st, unsigned layout)
{
   /* A device wider than stereo takes the channels as they are; a
    * stereo device with headphone virtualisation on has a virtual 5.1
    * behind it, and the core's own channels belong in that rather
    * than the upmix's guess at one. Either way the front pair goes
    * through the pipeline and the rest beside it. */
   return ((audio_st->out_channels > 2)
          || audio_st->virtualize)
       && (layout & AUDIO_LAYOUT_STEREO) == AUDIO_LAYOUT_STEREO;
}

static INLINE bool audio_driver_pipe_widen_sparse(void *output, const void *input,
      size_t frames, unsigned channels, unsigned layout, bool floating)
{
   size_t f;
   uint8_t *dst = (uint8_t*)output;
   const uint8_t *src = (const uint8_t*)input;
   /* Preserve the source bits and clear only the absent speaker slots.
    * Ring spans can start at an unaligned byte offset. */
   if (channels == 2 && layout == AUDIO_LAYOUT_STEREO)
   {
#if defined(__SSE2__) && AUDIO_PIPE_CANON_CHANNELS == 11
      if (audio_upmix_simd_enabled)
      {
         /* A narrow load zeroes the rest of the vector. Overlap only
          * zero lanes at the end of each eleven-channel frame. */
         const __m128i zero = _mm_setzero_si128();
         if (floating)
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
               __m128i pair = _mm_loadl_epi64((const __m128i*)(src + f * 8));
               _mm_storeu_si128((__m128i*)out, pair);
               _mm_storeu_si128((__m128i*)(out + 16), zero);
               _mm_storeu_si128((__m128i*)(out + 28), zero);
            }
         else
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
               int32_t pair;
               memcpy(&pair, src + f * 4, sizeof(pair));
               _mm_storeu_si128((__m128i*)out, _mm_cvtsi32_si128(pair));
               _mm_storel_epi64((__m128i*)(out + 14), zero);
            }
         return true;
      }
#endif
      if (floating)
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
            memcpy(out, src + f * 2 * sizeof(float), 2 * sizeof(float));
            memset(out + 2 * sizeof(float), 0, (AUDIO_PIPE_CANON_CHANNELS - 2) * sizeof(float));
         }
      else
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
            memcpy(out, src + f * 2 * sizeof(int16_t), 2 * sizeof(int16_t));
            memset(out + 2 * sizeof(int16_t), 0, (AUDIO_PIPE_CANON_CHANNELS - 2) * sizeof(int16_t));
         }
      return true;
   }
   if (channels == 3 && (layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER) ||
                         layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY)))
   {
      /* The third sample occupies either center or LFE. Preserve its
       * bits directly, including when a ring span is unaligned. */
      unsigned third = (layout & AUDIO_SPEAKER_FRONT_CENTER) ? 2 : 3;
#if defined(__SSE2__) && AUDIO_PIPE_CANON_CHANNELS == 11
      if (audio_upmix_simd_enabled)
      {
         if (floating)
         {
            __m128i shift = _mm_cvtsi32_si128((third - 2) * 32);
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * 44;
               const uint8_t *in = src + f * 12;
               __m128i front = _mm_loadl_epi64((const __m128i*)in);
               uint32_t extra;
               memcpy(&extra, in + 8, 4);
               front = _mm_unpacklo_epi64(front,
                     _mm_sll_epi64(_mm_cvtsi32_si128(extra), shift));
               _mm_storeu_si128((__m128i*)out, front);
               _mm_storeu_si128((__m128i*)(out + 16), _mm_setzero_si128());
               _mm_storeu_si128((__m128i*)(out + 28), _mm_setzero_si128());
            }
         }
         else
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * 22;
               const uint8_t *in = src + f * 6;
               uint32_t stereo;
               uint16_t extra;
               memcpy(&stereo, in, sizeof(stereo));
               memcpy(&extra, in + 4, sizeof(extra));
               _mm_storeu_si128((__m128i*)out, _mm_unpacklo_epi32(
                        _mm_cvtsi32_si128(stereo),
                        _mm_cvtsi32_si128((uint32_t)extra << ((third - 2) * 16))));
               memset(out + 14, 0, 8);
            }
         return true;
      }
#endif
      if (floating)
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
            const uint8_t *in = src + f * 3 * sizeof(float);
            memcpy(out, in, 2 * sizeof(float));
            memset(out + 2 * sizeof(float), 0, (AUDIO_PIPE_CANON_CHANNELS - 2) * sizeof(float));
            memcpy(out + third * sizeof(float), in + 2 * sizeof(float), sizeof(float));
         }
      else
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
            const uint8_t *in = src + f * 3 * sizeof(int16_t);
            memcpy(out, in, 2 * sizeof(int16_t));
            memset(out + 2 * sizeof(int16_t), 0, (AUDIO_PIPE_CANON_CHANNELS - 2) * sizeof(int16_t));
            memcpy(out + third * sizeof(int16_t), in + 2 * sizeof(int16_t), sizeof(int16_t));
         }
      return true;
   }
   if (channels == 5 && (layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY)
            || layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY)))
   {
      /* 5.0 skips LFE. The final pair goes to back or side speakers. */
      unsigned pair = (layout & AUDIO_SPEAKER_BACK_LEFT) ? 4 : 9;
#if defined(__SSE2__) && AUDIO_PIPE_CANON_CHANNELS == 11
      if (audio_upmix_simd_enabled)
      {
         if (floating)
         {
            /* Choose the pair position once, even without loop unswitching. */
            if (pair == 4)
               for (f = 0; f < frames; f++)
               {
                  uint8_t *out = dst + f * 44;
                  const uint8_t *in = src + f * 20;
                  __m128i front = _mm_loadu_si128((const __m128i*)in);
                  __m128i rear = _mm_loadl_epi64((const __m128i*)(in + 12));
                  _mm_storeu_si128((__m128i*)out,
                        _mm_and_si128(front, _mm_set_epi32(0, -1, -1, -1)));
                  _mm_storeu_si128((__m128i*)(out + 16), rear);
                  _mm_storeu_si128((__m128i*)(out + 28), _mm_setzero_si128());
               }
            else
               for (f = 0; f < frames; f++)
               {
                  uint8_t *out = dst + f * 44;
                  const uint8_t *in = src + f * 20;
                  __m128i front = _mm_loadu_si128((const __m128i*)in);
                  __m128i rear = _mm_loadl_epi64((const __m128i*)(in + 12));
                  _mm_storeu_si128((__m128i*)out,
                        _mm_and_si128(front, _mm_set_epi32(0, -1, -1, -1)));
                  _mm_storeu_si128((__m128i*)(out + 16), _mm_setzero_si128());
                  _mm_storeu_si128((__m128i*)(out + 28), _mm_slli_si128(rear, 8));
               }
         }
         else
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * 22;
               const uint8_t *in = src + f * 10;
               /* The zero store clears the extra sample in the LFE slot. */
               memcpy(out, in, 8);
               _mm_storeu_si128((__m128i*)(out + 6), _mm_setzero_si128());
               memcpy(out + pair * 2, in + 6, 4);
            }
         return true;
      }
#endif
      if (floating)
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
            const uint8_t *in = src + f * 5 * sizeof(float);
            memcpy(out, in, 3 * sizeof(float));
            memset(out + 3 * sizeof(float), 0,
                  (AUDIO_PIPE_CANON_CHANNELS - 3) * sizeof(float));
            memcpy(out + pair * sizeof(float), in + 3 * sizeof(float), 2 * sizeof(float));
         }
      else
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
            const uint8_t *in = src + f * 5 * sizeof(int16_t);
            memcpy(out, in, 3 * sizeof(int16_t));
            memset(out + 3 * sizeof(int16_t), 0,
                  (AUDIO_PIPE_CANON_CHANNELS - 3) * sizeof(int16_t));
            memcpy(out + pair * sizeof(int16_t), in + 3 * sizeof(int16_t), 2 * sizeof(int16_t));
         }
      return true;
   }
   if (channels == 7 && layout == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY))
   {
      /* 7.0 has no LFE. Keep the back and side pairs in their own slots. */
#if defined(__SSE2__) && AUDIO_PIPE_CANON_CHANNELS == 11
      if (audio_upmix_simd_enabled)
      {
         /* Load one extra back sample with the front triplet and mask
          * it out. Overlap the last two stores only in silent slots. */
         if (floating)
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * 44;
               const uint8_t *in = src + f * 28;
               __m128i front = _mm_loadu_si128((const __m128i*)in);
               __m128i back = _mm_loadl_epi64((const __m128i*)(in + 12));
               __m128i sides = _mm_loadl_epi64((const __m128i*)(in + 20));
               _mm_storeu_si128((__m128i*)out,
                     _mm_and_si128(front, _mm_set_epi32(0, -1, -1, -1)));
               _mm_storeu_si128((__m128i*)(out + 16), back);
               _mm_storeu_si128((__m128i*)(out + 28), _mm_slli_si128(sides, 8));
            }
         else
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * 22;
               const uint8_t *in = src + f * 14;
               __m128i front = _mm_loadl_epi64((const __m128i*)in);
               __m128i back = _mm_loadl_epi64((const __m128i*)(in + 6));
               uint32_t sides;
               uint64_t tail;
               memcpy(&sides, in + 10, sizeof(sides));
               tail = (uint64_t)sides << 32;
               _mm_storeu_si128((__m128i*)out, _mm_and_si128(
                        _mm_unpacklo_epi64(front, back), _mm_set_epi32(0, -1, 65535, -1)));
               memcpy(out + 14, &tail, sizeof(tail));
            }
         return true;
      }
#endif
      if (floating)
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
            const uint8_t *in = src + f * 7 * sizeof(float);
            memcpy(out, in, 3 * sizeof(float));
            memset(out + 3 * sizeof(float), 0, 6 * sizeof(float));
            memcpy(out + 4 * sizeof(float), in + 3 * sizeof(float), 2 * sizeof(float));
            memcpy(out + 9 * sizeof(float), in + 5 * sizeof(float), 2 * sizeof(float));
         }
      else
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
            const uint8_t *in = src + f * 7 * sizeof(int16_t);
            memcpy(out, in, 3 * sizeof(int16_t));
            memset(out + 3 * sizeof(int16_t), 0, 6 * sizeof(int16_t));
            memcpy(out + 4 * sizeof(int16_t), in + 3 * sizeof(int16_t), 2 * sizeof(int16_t));
            memcpy(out + 9 * sizeof(int16_t), in + 5 * sizeof(int16_t), 2 * sizeof(int16_t));
         }
      return true;
   }
   if (channels == 4 && layout == AUDIO_LAYOUT_QUAD)
   {
#if defined(__SSE2__) && AUDIO_PIPE_CANON_CHANNELS == 11
      if (audio_upmix_simd_enabled)
      {
         /* Leave center and LFE silent between the front and back pairs.
          * The final store overlaps only silent slots. */
         const __m128i zero = _mm_setzero_si128();
         if (floating)
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
               const uint8_t *in = src + f * 4 * sizeof(float);
               __m128i front = _mm_loadl_epi64((const __m128i*)in);
               __m128i back = _mm_loadl_epi64((const __m128i*)(in + 8));
               _mm_storeu_si128((__m128i*)out, front);
               _mm_storeu_si128((__m128i*)(out + 16), back);
               _mm_storeu_si128((__m128i*)(out + 28), zero);
            }
         else
         {
            for (f = 0; f + 2 <= frames; f += 2)
            {
               uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
               __m128i pairs = _mm_loadu_si128((const __m128i*)(src + f * 8));
               _mm_storeu_si128((__m128i*)out, _mm_unpacklo_epi32(pairs, zero));
               _mm_storel_epi64((__m128i*)(out + 14), zero);
               _mm_storeu_si128((__m128i*)(out + 22), _mm_unpackhi_epi32(pairs, zero));
               _mm_storel_epi64((__m128i*)(out + 36), zero);
            }
            if (f < frames)
            {
               uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
               __m128i pairs = _mm_loadl_epi64((const __m128i*)(src + f * 8));
               _mm_storeu_si128((__m128i*)out, _mm_unpacklo_epi32(pairs, zero));
               _mm_storel_epi64((__m128i*)(out + 14), zero);
            }
         }
         return true;
      }
#endif
      if (floating)
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
            const uint8_t *in = src + f * 4 * sizeof(float);
            memcpy(out, in, 2 * sizeof(float));
            memset(out + 2 * sizeof(float), 0, 2 * sizeof(float));
            memcpy(out + 4 * sizeof(float), in + 2 * sizeof(float), 2 * sizeof(float));
            memset(out + 6 * sizeof(float), 0, 5 * sizeof(float));
         }
      else
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
            const uint8_t *in = src + f * 4 * sizeof(int16_t);
            memcpy(out, in, 2 * sizeof(int16_t));
            memset(out + 2 * sizeof(int16_t), 0, 2 * sizeof(int16_t));
            memcpy(out + 4 * sizeof(int16_t), in + 2 * sizeof(int16_t), 2 * sizeof(int16_t));
            memset(out + 6 * sizeof(int16_t), 0, 5 * sizeof(int16_t));
         }
      return true;
   }
   if (channels == 6 && layout == AUDIO_LAYOUT_5POINT1_SURROUND)
   {
#if defined(__SSE2__) && AUDIO_PIPE_CANON_CHANNELS == 11
      if (audio_upmix_simd_enabled)
      {
         /* Right-align the side pair in the final store so the overlap
          * falls entirely within the five silent slots. */
         if (floating)
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
               const uint8_t *in = src + f * 6 * sizeof(float);
               __m128i front = _mm_loadu_si128((const __m128i*)in);
               __m128i sides = _mm_loadl_epi64((const __m128i*)(in + 16));
               _mm_storeu_si128((__m128i*)out, front);
               _mm_storeu_si128((__m128i*)(out + 16), _mm_setzero_si128());
               _mm_storeu_si128((__m128i*)(out + 28), _mm_slli_si128(sides, 8));
            }
         else
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
               const uint8_t *in = src + f * 6 * sizeof(int16_t);
               __m128i front = _mm_loadl_epi64((const __m128i*)in);
               uint32_t pair;
               uint64_t sides;
               memcpy(&pair, in + 8, sizeof(pair));
               sides = (uint64_t)pair << 32;
               _mm_storeu_si128((__m128i*)out, front);
               memcpy(out + 14, &sides, sizeof(sides));
            }
         return true;
      }
#endif
      if (floating)
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
            const uint8_t *in = src + f * 6 * sizeof(float);
            memcpy(out, in, 4 * sizeof(float));
            memset(out + 4 * sizeof(float), 0, 5 * sizeof(float));
            memcpy(out + 9 * sizeof(float), in + 4 * sizeof(float), 2 * sizeof(float));
         }
      else
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
            const uint8_t *in = src + f * 6 * sizeof(int16_t);
            memcpy(out, in, 4 * sizeof(int16_t));
            memset(out + 4 * sizeof(int16_t), 0, 5 * sizeof(int16_t));
            memcpy(out + 9 * sizeof(int16_t), in + 4 * sizeof(int16_t), 2 * sizeof(int16_t));
         }
      return true;
   }
   return false;
}

static INLINE bool audio_driver_pipe_widen_prefix(void *output, const void *input,
      size_t frames, unsigned channels, unsigned layout, bool floating)
{
   size_t f;
   uint8_t *dst = (uint8_t*)output;
   const uint8_t *src = (const uint8_t*)input;
   if (!((channels == 6 && layout == AUDIO_LAYOUT_5POINT1)
            || (channels == 8 && layout == AUDIO_LAYOUT_7POINT1)))
      return audio_driver_pipe_widen_sparse(output, input, frames, channels, layout, floating);
#if defined(__SSE2__) && AUDIO_PIPE_CANON_CHANNELS == 11
   if (audio_upmix_simd_enabled)
   {
      /* Both layouts share the first six slots. Only 7.1 has a side
       * pair in the final two slots. Overlap stores in silent lanes. */
      if (floating)
      {
         if (channels == 6)
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
               const uint8_t *in = src + f * 6 * sizeof(float);
               __m128i front = _mm_loadu_si128((const __m128i*)in);
               __m128i back = _mm_loadl_epi64((const __m128i*)(in + 16));
               _mm_storeu_si128((__m128i*)out, front);
               _mm_storeu_si128((__m128i*)(out + 16), back);
               _mm_storeu_si128((__m128i*)(out + 28), _mm_setzero_si128());
            }
         else
            for (f = 0; f < frames; f++)
            {
               uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
               const uint8_t *in = src + f * 8 * sizeof(float);
               __m128i front = _mm_loadu_si128((const __m128i*)in);
               __m128i back = _mm_loadl_epi64((const __m128i*)(in + 16));
               __m128i sides = _mm_loadl_epi64((const __m128i*)(in + 24));
               _mm_storeu_si128((__m128i*)out, front);
               _mm_storeu_si128((__m128i*)(out + 16), back);
               _mm_storeu_si128((__m128i*)(out + 28), _mm_slli_si128(sides, 8));
            }
      }
      else if (channels == 8)
         for (f = 0; f < frames; f++)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
            __m128i frame = _mm_loadu_si128((const __m128i*)(src + f * 16));
            __m128i prefix = _mm_and_si128(frame, _mm_set_epi32(0, -1, -1, -1));
            uint32_t pair;
            uint64_t sides;
            memcpy(&pair, src + f * 16 + 12, sizeof(pair));
            sides = (uint64_t)pair << 32;
            _mm_storeu_si128((__m128i*)out, prefix);
            memcpy(out + 14, &sides, sizeof(sides));
         }
      else
      {
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#pragma GCC unroll 2
#endif
         for (f = 0; f + 2 <= frames; f += 2)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
            const uint8_t *in = src + f * 12;
            __m128i a = _mm_loadu_si128((const __m128i*)in);
            __m128i b = _mm_loadu_si128((const __m128i*)(in + 8));
            _mm_storeu_si128((__m128i*)out, _mm_srli_si128(_mm_slli_si128(a, 4), 4));
            _mm_storel_epi64((__m128i*)(out + 14), _mm_setzero_si128());
            _mm_storeu_si128((__m128i*)(out + 22), _mm_srli_si128(b, 4));
            _mm_storel_epi64((__m128i*)(out + 36), _mm_setzero_si128());
         }
         if (f < frames)
         {
            uint8_t *out = dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
            memcpy(out, src + f * 12, 12);
            memset(out + 12, 0, 10);
         }
      }
      return true;
   }
#endif
   if (floating)
   {
      if (channels == 6)
         for (f = 0; f < frames; f++)
         {
            memcpy(dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float), src + f * 6 * sizeof(float), 6 * sizeof(float));
            memset(dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float) + 6 * sizeof(float), 0, 5 * sizeof(float));
         }
      else
         for (f = 0; f < frames; f++)
         {
            memcpy(dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float), src + f * 8 * sizeof(float), 6 * sizeof(float));
            memset(dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(float) + 6 * sizeof(float), 0, 3 * sizeof(float));
            memcpy(dst + (f * AUDIO_PIPE_CANON_CHANNELS + 9) * sizeof(float), src + (f * 8 + 6) * sizeof(float), 2 * sizeof(float));
         }
   }
   else
   {
      if (channels == 6)
         for (f = 0; f < frames; f++)
         {
            memcpy(dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t), src + f * 6 * sizeof(int16_t), 6 * sizeof(int16_t));
            memset(dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t) + 6 * sizeof(int16_t), 0, 5 * sizeof(int16_t));
         }
      else
         for (f = 0; f < frames; f++)
         {
            memcpy(dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t), src + f * 8 * sizeof(int16_t), 6 * sizeof(int16_t));
            memset(dst + f * AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t) + 6 * sizeof(int16_t), 0, 3 * sizeof(int16_t));
            memcpy(dst + (f * AUDIO_PIPE_CANON_CHANNELS + 9) * sizeof(int16_t), src + (f * 8 + 6) * sizeof(int16_t), 2 * sizeof(int16_t));
         }
   }
   return true;
}

/* On the threaded pipeline the ring carries the canonical wide frame
 * for a core that negotiated before the driver came up: the batch is
 * built into it - a slot per speaker bit, FL and FR first, the rest
 * zero - and published, with its layout beside it for the consumer.
 * Returns true when the batch was taken; false to fold it instead. */
static bool audio_driver_multi_pipe(audio_driver_state_t *audio_st,
      const void *data, size_t frames, unsigned channels, unsigned layout, bool is_float)
{
   uint32_t runloop_flags;
   if (!audio_st->pipe_threaded || audio_st->pipe_channels != AUDIO_PIPE_CANON_CHANNELS)
      return false;
#ifdef HAVE_REWIND
   /* played in reverse, the frames go to the rewind buffer through
    * the classic entry's fold */
   if (state_manager_frame_is_reversed())
      return false;
#endif
   /* Discard before recording or publishing source samples. */
   {
      int aflags = AUDIO_FLAGS_GET(audio_st);
      if (aflags & AUDIO_FLAG_SUSPENDED)
         return true;
      if (audio_st->float_gate && audio_st->float_gate())
         return true;
      runloop_flags = (uint32_t)retro_atomic_load_acquire_int(
            &audio_st->runloop_snapshot);
      audio_driver_record_push(audio_st, data, frames, channels, layout, is_float);
      if (      (runloop_flags & AUDIO_SNAP_PAUSED)
            ||  audio_driver_core_silenced()
            || AUDIO_OUTPUT_DOWN(aflags)
            || !audio_st->output_samples_buf)
         return true;
   }
   audio_st->pipe_layout = layout;
   audio_driver_submit_width(audio_st,
         (runloop_flags & AUDIO_SNAP_SLOWMOTION)
               ? audio_driver_snapshot_slowmotion(audio_st) : 1.0f,
         data, frames * channels, is_float,
         (runloop_flags & AUDIO_SNAP_SLOWMOTION) ? true : false,
         (runloop_flags & AUDIO_SNAP_FASTMOTION) ? true : false, true,
         channels);
   return true;
}

static INLINE void audio_gather_fronts_s16(int16_t *fronts,
      const int16_t *data, unsigned channels, size_t frames)
{
   size_t f;
#ifdef __SSE2__
   if (audio_upmix_simd_enabled && channels == 4)
   {
      for (f = 0; f + 3 < frames; f += 4)
         _mm_storeu_si128((__m128i*)(fronts + 2 * f),
               audio_quad_pairs(data + 4 * f, false));
      for (; f < frames; f++)
         memcpy(fronts + 2 * f, data + 4 * f, 2 * sizeof(*fronts));
      return;
   }
   if (audio_upmix_simd_enabled && channels == 6)
   {
      /* Four 5.1 frames span three vectors. Treat each stereo pair
       * as a 32-bit lane and gather lanes 0, 3, 6 and 9. */
      for (f = 0; f + 3 < frames; f += 4)
      {
         const int16_t *p = data + 6 * f;
         __m128 a = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)p));
         __m128 b = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)(p + 8)));
         __m128 c = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)(p + 16)));
         __m128 last = _mm_shuffle_ps(b, c, _MM_SHUFFLE(1, 1, 2, 2));
         __m128 pairs = _mm_shuffle_ps(a, last, _MM_SHUFFLE(2, 0, 3, 0));
         _mm_storeu_si128((__m128i*)(fronts + 2 * f), _mm_castps_si128(pairs));
      }
      for (; f < frames; f++)
         memcpy(fronts + 2 * f, data + 6 * f, 2 * sizeof(*fronts));
      return;
   }
   if (audio_upmix_simd_enabled)
   {
      audio_gather_pcm_pairs_sse2((uint8_t*)fronts, (const uint8_t*)data,
            channels * sizeof(*data), frames);
      return;
   }
#endif
   for (f = 0; f < frames; f++)
   {
      fronts[2 * f]     = data[f * channels];
      fronts[2 * f + 1] = data[f * channels + 1];
   }
}

static bool audio_driver_inline_multi(audio_driver_state_t *audio_st,
      const void *data, size_t frames, unsigned channels, unsigned layout, bool floating)
{
   struct audio_inline_transport *t = audio_st->inline_transport;
   uint32_t flags;
   size_t done = 0, frame = channels * (floating ? sizeof(float) : sizeof(int16_t));
   float ratio = 1.0f;
   if (audio_st->pipe_threaded || !t || t->channels <= 2 || floating != t->floating
         || (layout & AUDIO_LAYOUT_STEREO) != AUDIO_LAYOUT_STEREO)
      return false;
#ifdef HAVE_REWIND
   if (state_manager_frame_is_reversed()) return false;
#endif
   if (audio_st->float_gate && audio_st->float_gate()) return true;
   audio_driver_record_push(audio_st, data, frames, channels, layout, floating);
   flags = (uint32_t)retro_atomic_load_acquire_int(&audio_st->runloop_snapshot);
   if (flags & AUDIO_SNAP_SLOWMOTION)
      ratio = audio_driver_snapshot_slowmotion(audio_st);
   if ((flags & AUDIO_SNAP_PAUSED) || audio_driver_core_silenced()
         || AUDIO_OUTPUT_DOWN(AUDIO_FLAGS_GET(audio_st))
         || !audio_st->output_samples_buf) return true;
   if (!audio_driver_inline_claim(audio_st))
      return true;
   audio_driver_arm_resume(audio_st);
   while (done < frames)
   {
      size_t n = frames - done;
      bool slow = (flags & AUDIO_SNAP_SLOWMOTION) != 0;
      bool fast = (flags & AUDIO_SNAP_FASTMOTION) != 0;
      if (n > (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1)) n = AUDIO_CHUNK_SIZE_NONBLOCKING >> 1;
      {
         const uint8_t *src = (const uint8_t*)data + done * frame;
         if (!audio_driver_inline_process(audio_st, ratio, src, n, floating, slow, fast, layout, channels))
            audio_driver_inline_render(audio_st, src, n, layout, channels, ratio, slow, fast);
      }
      done += n;
   }
   audio_driver_inline_release(audio_st);
   return true;
}

#ifdef HAVE_REWIND
/* Cached multichannel callbacks cannot be swapped by the state manager. */
static size_t audio_driver_multi_rewind(unsigned slot,
      audio_driver_state_t *audio_st,
      const void *data, size_t frames, unsigned channels, unsigned layout,
      bool floating)
{
   bool output_float = audio_st->core_float && audio_st->rewind_buf_f;
   size_t n;
   void *dst;
   if ((AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED)
         || (audio_st->float_gate && audio_st->float_gate()))
      return frames;
   if (layout == AUDIO_LAYOUT_STEREO)
      return floating
         ? audio_driver_sample_batch_float_inst(slot, (const float*)data, frames)
         : audio_driver_sample_batch_rewind((const int16_t*)data, frames);
   n = MIN(frames, audio_st->rewind_ptr / 2);
   if (!n)
      return frames;
   if (floating)
      audio_driver_inline_settle(audio_st);
   audio_st->rewind_ptr -= n * 2;
   dst = output_float ? (void*)(audio_st->rewind_buf_f + audio_st->rewind_ptr)
         : (void*)(audio_st->rewind_buf + audio_st->rewind_ptr);
   audio_downmix_rewind(dst, output_float, data, floating, n, layout, channels);
   return frames;
}
#endif

static size_t audio_driver_record_multi(unsigned slot,
      audio_driver_state_t *audio_st,
      const void *data, size_t frames, unsigned channels, uint32_t layout,
      bool floating, bool split_fronts)
{
   struct audio_record_source source;
   struct audio_record_source *previous = audio_st->record_source;
   size_t taken;
   source.data = data;
   source.frames = frames;
   source.channels = channels;
   source.layout = layout;
   source.floating = floating;
   source.borrow_extras = false;
   /* A classic flush can gather directly into the float input.
    * A transport may consume stereo before the flush sees it. */
   source.borrow_fronts = false;
   if (split_fronts)
   {
      if (audio_st->inline_transport ||
            (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_PIPELINE_THREADED))
      {
         if (floating)
            audio_gather_pair_f32((float*)audio_st->multi_fold,
                  (const float*)data, channels, frames);
         else
            audio_gather_fronts_s16((int16_t*)audio_st->multi_fold,
                  (const int16_t*)data, channels, frames);
      }
      else
         source.borrow_fronts = true;
   }
   audio_st->record_source = &source;
   taken = floating
      ? audio_driver_sample_batch_float_inst(slot,
            (const float*)audio_st->multi_fold, frames)
      : audio_driver_sample_batch_inst(slot,
            (const int16_t*)audio_st->multi_fold, frames);
   if (source.borrow_extras)
      audio_st->extra.out_frames = 0;
   audio_st->record_source = previous;
   return taken;
}

#ifdef HAVE_THREADS
/* The fold under the threaded pipeline into a stereo ring: the core's
 * frames go into the ring folded in one pass, with what the classic
 * entries do around a publish. The recorder takes the core's own
 * layout, as it does through audio_driver_record_multi(). */
static size_t audio_driver_multi_fold_publish(audio_driver_state_t *audio_st,
      const void *data, size_t frames, unsigned channels, unsigned layout,
      bool floating)
{
   recording_state_t *record_st = recording_state_get_ptr();
   uint32_t runloop_flags       = (uint32_t)retro_atomic_load_acquire_int(
         &audio_st->runloop_snapshot);
   float slowmotion_ratio       = (runloop_flags & AUDIO_SNAP_SLOWMOTION)
      ? audio_driver_snapshot_slowmotion(audio_st) : 1.0f;
   bool recording               = record_st->data && record_st->driver
      && record_st->driver->push_audio;
   bool flush_audio             = !((runloop_flags & AUDIO_SNAP_PAUSED)
         || audio_driver_core_silenced()
         || AUDIO_OUTPUT_DOWN(AUDIO_FLAGS_GET(audio_st))
         || !audio_st->output_samples_buf);
   /* Netplay's interception, for the float entry it cannot swap */
   if (floating && audio_st->float_gate && audio_st->float_gate())
      return frames;
   if (recording)
      audio_driver_record_push(audio_st, data, frames, channels, layout, floating);
   if (flush_audio)
   {
      if (audio_st->pipe_channels > 2)
         audio_st->pipe_layout   = AUDIO_LAYOUT_STEREO;
      audio_st->pipe_fold_layout = layout;
      audio_driver_submit_width(audio_st, slowmotion_ratio, data,
            frames * channels, floating,
            (runloop_flags & AUDIO_SNAP_SLOWMOTION) ? true : false,
            (runloop_flags & AUDIO_SNAP_FASTMOTION) ? true : false,
            true, channels);
      audio_st->pipe_fold_layout = 0;
   }
   return frames;
}
#endif

static size_t audio_driver_sample_batch_multi_int16_inst(
      unsigned slot, const int16_t *data, size_t frames,
      unsigned channels, unsigned layout)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   CORE_INSTANCE_PROBE("audio_multi_int16", NULL, slot);
   if (!data || !audio_driver_multi_layout_ok(channels, layout))
      return 0;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (AUDIO_DRIVER_SESSION(audio_st))
      return (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED) ? frames
         : audio_driver_session_skip(audio_st,
               CORE_INSTANCE_SLOT_CONSOLE(slot), frames);
#endif
   audio_st->core_layout = layout;
#ifdef HAVE_REWIND
   if (state_manager_frame_is_reversed())
      return audio_driver_multi_rewind(slot, audio_st, data, frames, channels, layout, false);
#endif
   if (layout == AUDIO_LAYOUT_STEREO)
      return audio_driver_sample_batch_inst(slot, data, frames);
   if (!frames)
      return 0;
   audio_driver_inline_settle(audio_st);
   if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED)
      return frames;
   if (audio_st->data_ptr)
      audio_driver_sample_accum_flush(audio_st);
   if (audio_st->inline_transport
         && audio_driver_inline_multi(audio_st, data, frames, channels, layout, false))
      return frames;
   if (audio_driver_multi_discrete(audio_st, layout))
   {
      if (!audio_st->pipe_threaded)
      {
         size_t done = 0;
         while (done < frames)
         {
            size_t n = frames - done, taken;
            if (n > (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1))
               n = AUDIO_CHUNK_SIZE_NONBLOCKING >> 1;
            if (!audio_driver_multi_fold_room(audio_st, n, sizeof(int16_t)))
               return done;
            /* Extras are consumed by one stereo flush, not a whole batch.
             * Sized for the largest once, so no later batch allocates. */
            audio_st->extra.pending = audio_driver_extra_prepare_input(audio_st,
                  channels - 2, layout & ~AUDIO_LAYOUT_STEREO,
                  AUDIO_CHUNK_SIZE_NONBLOCKING >> 1, false,
                  audio_driver_mixer_use_s16(false), true);
            audio_st->extra.in_frames = n;
            if (!audio_st->extra.pending)
               audio_downmix_s16((int16_t*)audio_st->multi_fold,
                     data + done * channels, n, layout, channels);
            taken = audio_driver_record_multi(slot, audio_st, data + done * channels,
               n, channels, layout, false, audio_st->extra.pending);
            audio_st->extra.pending = false;
            done += taken;
            if (taken < n) break;
         }
         return done;
      }
      if (audio_driver_multi_pipe(audio_st, data, frames, channels, layout, false))
         return frames;
   }
#ifdef HAVE_THREADS
   if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_PIPELINE_THREADED)
      return audio_driver_multi_fold_publish(audio_st, data, frames,
            channels, layout, false);
#endif
   {
      size_t done = 0;
      /* The flush folds where it converts to float, and makes the fold
       * in the staging for a reader of the int16 */
      while (done < frames)
      {
         size_t n = frames - done, taken;
         if (n > (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1))
            n = AUDIO_CHUNK_SIZE_NONBLOCKING >> 1;
         if (!audio_driver_multi_fold_room(audio_st, n, sizeof(int16_t)))
            return done;
         audio_st->fold_src      = data + done * channels;
         audio_st->fold_dst      = audio_st->multi_fold;
         audio_st->fold_channels = channels;
         audio_st->fold_layout   = layout;
         taken = audio_driver_record_multi(slot, audio_st, data + done * channels,
               n, channels, layout, false, false);
         audio_st->fold_src = NULL;
         done += taken;
         if (taken < n) break;
      }
      return done;
   }
}

static size_t audio_driver_sample_batch_multi_float_inst(
      unsigned slot, const float *data, size_t frames,
      unsigned channels, unsigned layout)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   CORE_INSTANCE_PROBE("audio_multi_float", NULL, slot);
   if (!data || !audio_driver_multi_layout_ok(channels, layout))
      return 0;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (AUDIO_DRIVER_SESSION(audio_st))
      return (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED) ? frames
         : audio_driver_session_skip(audio_st,
               CORE_INSTANCE_SLOT_CONSOLE(slot), frames);
#endif
   audio_st->core_layout = layout;
#ifdef HAVE_REWIND
   if (state_manager_frame_is_reversed())
      return audio_driver_multi_rewind(slot, audio_st, data, frames, channels, layout, true);
#endif
   if (layout == AUDIO_LAYOUT_STEREO)
      return audio_driver_sample_batch_float_inst(slot, data, frames);
   if (!frames)
      return 0;
   audio_driver_inline_settle(audio_st);
   if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED)
      return frames;
   if (audio_st->data_ptr)
      audio_driver_sample_accum_flush(audio_st);
   if (audio_st->inline_transport
         && audio_driver_inline_multi(audio_st, data, frames, channels, layout, true))
      return frames;
   if (audio_driver_multi_discrete(audio_st, layout))
   {
      if (!audio_st->pipe_threaded)
      {
         size_t done = 0;
         while (done < frames)
         {
            size_t n = frames - done, taken;
            if (n > (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1))
               n = AUDIO_CHUNK_SIZE_NONBLOCKING >> 1;
            if (!audio_driver_multi_fold_room(audio_st, n, sizeof(float)))
               return done;
            /* Extras are consumed by one stereo flush, not a whole batch.
             * Sized for the largest once, so no later batch allocates. */
            audio_st->extra.pending = audio_driver_extra_prepare_input(audio_st,
                  channels - 2, layout & ~AUDIO_LAYOUT_STEREO,
                  AUDIO_CHUNK_SIZE_NONBLOCKING >> 1, true,
                  audio_driver_mixer_use_s16(true), true);
            audio_st->extra.in_frames = n;
            if (!audio_st->extra.pending)
               audio_downmix_f32((float*)audio_st->multi_fold,
                     data + done * channels, n, layout, channels);
            taken = audio_driver_record_multi(slot, audio_st, data + done * channels,
               n, channels, layout, true, audio_st->extra.pending);
            audio_st->extra.pending = false;
            done += taken;
            if (taken < n) break;
         }
         return done;
      }
      if (audio_driver_multi_pipe(audio_st, data, frames, channels, layout, true))
         return frames;
   }
#ifdef HAVE_THREADS
   if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_PIPELINE_THREADED)
      return audio_driver_multi_fold_publish(audio_st, data, frames,
            channels, layout, true);
#endif
   {
      size_t done = 0;
      while (done < frames)
      {
         size_t n = frames - done, taken;
         if (n > (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1))
            n = AUDIO_CHUNK_SIZE_NONBLOCKING >> 1;
         if (!audio_driver_multi_fold_room(audio_st, n, sizeof(float)))
            return done;
         audio_downmix_f32((float*)audio_st->multi_fold,
               data + done * channels, n, layout, channels);
         taken = audio_driver_record_multi(slot, audio_st, data + done * channels,
               n, channels, layout, true, false);
         done += taken;
         if (taken < n) break;
      }
      return done;
   }
}

static size_t audio_driver_sample_batch_multi_int16(const int16_t *data, size_t frames,
      unsigned channels, unsigned layout)
{
   return audio_driver_sample_batch_multi_int16_inst(CORE_INSTANCE_MAIN_SLOT,
         data, frames, channels, layout);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static size_t audio_driver_sample_batch_multi_int16_shadow(
      const int16_t *data, size_t frames, unsigned channels, unsigned layout)
{
   return audio_driver_sample_batch_multi_int16_inst(
         CORE_INSTANCE_SHADOW_SLOT, data, frames, channels, layout);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define AUDIO_DRIVER_SAMPLE_BATCH_MULTI_INT16_CONSOLE(k) \
static size_t audio_driver_sample_batch_multi_int16_console##k( \
      const int16_t *data, size_t frames, unsigned channels, unsigned layout) \
{ \
   return audio_driver_sample_batch_multi_int16_inst( \
         CORE_INSTANCE_CONSOLE_SLOT(k), data, frames, channels, layout); \
}
CORE_INSTANCE_FOR_CONSOLES(AUDIO_DRIVER_SAMPLE_BATCH_MULTI_INT16_CONSOLE)
#endif

static size_t audio_driver_sample_batch_multi_float(const float *data, size_t frames,
      unsigned channels, unsigned layout)
{
   return audio_driver_sample_batch_multi_float_inst(CORE_INSTANCE_MAIN_SLOT,
         data, frames, channels, layout);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static size_t audio_driver_sample_batch_multi_float_shadow(
      const float *data, size_t frames, unsigned channels, unsigned layout)
{
   return audio_driver_sample_batch_multi_float_inst(
         CORE_INSTANCE_SHADOW_SLOT, data, frames, channels, layout);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define AUDIO_DRIVER_SAMPLE_BATCH_MULTI_FLOAT_CONSOLE(k) \
static size_t audio_driver_sample_batch_multi_float_console##k( \
      const float *data, size_t frames, unsigned channels, unsigned layout) \
{ \
   return audio_driver_sample_batch_multi_float_inst( \
         CORE_INSTANCE_CONSOLE_SLOT(k), data, frames, channels, layout); \
}
CORE_INSTANCE_FOR_CONSOLES(AUDIO_DRIVER_SAMPLE_BATCH_MULTI_FLOAT_CONSOLE)
#endif

/* Float counterpart of audio_driver_sample_batch(). Used only when the
 * core negotiated float output via
 * RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT. 'data' is interleaved
 * stereo float in [-1.0, 1.0]; 'frames' is the frame count (2 floats per
 * frame). Funnels into the same audio_driver_flush() as the int16 path,
 * but with is_float=true so the redundant int16->float conversion is
 * skipped. Recording and reverse-audio (rewind), which are int16
 * subsystems, are bridged here by converting only the affected chunk. */
static size_t audio_driver_sample_batch_float_inst(unsigned slot,
      const float *data, size_t frames)
{
   uint32_t runloop_flags;
   bool recording_push_audio      = false;
   bool flush_audio               = false;
   size_t frames_remaining        = frames;
   recording_state_t *record_st   = recording_state_get_ptr();
   audio_driver_state_t *audio_st = &audio_driver_st;
   int aflags                     = AUDIO_FLAGS_GET(audio_st);
   float slowmotion_ratio         = 1.0f;

   CORE_INSTANCE_PROBE("audio_float", NULL, slot);
   if (aflags & (AUDIO_FLAG_SUSPENDED | AUDIO_FLAG_SESSION))
   {
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      if (     AUDIO_DRIVER_SESSION(audio_st)
            && !(aflags & AUDIO_FLAG_SUSPENDED))
         return audio_driver_session_add_float(audio_st,
               CORE_INSTANCE_SLOT_CONSOLE(slot), data, frames);
#endif
      return frames;
   }
   if (frames < 1)
      return frames;
   audio_driver_inline_settle(audio_st);
   if (audio_st->data_ptr)
      audio_driver_sample_accum_flush(audio_st);
   /* Netplay's interception, for the entry it cannot swap. */
   if (audio_st->float_gate && audio_st->float_gate())
      return frames;

#ifdef HAVE_REWIND
   /* While frames are being played in reverse, the int16 path swaps the
    * core callback to audio_driver_sample_batch_rewind(). A float core
    * keeps the cached float pointer, so route it to the reverse buffer. */
   if (state_manager_frame_is_reversed())
   {
      size_t i;
      /* A float core's reverse buffer is float: no conversion in, none
       * out when it plays back. */
      if (audio_st->core_float && audio_st->rewind_buf_f)
      {
         for (i = 0; i < frames && audio_st->rewind_ptr >= 2; i++)
         {
            audio_st->rewind_buf_f[--audio_st->rewind_ptr] = data[2*i+1];
            audio_st->rewind_buf_f[--audio_st->rewind_ptr] = data[2*i];
         }
         return frames;
      }
      for (i = 0; i < frames && audio_st->rewind_ptr >= 2; i++)
      {
         /* Inline saturating float->s16 to avoid an extra scratch copy.
          * Must round the same way convert_float_to_s16() does - half
          * away from zero - not truncate: the recording bridge lower in
          * this same function calls that converter directly, and a
          * truncating variant here would quantise the rewind audio with
          * twice the error and a one-LSB dead band around silence. */
         audio_st->rewind_buf[--audio_st->rewind_ptr] =
               (int16_t)audio_float_to_s16_sat(data[2*i+1]);
         audio_st->rewind_buf[--audio_st->rewind_ptr] =
               (int16_t)audio_float_to_s16_sat(data[2*i]);
      }
      return frames;
   }
#endif

   runloop_flags                  = (uint32_t)retro_atomic_load_acquire_int(
         &audio_st->runloop_snapshot);
   if (runloop_flags & AUDIO_SNAP_SLOWMOTION)
      slowmotion_ratio            = audio_driver_snapshot_slowmotion(audio_st);
   flush_audio                    = !((runloop_flags & AUDIO_SNAP_PAUSED)
            ||  audio_driver_core_silenced()
            || AUDIO_OUTPUT_DOWN(aflags)
            || !(audio_st->output_samples_buf));
   recording_push_audio           = record_st->data
           && record_st->driver
           && record_st->driver->push_audio;

#ifdef HAVE_THREADS
   /* The ring takes the batch whole, as one publish: float as it is on
    * a float ring, converted on an int16 one. */
   if (aflags & AUDIO_FLAG_PIPELINE_THREADED)
   {
      if (recording_push_audio)
         audio_driver_record_push(audio_st, data, frames, 2, AUDIO_LAYOUT_STEREO, true);
      if (flush_audio)
         audio_driver_submit(audio_st, slowmotion_ratio,
               data, frames << 1, true,
               (runloop_flags & AUDIO_SNAP_SLOWMOTION) ? true : false,
               (runloop_flags & AUDIO_SNAP_FASTMOTION) ? true : false,
               true);
      return frames;
   }
#endif

   do
   {
      size_t frames_to_write =
            (frames_remaining > (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1))
                  ? (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1)
                  : frames_remaining;

      /* The recorder consumes int16. Convert just this chunk into the
       * int16 staging buffer (sized for >= a full chunk) and hand that
       * over; push_audio copies synchronously. */
      if (recording_push_audio)
         audio_driver_record_push(audio_st, data, frames_to_write, 2, AUDIO_LAYOUT_STEREO, true);

      if (flush_audio && audio_driver_inline_claim(audio_st))
      {
         audio_driver_arm_resume(audio_st);
         if (!audio_st->inline_transport
               || !audio_driver_inline_flush(audio_st, slowmotion_ratio, data,
                  frames_to_write << 1, true,
                  (runloop_flags & AUDIO_SNAP_SLOWMOTION) ? true : false,
                  (runloop_flags & AUDIO_SNAP_FASTMOTION) ? true : false))
            audio_driver_flush(audio_st, slowmotion_ratio, data,
               frames_to_write << 1, true,
               (runloop_flags & AUDIO_SNAP_SLOWMOTION) ? true : false,
               (runloop_flags & AUDIO_SNAP_FASTMOTION) ? true : false);
         audio_driver_inline_release(audio_st);
      }

      frames_remaining -= frames_to_write;
      data             += frames_to_write << 1;
   } while (frames_remaining > 0);

   return frames;
}

static size_t audio_driver_sample_batch_float(const float *data, size_t frames)
{
   return audio_driver_sample_batch_float_inst(CORE_INSTANCE_MAIN_SLOT, data,
         frames);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static size_t audio_driver_sample_batch_float_shadow(const float *data,
      size_t frames)
{
   return audio_driver_sample_batch_float_inst(CORE_INSTANCE_SHADOW_SLOT,
         data, frames);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define AUDIO_DRIVER_SAMPLE_BATCH_FLOAT_CONSOLE(k) \
static size_t audio_driver_sample_batch_float_console##k(const float *data, \
      size_t frames) \
{ \
   return audio_driver_sample_batch_float_inst( \
         CORE_INSTANCE_CONSOLE_SLOT(k), data, frames); \
}
CORE_INSTANCE_FOR_CONSOLES(AUDIO_DRIVER_SAMPLE_BATCH_FLOAT_CONSOLE)
#endif

#ifdef HAVE_REWIND
void audio_driver_sample_rewind(int16_t left, int16_t right)
{
   audio_driver_state_t *audio_st  = &audio_driver_st;
   if (audio_st->rewind_ptr < 2
         || (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED))
      return;

   if (audio_st->core_float && audio_st->rewind_buf_f)
   {
      audio_st->rewind_buf_f[--audio_st->rewind_ptr] = right * (1.0f / 32768.0f);
      audio_st->rewind_buf_f[--audio_st->rewind_ptr] = left  * (1.0f / 32768.0f);
      return;
   }
   audio_st->rewind_buf[--audio_st->rewind_ptr] = right;
   audio_st->rewind_buf[--audio_st->rewind_ptr] = left;
}

size_t audio_driver_sample_batch_rewind(
      const int16_t *data, size_t frames)
{
   size_t i;
   audio_driver_state_t *audio_st  = &audio_driver_st;

   if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED)
      return frames;

   /* Match the arena selected by reverse playback, even for mixed callbacks. */
   if (audio_st->core_float && audio_st->rewind_buf_f)
   {
      for (i = 0; i < frames && audio_st->rewind_ptr >= 2; i++)
      {
         audio_st->rewind_buf_f[--audio_st->rewind_ptr] = data[2*i+1] * (1.0f / 32768.0f);
         audio_st->rewind_buf_f[--audio_st->rewind_ptr] = data[2*i]   * (1.0f / 32768.0f);
      }
      return frames;
   }
   for (i = 0; i < frames && audio_st->rewind_ptr >= 2; i++)
   {
      audio_st->rewind_buf[--audio_st->rewind_ptr] = data[2*i+1];
      audio_st->rewind_buf[--audio_st->rewind_ptr] = data[2*i];
   }

   return frames;
}
#endif

#ifdef HAVE_DSP_FILTER
/* Frees the filters retired before the pass that may have run them
 * ended; the main thread's. */
static void audio_driver_dsp_reap(audio_driver_state_t *audio_st)
{
   unsigned i;
#ifdef AUDIO_DRIVER_PASS_EPOCH
   if (     !audio_st->dsp_retired[0]
         || retro_atomic_load_acquire_int(&audio_st->pass_seq)
            == audio_st->dsp_retired_seq)
      return;
#endif
   for (i = 0; i < ARRAY_SIZE(audio_st->dsp_retired); i++)
   {
      if (audio_st->dsp_retired[i])
         retro_dsp_filter_free(audio_st->dsp_retired[i]);
      audio_st->dsp_retired[i] = NULL;
   }
}

/* A filter taken out of dsp: freed now unless a pass is running, which
 * may still have it. */
static void audio_driver_dsp_retire(audio_driver_state_t *audio_st,
      retro_dsp_filter_t *old)
{
#ifdef AUDIO_DRIVER_PASS_EPOCH
   unsigned i;
   int seq;
#endif
   if (!old)
      return;
#ifdef AUDIO_DRIVER_PASS_EPOCH
   retro_atomic_thread_fence_seq_cst();
   seq = retro_atomic_load_acquire_int(&audio_st->pass_seq);
   if (seq & 1)
   {
      audio_driver_dsp_reap(audio_st);
      for (i = 0; i < ARRAY_SIZE(audio_st->dsp_retired); i++)
         if (!audio_st->dsp_retired[i])
         {
            audio_st->dsp_retired[i]  = old;
            audio_st->dsp_retired_seq = seq;
            return;
         }
   }
#endif
   retro_dsp_filter_free(old);
}

void audio_driver_dsp_filter_free(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   retro_dsp_filter_t   *old;
#ifdef AUDIO_DRIVER_PASS_EPOCH
   old = (retro_dsp_filter_t*)retro_atomic_exchange_ptr(&audio_st->dsp, NULL);
#else
   audio_driver_state_lock();
   old           = (retro_dsp_filter_t*)audio_st->dsp;
   audio_st->dsp = NULL;
   audio_driver_state_unlock();
#endif
   retro_atomic_store_release_int(&audio_st->dsp_caps, 0);
   audio_driver_dsp_retire(audio_st, old);
   audio_driver_dsp_reap(audio_st);
}

#if defined(HAVE_DYLIB) && !defined(HAVE_FILTERS_BUILTIN)
struct audio_dsp_plugin_walk
{
   retro_dsp_load_path_t load;
   void *ctx;
   size_t prefix;
   char path[PATH_MAX_LENGTH];
};

static bool audio_dsp_plugin_name(void *data, const char *name, int type)
{
   struct audio_dsp_plugin_walk *walk = (struct audio_dsp_plugin_walk*)data;
   size_t room = sizeof(walk->path) - walk->prefix;
   (void)type;
   if (strlcpy(walk->path + walk->prefix, name, room) >= room)
      return true;
   return walk->load(walk->ctx, walk->path);
}

static bool audio_dsp_plugin_source(const void *data, retro_dsp_load_path_t load, void *ctx)
{
   struct audio_dsp_plugin_walk walk;
   dir_list_iter_t *iter;
   char ext[16];
   int result;
   walk.load = load;
   walk.ctx = ctx;
   walk.prefix = fill_pathname_basedir(walk.path, (const char*)data, NAME_MAX_LENGTH);
   if (!frontend_driver_get_core_extension(ext, sizeof(ext)))
      return false;
   iter = dir_list_iter_new_sink(walk.path, ext, false, true, false,
         audio_dsp_plugin_name, &walk);
   if (!iter)
      return false;
   if (walk.prefix && walk.path[walk.prefix - 1] != '/' &&
         walk.path[walk.prefix - 1] != '\\')
      walk.path[walk.prefix++] = '/';
   result = dir_list_iter_step(iter, NULL, NULL);
   dir_list_iter_free(iter);
   return result > 0;
}
#endif

bool audio_driver_dsp_filter_init(const char *device)
{
   retro_dsp_filter_t *audio_driver_dsp;
#if defined(HAVE_DYLIB) && !defined(HAVE_FILTERS_BUILTIN)
   audio_driver_dsp = retro_dsp_filter_new_with_source(device,
         audio_dsp_plugin_source, device,
#else
   audio_driver_dsp = retro_dsp_filter_new_with_source(device, NULL, NULL,
#endif
#ifdef HAVE_THREADS
         audio_driver_input_rate(&audio_driver_st)
#else
         audio_driver_st.input
#endif
         );
   if (!audio_driver_dsp)
      return false;

   retro_atomic_store_release_int(&audio_driver_st.dsp_caps,
         retro_dsp_filter_supports_int16(audio_driver_dsp) ? 2 : 1);
#ifdef AUDIO_DRIVER_PASS_EPOCH
   audio_driver_dsp_retire(&audio_driver_st, (retro_dsp_filter_t*)
         retro_atomic_exchange_ptr(&audio_driver_st.dsp, audio_driver_dsp));
#else
   {
      retro_dsp_filter_t *old;
      audio_driver_state_lock();
      old                 = (retro_dsp_filter_t*)audio_driver_st.dsp;
      audio_driver_st.dsp = audio_driver_dsp;
      audio_driver_state_unlock();
      audio_driver_dsp_retire(&audio_driver_st, old);
   }
#endif

   return true;
}
#endif

unsigned audio_driver_device_block_frames(void)
{
   return g_defaults.settings_out_block_frames > 0
      ? (unsigned)g_defaults.settings_out_block_frames : 0;
}

void audio_driver_set_buffer_size(size_t bufsize)
{
   /* Ignore zero. buffer_size is a divisor for every consumer that reads
    * it - the DRC setpoint in audio_driver_compute_rate_adjust() and the
    * saturation / water-mark statistics in
    * audio_compute_buffer_statistics() - and the init-time gate on
    * AUDIO_FLAG_CONTROL only covers the value the driver reported when it
    * was opened. This setter is the one path that can replace it later:
    * pulse calls it from inside write_avail() on every sample and notes
    * there that the size "can change spuriously". Keeping the last known
    * good size degrades to a slightly stale setpoint; adopting a zero
    * feeds inf/NaN into the statistics overlay and forces
    * close_to_underrun to 100%.
    *
    * Guarding here rather than at each consumer means anything added
    * later inherits the invariant instead of having to rediscover it. */
   if (bufsize > 0)
      audio_driver_st.buffer_size = bufsize;
}

#ifdef HAVE_REWIND
void audio_driver_setup_rewind(void)
{
   audio_driver_state_t *audio_st  = &audio_driver_st;

   /* Every retro_run() is followed by audio_driver_frame_end(), so the
    * single-sample accumulator is empty at every frame boundary, and
    * this runs at one. Anything still pending means a frame ran without
    * that call; play it forward rather than lose it. */
   retro_assert(audio_st->data_ptr == 0);
   if (audio_st->data_ptr)
      audio_driver_sample_accum_flush(audio_st);

   audio_st->rewind_ptr = audio_st->rewind_size;
}
#endif

static const char *audio_device_step(const struct audio_device_list *devices,
      const char *current, bool next)
{
   int index;
   if (!devices)
      return NULL;
   index = audio_device_list_find(devices, current) + (next ? 1 : -1);
   if (index < -1)
      index = (int)devices->size - 1;
   if (index < 0 || (size_t)index >= devices->size)
      return "";
   return devices->entries[index].name;
}

const char *audio_driver_step_device(const char *current, bool next)
{
   return audio_device_step(audio_driver_st.devices_list, current, next);
}

bool audio_driver_get_devices_list(void **data)
{
   struct audio_device_list**ptr     = (struct audio_device_list**)data;
   if (!ptr)
      return false;
   *ptr = audio_driver_st.devices_list;
   return true;
}

#ifdef HAVE_AUDIOMIXER
enum audio_mixer_type audio_driver_mixer_type_for_extension(const char *ext)
{
#ifdef HAVE_RVORBIS
   if (string_is_equal_noncase("ogg", ext))
      return AUDIO_MIXER_TYPE_OGG;
#endif
#ifdef HAVE_RMODTRACKER
   if (string_is_equal_noncase("mod", ext))
      return AUDIO_MIXER_TYPE_MOD;
   if (string_is_equal_noncase("s3m", ext))
      return AUDIO_MIXER_TYPE_MOD;
   if (string_is_equal_noncase("xm", ext))
      return AUDIO_MIXER_TYPE_MOD;
#endif
#ifdef HAVE_RFLAC
   if (string_is_equal_noncase("flac", ext))
      return AUDIO_MIXER_TYPE_FLAC;
#endif
#ifdef HAVE_RMP3
   if (string_is_equal_noncase("mp3", ext))
      return AUDIO_MIXER_TYPE_MP3;
#endif
#ifdef HAVE_RAAC
#ifdef HAVE_RMP4
   if (string_is_equal_noncase("m4a", ext))
      return AUDIO_MIXER_TYPE_M4A;
#endif
   if (string_is_equal_noncase("aac", ext)
         || string_is_equal_noncase("loas", ext)
         || string_is_equal_noncase("latm", ext))
      return AUDIO_MIXER_TYPE_M4A;
#endif
#ifdef HAVE_ROPUS
   if (string_is_equal_noncase("opus", ext))
      return AUDIO_MIXER_TYPE_OPUS;
#endif
#if defined(HAVE_RWEBM) && (defined(HAVE_ROPUS) || defined(HAVE_RVORBIS))
   if (string_is_equal_noncase("weba", ext))
      return AUDIO_MIXER_TYPE_WEBA;
#endif
   if (string_is_equal_noncase("wav", ext))
      return AUDIO_MIXER_TYPE_WAV;
   return AUDIO_MIXER_TYPE_NONE;
}

bool audio_driver_mixer_extension_supported(const char *ext)
{
   return audio_driver_mixer_type_for_extension(ext) != AUDIO_MIXER_TYPE_NONE;
}

/* The stream table is held by whoever changes it - the main thread and
 * task threads - and never by the mix. Holding it is a compare-and-swap
 * on mixer_table_owner; a second holder parks on mixer_table_ec, and a
 * holder lets go with an exchange that notifies only when one waits.
 * Where compare-and-swap is not atomic (the volatile backend), it is
 * the state lock (AUDIO_MIXER_TABLE_OWNERSHIP unset). */
#define AUDIO_MIXER_TABLE_FREE   0
#define AUDIO_MIXER_TABLE_HELD   1
#define AUDIO_MIXER_TABLE_WANTED 2   /* held, and a caller is parked */


static void audio_driver_mixer_reap_held(void);

static void audio_driver_mixer_hold(void)
{
#ifdef AUDIO_MIXER_TABLE_OWNERSHIP
   audio_driver_state_t *st = &audio_driver_st;
   /* Without its eventcount the mixer never started, so no task thread
    * reaches the table to contend for it. */
   if (     !retro_atomic_cas_int(&st->mixer_table_owner,
               AUDIO_MIXER_TABLE_FREE, AUDIO_MIXER_TABLE_HELD)
         && st->mixer_table_ec_ok)
   {
      while (retro_atomic_exchange_int(&st->mixer_table_owner,
               AUDIO_MIXER_TABLE_WANTED) != AUDIO_MIXER_TABLE_FREE)
      {
         int key = retro_eventcount_prepare_wait(&st->mixer_table_ec);
         if (retro_atomic_load_acquire_int(&st->mixer_table_owner)
               == AUDIO_MIXER_TABLE_WANTED)
            retro_eventcount_commit_wait(&st->mixer_table_ec, key);
         else
            retro_eventcount_cancel_wait(&st->mixer_table_ec);
      }
   }
#else
   audio_driver_state_lock();
#endif
   audio_driver_mixer_reap_held();
}

static void audio_driver_mixer_release(void)
{
#ifdef AUDIO_MIXER_TABLE_OWNERSHIP
   audio_driver_state_t *st = &audio_driver_st;
   if (     retro_atomic_exchange_int(&st->mixer_table_owner,
               AUDIO_MIXER_TABLE_FREE) == AUDIO_MIXER_TABLE_WANTED
         && st->mixer_table_ec_ok)
      retro_eventcount_notify(&st->mixer_table_ec);
#else
   audio_driver_state_unlock();
#endif
}

/* The mix's stop callback, for every play: it only reports a finish. */
static void audio_mixer_finished_cb(audio_mixer_sound_t *sound,
      unsigned reason)
{
   unsigned tag;
   if (reason != AUDIO_MIXER_SOUND_FINISHED
         || !(tag = audio_mixer_sound_tag(sound)))
      return;
   retro_atomic_store_release_int(
         &audio_driver_st.mixer_finished[AUDIO_MIXER_TAG_SLOT(tag)],
         (int)tag);
   retro_atomic_fetch_add_int(&audio_driver_st.mixer_finish_seq, 1);
}

static unsigned audio_driver_mixer_tag_new(unsigned i)
{
   unsigned seq = ++audio_driver_st.mixer_install_seq & AUDIO_MIXER_TAG_SEQ_MASK;
   if (!seq)
      seq = audio_driver_st.mixer_install_seq = 1;
   return (seq << AUDIO_MIXER_TAG_SLOT_BITS) | i;
}

/* Starts slot i's sound on a voice; the holder's. */
static audio_mixer_voice_t *audio_driver_mixer_voice_start(unsigned i,
      bool looped, float volume, bool use_s16)
{
   audio_mixer_stream_t *stream = &audio_driver_st.mixer_streams[i];
   if (use_s16)
      stream->voice = audio_mixer_play_s16(stream->handle, looped,
            GAIN_TO_Q16(volume), audio_driver_st.resampler_ident,
            audio_driver_st.resampler_quality, audio_mixer_finished_cb);
   else
      stream->voice = audio_mixer_play(stream->handle, looped, volume,
            audio_driver_st.resampler_ident,
            audio_driver_st.resampler_quality, audio_mixer_finished_cb);
   stream->play_serial = 0;
   stream->play_tag    = 0;
   if (stream->voice)
   {
      stream->play_tag = audio_mixer_sound_tag(stream->handle);
      audio_mixer_voice_clock(stream->voice, NULL, NULL, &stream->play_serial);
   }
   return stream->voice;
}

/* Whether slot i's play is still on its voice. */
static bool audio_driver_mixer_voice_live(const audio_mixer_stream_t *stream)
{
   size_t serial = 0;
   return stream->voice && stream->play_serial
      && audio_mixer_voice_clock(stream->voice, NULL, NULL, &serial)
      && serial == stream->play_serial;
}

static void audio_driver_mixer_playing_add(int n)
{
   int now = retro_atomic_load_acquire_int(
         &audio_driver_st.mixer_streams_playing) + n;
   retro_atomic_store_release_int(&audio_driver_st.mixer_streams_playing,
         now < 0 ? 0 : now);
}

static int audio_mixer_find_index(
      audio_mixer_sound_t *sound)
{
   unsigned i;

   for (i = 0; i < AUDIO_MIXER_MAX_SYSTEM_STREAMS; i++)
   {
      audio_mixer_sound_t *handle = audio_driver_st.mixer_streams[i].handle;
      if (handle == sound)
         return i;
   }
   return -1;
}

static void audio_driver_mixer_stop_stream_held(unsigned i);
static void audio_driver_mixer_remove_stream_held(unsigned i);
static void audio_driver_mixer_play_stream_held(unsigned i, unsigned type,
      audio_mixer_stop_cb_t stop_cb);

/* What the table does once a play has finished, run by its holder. */
static void audio_driver_mixer_slot_clear(unsigned i)
{
   audio_mixer_stream_t *stream = &audio_driver_st.mixer_streams[i];
   if (stream->handle)
      audio_mixer_destroy(stream->handle);
   if (stream->name)
      free(stream->name);
   stream->name     = NULL;
   stream->state    = AUDIO_STREAM_STATE_NONE;
   stream->volume   = 0.0f;
   stream->buf      = NULL;
   stream->stop_cb  = NULL;
   stream->handle   = NULL;
   stream->voice    = NULL;
   stream->play_tag = 0;
   audio_driver_mixer_playing_add(-1);
}

static void audio_mixer_play_stop_cb(
      audio_mixer_sound_t *sound, unsigned reason)
{
   int idx = audio_mixer_find_index(sound);
   if (reason == AUDIO_MIXER_SOUND_FINISHED && idx >= 0)
      audio_driver_mixer_slot_clear((unsigned)idx);
}

static void audio_mixer_menu_stop_cb(
      audio_mixer_sound_t *sound, unsigned reason)
{
   int idx = audio_mixer_find_index(sound);
   if (reason == AUDIO_MIXER_SOUND_FINISHED && idx >= 0)
   {
      audio_driver_st.mixer_streams[idx].state  = AUDIO_STREAM_STATE_STOPPED;
      audio_driver_st.mixer_streams[idx].volume = 0.0f;
      audio_driver_st.mixer_streams[idx].voice  = NULL;
      audio_driver_mixer_playing_add(-1);
   }
}

static void audio_mixer_play_stop_sequential_cb(
      audio_mixer_sound_t *sound, unsigned reason)
{
   int idx = audio_mixer_find_index(sound);
   unsigned i;
   if (reason != AUDIO_MIXER_SOUND_FINISHED || idx < 0)
      return;
   i = (unsigned)idx;
   audio_driver_mixer_slot_clear(i);
   audio_driver_st.mixer_streams[i].stream_type = (i < AUDIO_MIXER_MAX_STREAMS)
      ? AUDIO_STREAM_TYPE_USER : AUDIO_STREAM_TYPE_SYSTEM;
   for (i++; i < AUDIO_MIXER_MAX_SYSTEM_STREAMS; i++)
   {
      if (audio_driver_st.mixer_streams[i].state == AUDIO_STREAM_STATE_STOPPED)
      {
         audio_driver_mixer_play_stream_held(i,
               AUDIO_STREAM_STATE_PLAYING_SEQUENTIAL,
               audio_mixer_play_stop_sequential_cb);
         break;
      }
   }
}

/* Settles the plays the mix has finished since the last holder looked. */
static void audio_driver_mixer_reap_held(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   int seq = retro_atomic_load_acquire_int(&st->mixer_finish_seq);
   unsigned i;
   if (seq == retro_atomic_load_acquire_int(&st->mixer_finish_seen))
      return;
   retro_atomic_store_release_int(&st->mixer_finish_seen, seq);
   for (i = 0; i < AUDIO_MIXER_MAX_SYSTEM_STREAMS; i++)
   {
      audio_mixer_stream_t *stream = &st->mixer_streams[i];
      unsigned tag = (unsigned)retro_atomic_load_acquire_int(
            &st->mixer_finished[i]);
      /* The sound's tag is its slot's for every play of it: a finish
       * counts once the play on the slot now is off its voice. */
      if (!tag || tag != stream->play_tag
            || audio_driver_mixer_voice_live(stream))
         continue;
      stream->play_tag = 0;
      if (stream->stop_cb)
         stream->stop_cb(stream->handle, AUDIO_MIXER_SOUND_FINISHED);
   }
}

/* Main thread, once a frame: finished plays are settled even when
 * nothing else reaches the table. */
static void audio_driver_mixer_reap(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   if (     retro_atomic_load_acquire_int(&st->mixer_finish_seq)
         == retro_atomic_load_acquire_int(&st->mixer_finish_seen)
         || !(AUDIO_FLAGS_GET(st) & AUDIO_FLAG_MIXER_INITED))
      return;
   audio_driver_mixer_hold();
   audio_driver_mixer_release();
}

static bool audio_driver_mixer_get_free_stream_slot(
      unsigned *id, enum audio_mixer_stream_type type)
{
   unsigned     i = AUDIO_MIXER_MAX_STREAMS;
   unsigned count = AUDIO_MIXER_MAX_SYSTEM_STREAMS;

   if (type == AUDIO_STREAM_TYPE_USER)
   {
      i           = 0;
      count       = AUDIO_MIXER_MAX_STREAMS;
   }

   for (; i < count; i++)
   {
      if (audio_driver_st.mixer_streams[i].state == AUDIO_STREAM_STATE_NONE)
      {
         *id = i;
         return true;
      }
   }

   return false;
}

static bool audio_driver_mixer_add_stream_internal(
      audio_mixer_stream_params_t *params, audio_mixer_voice_t **out_voice,
      size_t *out_serial, audio_mixer_sound_t *prepared,
      const audio_mixer_observer_t *observer)
{
   unsigned free_slot            = 0;
   audio_mixer_voice_t *voice    = NULL;
   audio_mixer_sound_t *handle   = NULL;
   audio_mixer_stop_cb_t stop_cb = audio_mixer_play_stop_cb;

   bool looped;
   bool use_s16;
   void *buf                     = NULL;
   if (out_voice) *out_voice = NULL;
   if (out_serial) *out_serial = 0;

   if (!params)
   {
      if (prepared)
         audio_mixer_destroy(prepared);
      return false;
   }
   looped = (params->state == AUDIO_STREAM_STATE_PLAYING_LOOPED);

   /* Ownership of params->buf_owner transfers on this call in every
    * outcome: each failure return releases it. */
   if (params->out_slot)
      *params->out_slot = -1;

   if (     params->stream_type == AUDIO_STREAM_TYPE_NONE
         || params->state       == AUDIO_STREAM_STATE_NONE
         || (     params->slot_selection_type == AUDIO_MIXER_SLOT_SELECTION_MANUAL
               && params->slot_selection_idx  >= AUDIO_MIXER_MAX_SYSTEM_STREAMS))
   {
      if (prepared)
         audio_mixer_destroy(prepared);
      else if (params->buf_owner)
         params->buf_owner_free(params->buf_owner);
      return false;
   }

   /* Outside the mixer's init..done window - a mixer load task
    * retiring after audio teardown at shutdown, or any stream pushed
    * during a session whose audio driver failed to initialize -
    * claiming a voice would write into a subsystem whose voice locks
    * audio_mixer_done() already freed. Refuse; ownership is released
    * as on every other failure path. The sample format the sound is
    * built in is taken here too: the audio thread records it. */
   AUDIO_DRIVER_SHARED_LOCK();
   if (!(AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_MIXER_INITED))
   {
      AUDIO_DRIVER_SHARED_UNLOCK();
      if (prepared)
         audio_mixer_destroy(prepared);
      else if (params->buf_owner)
         params->buf_owner_free(params->buf_owner);
      return false;
   }
   use_s16 = audio_driver_mixer_use_s16(retro_atomic_load_acquire_int(
            &audio_driver_st.core_float_seen) != 0);
   AUDIO_DRIVER_SHARED_UNLOCK();

   if (prepared)
      handle = prepared;
   else
   {
      /* The sound is built without the lock: a WAV is converted and
       * resampled whole here, and the audio thread mixes on meanwhile.
       * Everything else it reads - the resampler and the mixer's rate -
       * is set by audio init, on this thread. */
      if (params->buf_owner || params->type == AUDIO_MIXER_TYPE_WAV)
         /* borrowed: the sound reads straight out of the owner's bytes,
          * and destroy hands them back - no copy is made. A WAV's load
          * copies what it keeps of bytes no one lends, so the caller's
          * are only read for the call. */
         buf = params->buf;
      else
      {
         if (!(buf = malloc(params->bufsize)))
            return false;
         memcpy(buf, params->buf, params->bufsize);
      }

      switch (params->type)
      {
         case AUDIO_MIXER_TYPE_PCM_SOURCE: /* Requires a prepared source. */
            break;
         case AUDIO_MIXER_TYPE_WAV:
            /* Takes a lender's bytes in every outcome; the caller's own
             * are only read for the call. */
            handle = audio_mixer_load_wav_owned(buf, params->bufsize,
                  audio_driver_st.resampler_ident,
                  audio_driver_st.resampler_quality,
                  use_s16, params->buf_owner, params->buf_owner_free);
            buf = NULL;
            break;
         case AUDIO_MIXER_TYPE_WAV_STREAM:
            /* unlike AUDIO_MIXER_TYPE_WAV above, nothing is decoded at
             * load: the sound keeps these bytes and reads frames from
             * them as it mixes, so the source stays owned by the sound
             * (or by its lender) exactly as the compressed types' does */
            handle = audio_mixer_load_wav_stream(buf,
                  params->bufsize);
            break;
         case AUDIO_MIXER_TYPE_OGG:
            handle = audio_mixer_load_ogg(buf, params->bufsize);
            break;
         case AUDIO_MIXER_TYPE_MOD:
            handle = audio_mixer_load_mod(buf, params->bufsize);
            break;
         case AUDIO_MIXER_TYPE_FLAC:
   #ifdef HAVE_RFLAC
            handle = audio_mixer_load_flac(buf, params->bufsize);
   #endif
            break;
         case AUDIO_MIXER_TYPE_MP3:
   #ifdef HAVE_RMP3
            handle = audio_mixer_load_mp3(buf, params->bufsize);
   #endif
            break;
         case AUDIO_MIXER_TYPE_M4A:
   #if defined(HAVE_RAAC) || defined(HAVE_RAC3) || defined(HAVE_RMP3) || defined(HAVE_RLPCM)
            handle = audio_mixer_load_m4a_track_avail(buf, params->bufsize,
                  params->avail ? params->avail : params->bufsize, -1);
   #endif
            break;
         case AUDIO_MIXER_TYPE_DTS:
   #ifdef HAVE_RDTS_DECODER
            handle = audio_mixer_load_dts(buf, params->bufsize);
   #endif
            break;
         case AUDIO_MIXER_TYPE_AC3:
   #ifdef HAVE_RAC3
            handle = audio_mixer_load_ac3(buf, params->bufsize);
   #endif
            break;
         case AUDIO_MIXER_TYPE_WMA:
   #ifdef HAVE_RWMA
            handle = audio_mixer_load_wma(buf, params->bufsize);
   #endif
            break;
         case AUDIO_MIXER_TYPE_LPCM:
   #ifdef HAVE_RLPCM
            handle = audio_mixer_load_lpcm(buf, params->bufsize);
   #endif
            break;
         case AUDIO_MIXER_TYPE_OPUS:
   #ifdef HAVE_ROPUS
            handle = audio_mixer_load_opus(buf, params->bufsize);
   #endif
            break;
         case AUDIO_MIXER_TYPE_WEBA:
   #if defined(HAVE_RWEBM) && (defined(HAVE_ROPUS) || defined(HAVE_RVORBIS))
            handle = audio_mixer_load_weba_avail(buf, params->bufsize,
                  params->avail);
   #endif
            break;
         case AUDIO_MIXER_TYPE_NONE:
            break;
      }

      if (!handle)
      {
         if (params->buf_owner)
         {
            /* WAV already took it; buf is NULL there */
            if (buf)
               params->buf_owner_free(params->buf_owner);
         }
         else
            free(buf);
         return false;
      }

   #ifdef HAVE_ROPUS
      /* Windowed Ogg-Opus supplies the last-page granule so the decoder
       * skips its full-file end scan when it opens at play time. */
      if (params->end_granule > 0)
         audio_mixer_sound_set_end_granule(handle, params->end_granule);
   #endif
      /* NOT under HAVE_ROPUS: the resident bound applies to every
       * windowed arm, and a build without Opus silently dropped it -
       * the decoder then opened against the whole file's length with
       * only the head committed. */
      if (params->avail)
         audio_mixer_sound_set_avail(handle, params->avail);

      if (params->buf_owner && buf)
         /* the sound holds the borrowed bytes for its lifetime; destroy
          * hands the owner back */
         audio_mixer_sound_set_data_owner(handle,
               params->buf_owner, params->buf_owner_free);

   }

   if (observer) audio_mixer_sound_set_observer(handle, observer);

   /* Claim the slot and start the voice. */
   audio_driver_mixer_hold();
   if (!(AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_MIXER_INITED))
   {
      audio_driver_mixer_release();
      audio_mixer_destroy(handle);
      return false;
   }

   switch (params->slot_selection_type)
   {
      case AUDIO_MIXER_SLOT_SELECTION_MANUAL:
         free_slot = params->slot_selection_idx;
         /* A manually chosen slot gives up whatever it held. */
         audio_driver_mixer_remove_stream_held(free_slot);
         break;
      case AUDIO_MIXER_SLOT_SELECTION_AUTOMATIC:
      default:
         if (!audio_driver_mixer_get_free_stream_slot(
                  &free_slot, params->stream_type))
         {
            audio_driver_mixer_release();
            audio_mixer_destroy(handle);
            return false;
         }
         break;
   }

   audio_mixer_sound_set_tag(handle, audio_driver_mixer_tag_new(free_slot));
   audio_driver_st.mixer_streams[free_slot].handle   = handle;
   audio_driver_st.mixer_streams[free_slot].play_tag = 0;
   switch (params->state)
   {
      case AUDIO_STREAM_STATE_PLAYING_SEQUENTIAL:
         stop_cb = audio_mixer_play_stop_sequential_cb;
         /* fall-through */
      case AUDIO_STREAM_STATE_PLAYING_LOOPED:
      case AUDIO_STREAM_STATE_PLAYING:
         voice = audio_driver_mixer_voice_start(free_slot, looped,
               params->volume, use_s16);
         break;
      default:
         break;
   }

   /* A prepared play must acquire its decoder-owning voice before
    * publishing a playing slot or incrementing its counter. */
   if (prepared && !voice)
   {
      audio_driver_st.mixer_streams[free_slot].handle = NULL;
      audio_driver_mixer_release();
      audio_mixer_destroy(handle);
      return false;
   }

   AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_MIXER_ACTIVE);

   audio_driver_st.mixer_streams[free_slot].name        =
      (params->basename && *params->basename) ? strdup(params->basename) : NULL;
   audio_driver_st.mixer_streams[free_slot].buf         = buf;
   audio_driver_st.mixer_streams[free_slot].voice       = voice;
   audio_driver_st.mixer_streams[free_slot].stream_type = params->stream_type;
   audio_driver_st.mixer_streams[free_slot].type        = params->type;
   audio_driver_st.mixer_streams[free_slot].state       = params->state;
   audio_driver_st.mixer_streams[free_slot].volume      = params->volume;
   audio_driver_st.mixer_streams[free_slot].stop_cb     = stop_cb;

   if (   params->state == AUDIO_STREAM_STATE_PLAYING
       || params->state == AUDIO_STREAM_STATE_PLAYING_LOOPED
       || params->state == AUDIO_STREAM_STATE_PLAYING_SEQUENTIAL)
      audio_driver_mixer_playing_add(1);

   if (params->out_slot)
      *params->out_slot = (int)free_slot;

   /* The static-pool voice and its play identity, taken while the
    * table is held so no retirement runs between them. A session can
    * then read its atomic clock without borrowing slot metadata. */
   if (out_voice && out_serial && voice
         && audio_mixer_voice_clock(voice, NULL, NULL, out_serial))
      *out_voice = voice;

   audio_driver_mixer_release();

   return true;
}

bool audio_driver_mixer_prepare_format(unsigned *rate, bool *s16)
{
   bool ready;
   if (rate) *rate = 0;
   if (s16) *s16 = false;
   /* Transport setup uses the existing installation/retirement lock. */
   AUDIO_DRIVER_SHARED_LOCK();
   ready = (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_MIXER_INITED)
      && audio_driver_mixer_init_rate != 0;
   if (ready)
   {
      if (rate) *rate = audio_driver_mixer_init_rate;
      if (s16) *s16 = audio_driver_mixer_use_s16(retro_atomic_load_acquire_int(
               &audio_driver_st.core_float_seen) != 0);
   }
   AUDIO_DRIVER_SHARED_UNLOCK();
   return ready;
}

bool audio_driver_mixer_add_stream(audio_mixer_stream_params_t *params)
{
   return audio_driver_mixer_add_stream_internal(params, NULL, NULL, NULL, NULL);
}

bool audio_driver_mixer_add_stream_clocked(audio_mixer_stream_params_t *params,
      audio_mixer_voice_t **voice, size_t *serial)
{
   return audio_driver_mixer_add_stream_internal(params, voice, serial, NULL, NULL);
}

bool audio_driver_mixer_add_stream_observed(audio_mixer_stream_params_t *params,
      audio_mixer_voice_t **voice, size_t *serial,
      const audio_mixer_observer_t *observer)
{
   return audio_driver_mixer_add_stream_internal(params, voice, serial, NULL, observer);
}

bool audio_driver_mixer_add_prepared_stream(audio_mixer_stream_params_t *params,
      audio_mixer_sound_t *sound, audio_mixer_voice_t **voice, size_t *serial)
{
   return audio_driver_mixer_add_prepared_stream_observed(params, sound, voice,
         serial, NULL);
}

bool audio_driver_mixer_add_prepared_stream_observed(audio_mixer_stream_params_t *params,
      audio_mixer_sound_t *sound, audio_mixer_voice_t **voice, size_t *serial,
      const audio_mixer_observer_t *observer)
{
   if (!sound)
   {
      if (voice) *voice = NULL;
      if (serial) *serial = 0;
      if (params && params->out_slot) *params->out_slot = -1;
      return false;
   }
   if (params && params->state != AUDIO_STREAM_STATE_PLAYING
         && params->state != AUDIO_STREAM_STATE_PLAYING_LOOPED
         && params->state != AUDIO_STREAM_STATE_PLAYING_SEQUENTIAL)
   {
      if (voice) *voice = NULL;
      if (serial) *serial = 0;
      if (params->out_slot) *params->out_slot = -1;
      audio_mixer_destroy(sound);
      return false;
   }
   return audio_driver_mixer_add_stream_internal(params, voice, serial, sound, observer);
}

int64_t audio_driver_mixer_stream_byte_tell(unsigned i)
{
   int64_t tell = -1;
   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return -1;
   audio_driver_mixer_hold();
   if (     audio_driver_st.mixer_streams[i].state != AUDIO_STREAM_STATE_NONE
         && audio_driver_st.mixer_streams[i].voice)
      tell = (int64_t)audio_mixer_voice_buffer_tell(
            audio_driver_st.mixer_streams[i].voice);
   audio_driver_mixer_release();
   return tell;
}

void audio_driver_mixer_stream_set_repeat(unsigned i, bool repeat)
{
   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return;
   audio_driver_mixer_hold();
   if (audio_driver_st.mixer_streams[i].state != AUDIO_STREAM_STATE_NONE)
      audio_mixer_voice_set_repeat(audio_driver_st.mixer_streams[i].voice,
            repeat);
   audio_driver_mixer_release();
}

void audio_driver_mixer_stream_set_paused(unsigned i, bool paused)
{
   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return;
   audio_driver_mixer_hold();
   if (audio_driver_st.mixer_streams[i].state != AUDIO_STREAM_STATE_NONE)
      audio_mixer_voice_set_paused(audio_driver_st.mixer_streams[i].voice,
            paused);
   audio_driver_mixer_release();
}

void audio_driver_mixer_stream_set_avail(unsigned i, size_t avail)
{
   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return;
   audio_driver_mixer_hold();
   if (     audio_driver_st.mixer_streams[i].state != AUDIO_STREAM_STATE_NONE
         && audio_driver_st.mixer_streams[i].voice)
      audio_mixer_voice_set_avail(audio_driver_st.mixer_streams[i].voice,
            avail);
   audio_driver_mixer_release();
}

enum audio_mixer_state audio_driver_mixer_get_stream_state(unsigned i)
{
   enum audio_mixer_state state;
   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return AUDIO_STREAM_STATE_NONE;
   audio_driver_mixer_hold();
   state = audio_driver_st.mixer_streams[i].state;
   audio_driver_mixer_release();
   return state;
}

static void audio_driver_mixer_play_stream_held(unsigned i, unsigned type,
      audio_mixer_stop_cb_t stop_cb)
{
   audio_mixer_stream_t *stream = &audio_driver_st.mixer_streams[i];
   if (stream->state != AUDIO_STREAM_STATE_STOPPED)
      return;
   stream->stop_cb = stop_cb;
   audio_driver_mixer_voice_start(i,
         type == AUDIO_STREAM_STATE_PLAYING_LOOPED, 1.0f,
         audio_driver_mixer_use_s16(retro_atomic_load_acquire_int(
               &audio_driver_st.core_float_seen) != 0));
   stream->state = (enum audio_mixer_state)type;
   audio_driver_mixer_playing_add(1);
}

static void audio_driver_mixer_play_stream_internal(unsigned i,
      unsigned type, audio_mixer_stop_cb_t stop_cb, bool restart)
{
   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return;
   audio_driver_mixer_hold();
   if (restart)
      audio_driver_mixer_stop_stream_held(i);
   audio_driver_mixer_play_stream_held(i, type, stop_cb);
   audio_driver_mixer_release();
}

#if defined(HAVE_MENU)
static void audio_driver_load_menu_bgm_callback(retro_task_t *task,
      void *task_data, void *user_data, const char *error)
{
   if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
      audio_driver_mixer_play_menu_sound_looped(AUDIO_MIXER_SYSTEM_SLOT_BGM);
}
#endif

static void audio_driver_load_system_sound(const char *path,
      retro_task_callback_t cb, unsigned slot)
{
   char *loaded = audio_driver_system_sound_path[slot - AUDIO_MIXER_MAX_STREAMS];
   bool held;

   audio_driver_mixer_hold();
   held = audio_driver_st.mixer_streams[slot].handle != NULL;
   audio_driver_mixer_release();
   if (held && string_is_equal(loaded, path))
   {
      /* What the load would have gone on to do - the menu music's
       * play, which leaves a playing sound alone */
      if (cb)
         cb(NULL, NULL, NULL, NULL);
      return;
   }
   strlcpy(loaded, path, PATH_MAX_LENGTH);
   task_push_audio_mixer_load(path, cb, NULL, true,
         AUDIO_MIXER_SLOT_SELECTION_MANUAL, slot);
}

static bool audio_sound_path_emit(void *ctx, const char *path, int type)
{
   (void)type;
   return audio_device_list_append((struct audio_device_list*)ctx, path, 0);
}

static bool audio_sound_paths_append(struct audio_device_list *paths, const char *dir)
{
   dir_list_iter_t *iter = dir_list_iter_new_path_sink(dir, MENU_SOUND_FORMATS,
         false, false, false, audio_sound_path_emit, paths);
   int status;
   if (!iter)
      return false;
   status = dir_list_iter_step(iter, NULL, NULL);
   dir_list_iter_free(iter);
   return status == 1;
}

static struct audio_device_list *audio_sound_paths_new(const char *dir)
{
   struct audio_device_list *paths = audio_device_list_new();
   if (paths && !audio_sound_paths_append(paths, dir))
   {
      audio_device_list_free(paths);
      return NULL;
   }
   return paths;
}

void audio_driver_load_system_sounds(void)
{
   char basename_noext[NAME_MAX_LENGTH];
   char sounds_path[PATH_MAX_LENGTH];
   char sounds_fallback_path[PATH_MAX_LENGTH];
   settings_t *settings                  = config_get_ptr();
   const char *dir_assets                = settings->paths.directory_assets;
   const bool audio_enable_menu          = settings->bools.audio_enable_menu;
   const bool audio_enable_menu_ok       = audio_enable_menu && settings->bools.audio_enable_menu_ok;
   const bool audio_enable_menu_cancel   = audio_enable_menu && settings->bools.audio_enable_menu_cancel;
   const bool audio_enable_menu_notice   = audio_enable_menu && settings->bools.audio_enable_menu_notice;
   const bool audio_enable_menu_scroll   = audio_enable_menu && settings->bools.audio_enable_menu_scroll;
   const bool audio_enable_cheevo_unlock = settings->bools.cheevos_unlock_sound_enable;
   const char *path_ok                   = NULL;
   const char *path_cancel               = NULL;
   const char *path_notice               = NULL;
   const char *path_notice_back          = NULL;
#if defined(HAVE_MENU)
   const bool audio_enable_menu_bgm      = audio_enable_menu && settings->bools.audio_enable_menu_bgm;
   const char *path_bgm                  = NULL;
#endif
   const char *path_cheevo_unlock        = NULL;
   const char *path_up                   = NULL;
   const char *path_down                 = NULL;
   struct audio_device_list *list              = NULL;
   size_t primary_count                  = 0;
   size_t count, i;

   if (!audio_enable_menu && !audio_enable_cheevo_unlock)
      return;

   sounds_path[0] = basename_noext[0] ='\0';

   fill_pathname_join_special(
         sounds_fallback_path,
         dir_assets,
         "sounds",
         sizeof(sounds_fallback_path));

   fill_pathname_application_special(
         sounds_path,
         sizeof(sounds_path),
         APPLICATION_SPECIAL_DIRECTORY_ASSETS_SOUNDS);

   list = audio_sound_paths_new(sounds_path);
   if (list)
   {
      count = primary_count = list->size;
      /* Append directly so the fallback names have just one owner. On
       * failure, ignore any partial append but still free it with list. */
      if (!string_is_equal(sounds_path, sounds_fallback_path) &&
            audio_sound_paths_append(list, sounds_fallback_path))
         count = list->size;
   }
   else
   {
      list = audio_sound_paths_new(sounds_fallback_path);
      if (!list)
         return;
      count = list->size;
   }

   for (i = 0; i < count; i++)
   {
      const char *path = list->entries[i].name;
      const char *ext  = path_get_extension(path);

      if (audio_driver_mixer_extension_supported(ext))
      {
         const char **slot;
         basename_noext[0] = '\0';
         fill_pathname(basename_noext, path_basename(path), "",
               sizeof(basename_noext));

         if (string_is_equal_noncase(basename_noext, "ok"))
            slot = &path_ok;
         else if (string_is_equal_noncase(basename_noext, "cancel"))
            slot = &path_cancel;
         else if (string_is_equal_noncase(basename_noext, "notice"))
            slot = &path_notice;
         else if (string_is_equal_noncase(basename_noext, "notice_back"))
            slot = &path_notice_back;
#if defined(HAVE_MENU)
         else if (string_is_equal_noncase(basename_noext, "bgm"))
            slot = &path_bgm;
#endif
         else if (string_is_equal_noncase(basename_noext, "unlock"))
            slot = &path_cheevo_unlock;
         else if (string_is_equal_noncase(basename_noext, "up"))
            slot = &path_up;
         else if (string_is_equal_noncase(basename_noext, "down"))
            slot = &path_down;
         else
            continue;

         /* A supplemented listing keeps only the first occurrence of
          * each fallback path, including case-only filename variants. */
         if (primary_count && i >= primary_count)
         {
            size_t j;
            for (j = 0; j < i; j++)
               if (string_is_equal_noncase(list->entries[j].name, path))
                  break;
            if (j < i)
               continue;
         }
         *slot = path;
      }
   }

   if (path_ok && audio_enable_menu_ok)
      audio_driver_load_system_sound(path_ok, NULL, AUDIO_MIXER_SYSTEM_SLOT_OK);
   if (path_cancel && audio_enable_menu_cancel)
      audio_driver_load_system_sound(path_cancel, NULL, AUDIO_MIXER_SYSTEM_SLOT_CANCEL);
   if (audio_enable_menu_notice)
   {
      if (path_notice)
         audio_driver_load_system_sound(path_notice, NULL, AUDIO_MIXER_SYSTEM_SLOT_NOTICE);
      if (path_notice_back)
          audio_driver_load_system_sound(path_notice_back, NULL, AUDIO_MIXER_SYSTEM_SLOT_NOTICE_BACK);
   }

#if defined(HAVE_MENU)
   if (path_bgm && audio_enable_menu_bgm)
      audio_driver_load_system_sound(path_bgm, audio_driver_load_menu_bgm_callback, AUDIO_MIXER_SYSTEM_SLOT_BGM);
#endif

   if (path_cheevo_unlock && audio_enable_cheevo_unlock)
      audio_driver_load_system_sound(path_cheevo_unlock, NULL, AUDIO_MIXER_SYSTEM_SLOT_ACHIEVEMENT_UNLOCK);

   if (audio_enable_menu_scroll)
   {
      if (path_up)
         audio_driver_load_system_sound(path_up, NULL, AUDIO_MIXER_SYSTEM_SLOT_UP);
      if (path_down)
         audio_driver_load_system_sound(path_down, NULL, AUDIO_MIXER_SYSTEM_SLOT_DOWN);
   }

   audio_device_list_free(list);
}

void audio_driver_mixer_play_stream(unsigned i)
{
   audio_driver_mixer_play_stream_internal(i, AUDIO_STREAM_STATE_PLAYING,
         audio_mixer_play_stop_cb, false);
}

void audio_driver_mixer_play_menu_sound_looped(unsigned i)
{
   audio_driver_mixer_play_stream_internal(i,
         AUDIO_STREAM_STATE_PLAYING_LOOPED, audio_mixer_menu_stop_cb, false);
}

void audio_driver_mixer_play_menu_sound(unsigned i)
{
   audio_driver_mixer_play_stream_internal(i, AUDIO_STREAM_STATE_PLAYING,
         audio_mixer_menu_stop_cb, true);
}

void audio_driver_mixer_play_scroll_sound(bool direction_up)
{
   settings_t *settings          = config_get_ptr();
   bool        audio_enable_menu = settings->bools.audio_enable_menu;
   bool audio_enable_menu_scroll = settings->bools.audio_enable_menu_scroll;
   if (audio_enable_menu && audio_enable_menu_scroll)
      audio_driver_mixer_play_menu_sound(direction_up
            ? AUDIO_MIXER_SYSTEM_SLOT_UP : AUDIO_MIXER_SYSTEM_SLOT_DOWN);
}

void audio_driver_mixer_play_stream_looped(unsigned i)
{
   audio_driver_mixer_play_stream_internal(i,
         AUDIO_STREAM_STATE_PLAYING_LOOPED, audio_mixer_play_stop_cb, false);
}

void audio_driver_mixer_play_stream_sequential(unsigned i)
{
   audio_driver_mixer_play_stream_internal(i,
         AUDIO_STREAM_STATE_PLAYING_SEQUENTIAL,
         audio_mixer_play_stop_sequential_cb, false);
}

float audio_driver_mixer_get_stream_volume(unsigned i)
{
   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return 0.0f;

   return audio_driver_st.mixer_streams[i].volume;
}

void audio_driver_mixer_set_stream_volume(unsigned i, float vol)
{
   audio_mixer_voice_t *voice;

   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return;

   audio_driver_mixer_hold();
   audio_driver_st.mixer_streams[i].volume = vol;
   if ((voice = audio_driver_st.mixer_streams[i].voice))
      audio_mixer_voice_set_volume(voice, DB_TO_GAIN(vol));
   audio_driver_mixer_release();
}

static void audio_driver_mixer_stop_stream_held(unsigned i)
{
   audio_mixer_stream_t *stream = &audio_driver_st.mixer_streams[i];
   switch (stream->state)
   {
      case AUDIO_STREAM_STATE_PLAYING:
      case AUDIO_STREAM_STATE_PLAYING_LOOPED:
      case AUDIO_STREAM_STATE_PLAYING_SEQUENTIAL:
         /* A play the mix has finished is over already, and its voice
          * may be another slot's now. */
         if (audio_driver_mixer_voice_live(stream))
            audio_mixer_stop(stream->voice);
         stream->voice    = NULL;
         stream->play_tag = 0;
         stream->state    = AUDIO_STREAM_STATE_STOPPED;
         stream->volume   = 1.0f;
         audio_driver_mixer_playing_add(-1);
         break;
      case AUDIO_STREAM_STATE_STOPPED:
      case AUDIO_STREAM_STATE_NONE:
         break;
   }
}

void audio_driver_mixer_stop_stream(unsigned i)
{
   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return;
   audio_driver_mixer_hold();
   audio_driver_mixer_stop_stream_held(i);
   audio_driver_mixer_release();
}

static void audio_driver_mixer_remove_stream_held(unsigned i)
{
   audio_mixer_stream_t *stream = &audio_driver_st.mixer_streams[i];
   if (stream->state == AUDIO_STREAM_STATE_NONE)
      return;
   audio_driver_mixer_stop_stream_held(i);
   if (stream->handle)
      audio_mixer_destroy(stream->handle);
   /* A stream loaded without a basename - every menu sound - carries a
    * NULL name. */
   if (stream->name)
      free(stream->name);
   stream->state   = AUDIO_STREAM_STATE_NONE;
   stream->stop_cb = NULL;
   stream->volume  = 0.0f;
   stream->handle  = NULL;
   stream->voice   = NULL;
   stream->name    = NULL;
}

void audio_driver_mixer_remove_stream_clocked(unsigned i,
      audio_mixer_voice_t *voice, size_t serial)
{
   size_t current = 0;
   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS || !voice || !serial)
      return;
   audio_driver_mixer_hold();
   if (audio_driver_st.mixer_streams[i].voice == voice
         && audio_mixer_voice_clock(voice, NULL, NULL, &current)
         && current == serial)
      audio_driver_mixer_remove_stream_held(i);
   audio_driver_mixer_release();
}

void audio_driver_mixer_remove_stream(unsigned i)
{
   if (i >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return;
   audio_driver_mixer_hold();
   audio_driver_mixer_remove_stream_held(i);
   audio_driver_mixer_release();
}

bool audio_driver_mixer_toggle_mute(void)
{
   audio_driver_st.mixer_mute_enable  =
      !audio_driver_st.mixer_mute_enable;
   return true;
}
#endif

bool audio_driver_enable_callback(void)
{
#ifdef HAVE_PYROWAVE
   if (record_pyrowave_receiver_audio_enabled()) return true;
#endif
   if (!audio_driver_st.callback.callback)
      return false;
   if (audio_driver_st.callback.set_state)
      audio_driver_st.callback.set_state(true);
   return true;
}

bool audio_driver_disable_callback(void)
{
#ifdef HAVE_PYROWAVE
   if (record_pyrowave_receiver_audio_enabled()) return true;
#endif
   if (!audio_driver_st.callback.callback)
      return false;

   if (audio_driver_st.callback.set_state)
      audio_driver_st.callback.set_state(false);
   return true;
}

bool audio_driver_callback(void)
{
   /* Runs on the audio thread: read the main thread's published
    * snapshot, not the runloop, menu or settings themselves.
    *
    * The snapshot alone is not enough here: it is republished around
    * retro_run and driver start and stop, and a pause is exactly when
    * retro_run stops being called, so the pause it announces is the
    * one state the snapshot cannot be trusted to carry. core_silenced
    * is stored by audio_driver_pause_fade() on every pause, resume and
    * menu transition, so it is current when the snapshot is not.
    * Without it this loop kept invoking the core's callback behind the
    * menu, rendering audio for the delivery gates to drop against the
    * same core_silenced word, and asked again at the idle interval for
    * as long as the menu stayed open. */
   int  snap        = retro_atomic_load_acquire_int(
         &audio_driver_st.runloop_snapshot);
   bool core_paused = audio_driver_callback_paused(snap);
#ifdef HAVE_PYROWAVE
   record_pyrowave_receiver_audio_control(false);
   if (record_pyrowave_receiver_audio_enabled())
   {
      return record_pyrowave_receiver_audio_run();
   }
#endif

#ifdef HAVE_THREADS
   if (audio_driver_st.pipe_threaded)
   {
#ifdef HAVE_MENU
      uint64_t accepted;
#endif
      (void)core_paused;
      audio_driver_pipeline_pause_apply(&audio_driver_st, true);
#ifdef HAVE_MENU
      accepted = (snap & AUDIO_SNAP_MENU_SOURCE) ? audio_driver_st.sink_accepted : 0;
#endif
      if (audio_driver_st.pipe_transport)
         audio_driver_transport_consume(&audio_driver_st);
      else
         audio_driver_pipeline_consume(&audio_driver_st);
#ifdef HAVE_MENU
      /* Menu silence has no producer wait on a failed sink. */
      if (snap & AUDIO_SNAP_MENU_SOURCE)
         return audio_driver_st.sink_accepted != accepted;
#endif
      return true;
   }
#endif

   /* A pause's tail is written here while the core is not called. */
   audio_driver_inline_settle(&audio_driver_st);
   if (!audio_driver_st.callback.callback)
      return false;

   /* This callback owns inline source timing; the main frame must not reset it. */
   if (core_paused || !(snap & AUDIO_SNAP_FASTMOTION))
      audio_driver_ff_mult_invalidate(&audio_driver_st);

   if (!core_paused)
   {
      /* Counted at every device write this thread makes, whichever
       * route the core's samples take to it. */
      uint64_t offered = audio_driver_st.sink_offered_raw;
      uint64_t accepted = audio_driver_st.sink_accepted;
      if (audio_driver_st.inline_transport)
         audio_driver_st.inline_transport->source_progress = false;

      audio_driver_st.callback.callback();
      /* The core rendered on this (audio) thread; deliver it now rather
       * than holding a partial chunk across callbacks. */
      if (audio_driver_st.data_ptr)
         audio_driver_sample_accum_flush(&audio_driver_st);

      /* Bounded stretch lookahead may consume several batches before a write. */
      if (audio_driver_st.sink_offered_raw != offered
            || audio_driver_st.sink_accepted != accepted
            || (audio_driver_st.inline_transport
               && audio_driver_st.inline_transport->source_progress))
         return true;
   }

   /* No device write or bounded transport input: park before asking again. */
   return false;
}

bool audio_driver_has_callback(void)
{
#ifdef HAVE_PYROWAVE
   if (record_pyrowave_receiver_audio_enabled()) return true;
#endif
   return audio_driver_st.callback.callback != NULL;
}

static INLINE bool audio_driver_alive(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   const audio_driver_t *audio    = audio_st->current_audio;
   if (audio && audio->alive && audio_st->context_audio_data)
      return audio->alive(audio_st->context_audio_data);
   return false;
}

bool audio_driver_start(bool is_shutdown)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   const audio_driver_t *audio    = audio_st->current_audio;
   if (
            !audio
         || !audio->start
         || !audio_st->context_audio_data)
      goto error;
   /* Set before the driver's start(): the wrapper's start releases its
    * thread, which reads flags from then on, so the write has to be
    * ordered before that release by the wrapper's own lock. */
   audio_driver_publish_runloop();
   AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_STARTED);
   if (!audio->start(audio_st->context_audio_data, is_shutdown))
   {
      AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_STARTED);
      goto error;
   }
   /* Started while away, by a reinit or by the background save: the
    * runloop stops it again before it next waits */
   audio_st->away         = false;
   audio_st->away_stopped = false;

   if (!is_shutdown)
      RARCH_DBG("[Audio] Started audio driver: \"%s\".\n",
            audio_driver_get_ident());
   else
      RARCH_DBG("[Audio] Shutdown audio driver: \"%s\".\n",
            audio_driver_get_ident());

   return true;

error:
   RARCH_ERR("%s\n",
         msg_hash_to_str(MSG_FAILED_TO_START_AUDIO_DRIVER));
   AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_ACTIVE);
   return false;
}

/* The driver's buffer as opened, in milliseconds of the output format
 * at the output rate: what buffer_size() reported at init, which is
 * what the latency setting asked for as far as the driver could honour
 * it. Zero when no driver is up or it reports no buffer. Half of it is
 * where rate control holds the fill, so half of it in time is the
 * latency heard from the driver at steady state. */
void audio_driver_set_device_period(size_t frames)
{
   audio_driver_st.device_period_frames = frames;
}

void audio_driver_set_device_latency(size_t frames)
{
   audio_driver_st.device_latency_frames = frames;
}

double audio_driver_get_device_latency_ms(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   settings_t *settings           = config_get_ptr();
   unsigned    rate               = settings->uints.audio_output_sample_rate;

   if (!audio_st->current_audio || !audio_st->device_latency_frames || !rate)
      return 0.0;
   return (double)audio_st->device_latency_frames * 1000.0 / rate;
}

double audio_driver_get_buffer_latency_ms(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   settings_t *settings           = config_get_ptr();
   unsigned    rate               = settings->uints.audio_output_sample_rate;
   size_t      frame_bytes        = audio_driver_dev_frame_bytes(audio_st);

   if (!audio_st->current_audio || !audio_st->buffer_size || !rate)
      return 0.0;
   return (double)audio_st->buffer_size / frame_bytes * 1000.0 / rate;
}

bool audio_driver_take_reinit_request(void)
{
   /* fetch-and with zero: the old value, and none left. Exchange
    * would do, but is not on every backend of retro_atomic.h - the
    * volatile fallback, which the PS2 and older ARM toolchains take,
    * has no CAS-class operations; fetch-and is on all of them. */
   bool requested = retro_atomic_fetch_and_int(&audio_driver_st.reinit_request, 0) != 0;
   const audio_driver_t *audio = audio_driver_st.current_audio;
   settings_t *settings;
   retro_time_t now;

   /* By the clock, not by frames: a write to a dead device can wait out
    * its bound, and the frames get slow just then. */
   if (!requested && audio && audio->lost && audio_driver_st.context_audio_data
         && (now = cpu_features_get_time_usec()) >= audio_driver_st.lost_poll_at)
   {
      audio_driver_st.lost_poll_at = now + 250000;
      if (audio->lost(audio_driver_st.context_audio_data))
      {
         RARCH_WARN("[Audio] The output device was lost.\n");
         requested = true;
      }
   }

   if (!requested && !audio_driver_st.reinit_retry_at)
      return false;

   settings = config_get_ptr();
   if (!settings->bools.audio_enable)
   {
      audio_driver_st.reinit_retry_at = 0;
      audio_driver_st.reinit_tries    = 0;
      return requested;
   }

   /* A failed open - the server is still restarting, the only device
    * is still unplugged - leaves nothing to request another attempt.
    * A successful open, including a manual reinit, ends the retry once
    * it has lasted: a device that opens and is lost again at once is
    * held to the same intervals, not rebuilt every frame. */
   now = cpu_features_get_time_usec();
   if (audio_driver_st.context_audio_data
         && (AUDIO_FLAGS_GET(&audio_driver_st) & AUDIO_FLAG_ACTIVE))
   {
      if (!requested)
      {
         if (now >= audio_driver_st.reinit_retry_at)
         {
            audio_driver_st.reinit_retry_at = 0;
            audio_driver_st.reinit_tries    = 0;
         }
         return false;
      }
   }

   if (now < audio_driver_st.reinit_retry_at)
   {
      if (requested)
         retro_atomic_store_release_int(&audio_driver_st.reinit_request, 1);
      return false;
   }
   if (audio_driver_st.reinit_tries < 5)
      audio_driver_st.reinit_tries++;
   audio_driver_st.reinit_retry_at = now
         + (retro_time_t)audio_driver_st.reinit_tries * 1000000;
   return true;
}

void audio_driver_set_float_gate(audio_driver_float_gate_t gate)
{
   audio_driver_st.float_gate = gate;
}

/* Negotiation runs on the source owner, between audio callbacks. */
/* Negotiated on the source owner, the thread that holds the inline
 * state; see audio_driver_inline_claim(). */
static void audio_driver_inline_format_apply(audio_driver_state_t *audio_st,
      bool floating, bool multi)
{
   struct audio_inline_transport *t = audio_st->inline_transport;
   unsigned channels;
   if (audio_st->pipe_threaded || !t)
      return;
   /* Keep the canonical arena when returning to stereo. */
   channels = multi ? AUDIO_PIPE_CANON_CHANNELS : t->channels;
   if (t->floating == floating && t->channels == channels)
      return;
   if (audio_st->data_ptr)
      audio_driver_sample_accum_flush(audio_st);
   audio_driver_inline_free(audio_st);
   audio_driver_reset_resamplers(audio_st);
   audio_st->last_flush_time = 0;
   audio_st->avg_flush_delta = 0;
   audio_st->avg_expected_delta = 0;
   /* A format boundary discards the old tail. Allocation failure leaves
    * ordinary native playback available until audio reinitialization. */
   audio_driver_inline_prepare(audio_st, floating, channels);
}

static void audio_driver_inline_set_format(audio_driver_state_t *audio_st,
      bool floating, bool multi)
{
   if (audio_st->pipe_threaded)
      return;
#ifdef HAVE_THREADS
   retro_atomic_store_release_int(&audio_st->inline_format,
         (multi ? 2 : 0) | (floating ? 1 : 0));
   audio_driver_request_post(audio_st, &audio_st->inline_format_seq);
   audio_driver_inline_kick(audio_st);
#else
   audio_driver_inline_format_apply(audio_st, floating, multi);
#endif
}

void audio_driver_set_core_multi(bool core_multi)
{
   audio_driver_inline_set_format(&audio_driver_st,
         audio_driver_st.core_float, core_multi);
   audio_driver_st.core_multi = core_multi;
}

#ifdef HAVE_THREADS
static void audio_driver_transport_clear(audio_driver_state_t *audio_st)
{
   audio_st->pipe_transport_follow = 0;
   audio_st->pipe_pending = NULL;
   audio_st->pipe_pending_bytes = 0;
   audio_driver_state_lock();
   audio_driver_reset_resamplers(audio_st);
   audio_driver_state_unlock();
   audio_pipeline_stretch_free(audio_st->pipe_transport);
   audio_st->pipe_transport = NULL;
   audio_pipeline_stretch_free(audio_st->pipe_transport_suspended);
   audio_st->pipe_transport_suspended = NULL;
   if (audio_st->pipe_transport_output)
      memalign_free(audio_st->pipe_transport_output);
   audio_st->pipe_transport_output = NULL;
   audio_st->pipe_transport_serial = audio_st->pipe_transport_search = 0;
   audio_st->pipe_transport_rate = 0;
   audio_st->pipe_transport_mode = AUDIO_TRANSPORT_NONE;
}

/* A stage and its output for the pipeline as it is, touching nothing. */
static bool audio_driver_transport_stage_new(audio_driver_state_t *audio_st,
      unsigned rate, uint32_t search_channels, bool floating,
      audio_pipeline_stretch_t **stage, void **output)
{
   size_t frame = audio_st->pipe_channels * (floating ? sizeof(float) : sizeof(int16_t));
   size_t frames = audio_st->pipe_pass_frames;
   if (rate < 8000 || rate > 192000 || !audio_st->pipe_channels
         || audio_st->pipe_channels > AUDIO_PIPE_CANON_CHANNELS || !frames
         || frames > SIZE_MAX / frame) return false;
   *output = memalign_alloc(64, frames * frame);
   if (!*output) return false;
   *stage = audio_pipeline_stretch_new(rate, audio_st->pipe_channels,
         floating, search_channels, &audio_st->pipe_ring,
         &audio_st->pipe_layouts, *output, frames);
   if (!*stage)
   {
      memalign_free(*output);
      *output = NULL;
      return false;
   }
   return true;
}

static bool audio_driver_transport_bind(audio_driver_state_t *audio_st,
      unsigned rate, uint32_t search_channels, bool floating)
{
   audio_pipeline_stretch_t *stage;
   void *output;
   uint8_t follow = audio_st->pipe_transport_follow;
   if (!audio_driver_transport_stage_new(audio_st, rate, search_channels,
            floating, &stage, &output))
      return false;
   audio_driver_transport_clear(audio_st);
   /* Both owners are parked and the source is empty. Start at an aligned
    * physical frame, retaining the latest published processing request. */
   {
      audio_pipeline_layout_t *metadata = &audio_st->pipe_layouts;
      uint32_t control = metadata->published_control;
      uint32_t cutoff = metadata->published_cutoff;
      unsigned layout = metadata->published_layout;
      retro_spsc_clear(&audio_st->pipe_ring);
      audio_driver_pipe_marks_clear(audio_st);
      audio_pipeline_layout_init(metadata, layout);
      metadata->published_control = metadata->current_control = control;
      metadata->published_cutoff = metadata->current_cutoff = cutoff;
   }
   audio_st->pipe_transport = stage;
   audio_st->pipe_transport_follow = follow;
   audio_st->pipe_transport_output = output;
   audio_st->pipe_transport_rate = rate;
   audio_st->pipe_transport_search = search_channels;
   audio_st->pipe_transport_mode = AUDIO_TRANSPORT_RUNNING;
   return true;
}

/* With the consumer parked, or no wrapper: carried out in place. */
static void audio_driver_transport_control(void *userdata)
{
   struct audio_transport_prepare *request = (struct audio_transport_prepare*)userdata;
   audio_driver_state_t *audio_st = &audio_driver_st;
   if (request->action == AUDIO_TRANSPORT_RELEASE)
   {
      if (audio_st->pipe_transport || audio_st->pipe_transport_suspended)
         audio_driver_transport_clear(audio_st);
      request->result = true;
   }
   else if (request->action == AUDIO_TRANSPORT_SUSPEND)
   {
      request->result = audio_driver_transport_discard(0, false);
      if (request->result)
      {
         audio_st->pipe_transport_suspended = audio_st->pipe_transport;
         audio_st->pipe_transport = NULL;
         audio_st->pipe_transport_mode = AUDIO_TRANSPORT_SUSPENDED;
      }
   }
   else if (audio_st->pipe_threaded
         && audio_st->current_audio && audio_st->current_audio->wait_writable
         && audio_st->context_audio_data
         && !retro_spsc_read_avail(&audio_st->pipe_ring)
         && !audio_st->pipe_pending_bytes)
   {
      if (request->action == AUDIO_TRANSPORT_RESUME)
      {
         request->result = audio_st->pipe_transport_suspended != NULL;
         if (request->result)
         {
            audio_pipeline_layout_t *q = &audio_st->pipe_layouts;
            retro_spsc_clear(&audio_st->pipe_ring);
            audio_driver_pipe_marks_clear(audio_st);
            audio_pipeline_layout_init(q, q->published_layout);
            audio_st->pipe_transport = audio_st->pipe_transport_suspended;
            audio_st->pipe_transport_suspended = NULL;
            audio_st->pipe_transport_mode = AUDIO_TRANSPORT_RUNNING;
            audio_pipeline_stretch_discard(audio_st->pipe_transport, 0);
         }
      }
      else
      {
         request->result = audio_driver_transport_bind(audio_st,
               request->rate, request->search, audio_st->pipe_float);
         if (request->result) audio_st->pipe_transport_follow = 0;
      }
      if (request->result && request->control)
      {
         audio_pipeline_layout_t *q = &audio_st->pipe_layouts;
         q->published_control = q->current_control = request->control;
         q->published_cutoff = q->current_cutoff = request->cutoff;
      }
   }
}

static bool audio_driver_transport_pending(const audio_driver_state_t *audio_st)
{
   return retro_atomic_load_relaxed_int(&audio_st->pipe_transport_seq)
      != retro_atomic_load_acquire_int(&audio_st->pipe_transport_seen);
}

static void audio_driver_transport_handover_free(
      struct audio_transport_handover *h)
{
   audio_pipeline_stretch_free(h->stage);
   audio_pipeline_stretch_free(h->old_stage);
   audio_pipeline_stretch_free(h->old_suspended);
   if (h->output)
      memalign_free(h->output);
   if (h->old_output)
      memalign_free(h->old_output);
   memset(h, 0, sizeof(*h));
}

static void audio_driver_transport_drop(audio_driver_state_t *audio_st)
{
   audio_driver_transport_handover_free(&audio_driver_transport_req);
   retro_atomic_store_release_int(&audio_st->pipe_transport_seen,
         retro_atomic_load_relaxed_int(&audio_st->pipe_transport_seq));
}

/* The consumer's, before a pass, inside its bracket. False leaves it for
 * a later pass: a short device write is still to finish first. */
static bool audio_driver_transport_install(audio_driver_state_t *audio_st)
{
   struct audio_transport_handover *h = &audio_driver_transport_req;
   audio_pipeline_layout_t *q         = &audio_st->pipe_layouts;
   switch (h->action)
   {
      case AUDIO_TRANSPORT_SUSPEND:
         if (audio_st->pipe_transport)
            audio_pipeline_stretch_discard(audio_st->pipe_transport, 0);
         audio_st->pipe_transport_suspended = audio_st->pipe_transport;
         audio_st->pipe_transport           = NULL;
         break;
      case AUDIO_TRANSPORT_RESUME:
         if (audio_st->pipe_pending_bytes)
            return false;
         if (audio_st->pipe_transport_suspended)
            audio_pipeline_stretch_discard(audio_st->pipe_transport_suspended, 0);
         audio_st->pipe_transport           = audio_st->pipe_transport_suspended;
         audio_st->pipe_transport_suspended = NULL;
         break;
      case AUDIO_TRANSPORT_PREPARE:
         if (audio_st->pipe_pending_bytes)
            return false;
         /* fall through */
      default:
         h->old_stage                       = audio_st->pipe_transport;
         h->old_suspended                   = audio_st->pipe_transport_suspended;
         h->old_output                      = audio_st->pipe_transport_output;
         audio_st->pipe_transport           = h->stage;
         audio_st->pipe_transport_output    = h->output;
         audio_st->pipe_transport_suspended = NULL;
         audio_st->pipe_transport_serial    = 0;
         h->stage                           = NULL;
         h->output                          = NULL;
         break;
   }
   if (h->action != AUDIO_TRANSPORT_RESUME)
   {
      audio_st->pipe_pending       = NULL;
      audio_st->pipe_pending_bytes = 0;
      audio_driver_reset_resamplers(audio_st);
   }
   if (h->control)
   {
      q->current_control = h->control;
      q->current_cutoff  = h->cutoff;
   }
   return true;
}

/* The producer's, at once: what the change does is decided here from the
 * transport as decided so far, and the running consumer installs it
 * before its next pass, so neither waits for the other. A resume and a
 * prepare want the source drained, as they did; the processing request
 * goes into the metadata queue behind what is already there. */
static void audio_driver_transport_handover(audio_driver_state_t *audio_st,
      struct audio_transport_prepare *request)
{
   struct audio_transport_handover *h = &audio_driver_transport_req;
   audio_pipeline_layout_t *q         = &audio_st->pipe_layouts;
   bool drained                       = audio_st->pipe_threaded
      && audio_st->current_audio && audio_st->current_audio->wait_writable
      && audio_st->context_audio_data
      && !retro_spsc_read_avail(&audio_st->pipe_ring);
   uint8_t mode                       = audio_st->pipe_transport_mode;

   request->result = false;
   if (     audio_driver_transport_pending(audio_st)
         ||    retro_atomic_load_relaxed_int(&audio_st->pipe_format_seq)
            != retro_atomic_load_acquire_int(&audio_st->pipe_format_seen))
      return;
   audio_driver_transport_handover_free(h);
   h->action = request->action;
   switch (request->action)
   {
      case AUDIO_TRANSPORT_RELEASE:
         request->result = true;
         if (mode == AUDIO_TRANSPORT_NONE)
            return;
         audio_st->pipe_transport_follow = 0;
         audio_st->pipe_transport_search = 0;
         audio_st->pipe_transport_rate   = 0;
         mode                            = AUDIO_TRANSPORT_NONE;
         break;
      case AUDIO_TRANSPORT_SUSPEND:
         if (mode != AUDIO_TRANSPORT_RUNNING)
            return;
         mode = AUDIO_TRANSPORT_SUSPENDED;
         break;
      case AUDIO_TRANSPORT_RESUME:
         if (mode != AUDIO_TRANSPORT_SUSPENDED || !drained)
            return;
         mode = AUDIO_TRANSPORT_RUNNING;
         break;
      default:
         if (!drained || !audio_driver_transport_stage_new(audio_st,
                  request->rate, request->search, audio_st->pipe_float,
                  &h->stage, &h->output))
            return;
         audio_st->pipe_transport_follow = 0;
         audio_st->pipe_transport_rate   = request->rate;
         audio_st->pipe_transport_search = request->search;
         mode                            = AUDIO_TRANSPORT_RUNNING;
         break;
   }
   if (     request->control
         && (request->action == AUDIO_TRANSPORT_RESUME
            || request->action == AUDIO_TRANSPORT_PREPARE))
   {
      uint32_t cutoff = q->published_cutoff;
      q->published_cutoff = request->cutoff;
      if (!audio_pipeline_layout_event(q,
               retro_atomic_load_relaxed_size(&audio_st->pipe_ring.head),
               q->published_layout, request->control))
      {
         q->published_cutoff = cutoff;
         audio_driver_transport_handover_free(h);
         return;
      }
      h->control = request->control;
      h->cutoff  = request->cutoff;
   }
   audio_st->pipe_transport_mode = mode;
   request->result               = true;
   audio_driver_request_post(audio_st, &audio_st->pipe_transport_seq);
   audio_driver_pipeline_signal(audio_st);
}

static void audio_driver_transport_transaction(struct audio_transport_prepare *request)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   if (     audio_st->current_audio
         && string_is_equal(audio_st->current_audio->ident, "audio-thread"))
   {
      if (!audio_thread_parked(audio_st->context_audio_data))
      {
         audio_driver_transport_handover(audio_st, request);
         return;
      }
      /* Parked: what it has yet to install is installed here first, a
       * short write it was finishing given up as a stop gives it up. */
      if (audio_driver_transport_pending(audio_st))
      {
         audio_st->pipe_pending       = NULL;
         audio_st->pipe_pending_bytes = 0;
         audio_driver_state_lock();
         audio_driver_requests_apply(audio_st, false);
         audio_driver_state_unlock();
      }
      audio_driver_transport_handover_free(&audio_driver_transport_req);
   }
   audio_driver_transport_control(request);
}

static bool audio_driver_transport_recover(bool resume, uint32_t tempo)
{
   struct audio_transport_prepare request;
   audio_driver_state_t *audio_st = &audio_driver_st;
   request.rate = 0; request.search = 0;
   request.control = (tempo == 65536 || audio_st->transport_lpf_only)
      ? tempo : tempo | AUDIO_PIPELINE_STRETCH;
   request.cutoff = (audio_st->pipe_transport_follow & AUDIO_TRANSPORT_LOWPASS)
      ? audio_speed_lpf_cutoff(audio_st->pipe_transport_rate, tempo) : 0;
   request.action = resume ? AUDIO_TRANSPORT_RESUME : AUDIO_TRANSPORT_SUSPEND;
   request.result = false;
   audio_driver_transport_transaction(&request);
   return request.result;
}

static bool audio_driver_pipeline_transport_prepare(unsigned rate, uint32_t search_channels)
{
   struct audio_transport_prepare request;
   request.rate = rate; request.search = search_channels;
   request.control = request.cutoff = 0;
   request.action = AUDIO_TRANSPORT_PREPARE; request.result = false;
   audio_driver_transport_transaction(&request);
   return request.result;
}

static bool audio_driver_pipeline_transport_prepare_runloop(unsigned rate,
      uint32_t search_channels, bool lowpass)
{
   struct audio_transport_prepare request;
   uint32_t tempo;
   if (!audio_driver_transport_runloop_tempo(&tempo)) return false;
   request.rate = rate; request.search = search_channels;
   request.control = (tempo == 65536 || audio_driver_st.transport_lpf_only)
      ? tempo : tempo | AUDIO_PIPELINE_STRETCH;
   request.cutoff = lowpass ? audio_speed_lpf_cutoff(rate, tempo) : 0;
   request.action = AUDIO_TRANSPORT_PREPARE; request.result = false;
   audio_driver_transport_transaction(&request);
   return request.result;
}

static bool audio_driver_pipeline_transport_start_runloop(unsigned rate,
      uint32_t search_channels, bool lowpass)
{
   if (!audio_driver_pipeline_transport_prepare_runloop(rate, search_channels, lowpass))
      return false;
   audio_driver_st.pipe_transport_follow = AUDIO_TRANSPORT_FOLLOW | AUDIO_TRANSPORT_UPDATE
      | (lowpass ? AUDIO_TRANSPORT_LOWPASS : 0);
   return true;
}

void audio_driver_pipeline_transport_release(void)
{
   struct audio_transport_prepare request;
   request.rate = 0; request.search = 0;
   request.control = request.cutoff = 0;
   request.action = AUDIO_TRANSPORT_RELEASE; request.result = false;
   audio_driver_transport_transaction(&request);
}

/* With the consumer parked, or no wrapper: in place. */
static void audio_driver_pipe_set_format(audio_driver_state_t *audio_st)
{
   /* What the consumer had yet to install, installed. */
   if (     audio_driver_transport_pending(audio_st)
         ||    retro_atomic_load_relaxed_int(&audio_st->pipe_format_seq)
            != retro_atomic_load_acquire_int(&audio_st->pipe_format_seen))
   {
      audio_st->pipe_pending       = NULL;
      audio_st->pipe_pending_bytes = 0;
      audio_driver_state_lock();
      audio_driver_requests_apply(audio_st, false);
      audio_driver_state_unlock();
   }
   audio_driver_transport_handover_free(&audio_driver_transport_req);
   audio_driver_format_drop(audio_st);
   if (audio_st->pipe_float == audio_st->core_float)
      return;
   /* Empty source alone is not quiescence: the wrapper must also be parked. */
   if (!retro_spsc_read_avail(&audio_st->pipe_ring))
   {
      bool suspended = audio_st->pipe_transport_suspended != NULL;
      if ((audio_st->pipe_transport || suspended)
            && !audio_driver_transport_bind(audio_st, audio_st->pipe_transport_rate,
               audio_st->pipe_transport_search, audio_st->core_float))
         /* Keep the new source native even if optional state cannot be rebuilt. */
         audio_driver_transport_clear(audio_st);
      if (suspended && audio_st->pipe_transport)
      {
         audio_st->pipe_transport_suspended = audio_st->pipe_transport;
         audio_st->pipe_transport = NULL;
      }
      audio_st->pipe_float = audio_st->core_float;
      audio_st->pipe_frame_bytes = (size_t)audio_st->pipe_channels
            * (audio_st->pipe_float ? sizeof(float) : sizeof(int16_t));
   }
   audio_st->pipe_transport_mode = audio_st->pipe_transport
      ? AUDIO_TRANSPORT_RUNNING : audio_st->pipe_transport_suspended
      ? AUDIO_TRANSPORT_SUSPENDED : AUDIO_TRANSPORT_NONE;
}

static bool audio_driver_format_pending(const audio_driver_state_t *audio_st)
{
   return retro_atomic_load_relaxed_int(&audio_st->pipe_format_seq)
      != retro_atomic_load_acquire_int(&audio_st->pipe_format_seen);
}

static void audio_driver_format_handover_free(struct audio_format_handover *h)
{
   audio_pipeline_stretch_free(h->stage);
   audio_pipeline_stretch_free(h->old_stage);
   if (h->output)
      memalign_free(h->output);
   if (h->old_output)
      memalign_free(h->old_output);
   memset(h, 0, sizeof(*h));
}

static void audio_driver_format_drop(audio_driver_state_t *audio_st)
{
   audio_driver_format_handover_free(&audio_driver_format_req);
   retro_atomic_store_release_int(&audio_st->pipe_format_seen,
         retro_atomic_load_relaxed_int(&audio_st->pipe_format_seq));
}

/* The consumer's, before a pass. A populated ring keeps its native
 * format; drained, it takes the new one, with the transport's stage
 * replaced by the one made for it. */
static void audio_driver_format_install(audio_driver_state_t *audio_st)
{
   struct audio_format_handover *h = &audio_driver_format_req;
   bool suspended = audio_st->pipe_transport_suspended != NULL;
   bool replace   = h->drop_transport;
   if (!retro_spsc_read_avail(&audio_st->pipe_ring))
   {
      replace                    = replace || h->stage;
      audio_st->pipe_float       = h->floating;
      audio_st->pipe_frame_bytes = (size_t)audio_st->pipe_channels
            * (h->floating ? sizeof(float) : sizeof(int16_t));
   }
   if (!replace)
      return;
   h->old_stage  = suspended ? audio_st->pipe_transport_suspended
                             : audio_st->pipe_transport;
   h->old_output = audio_st->pipe_transport_output;
   audio_st->pipe_transport           = suspended ? NULL : h->stage;
   audio_st->pipe_transport_suspended = suspended ? h->stage : NULL;
   audio_st->pipe_transport_output    = h->output;
   audio_st->pipe_transport_serial    = 0;
   audio_st->pipe_pending             = NULL;
   audio_st->pipe_pending_bytes       = 0;
   audio_driver_reset_resamplers(audio_st);
   h->stage  = NULL;
   h->output = NULL;
}

/* The producer's: decided at once, installed by the running consumer
 * before its next pass. One at a time; the producer converts its
 * writes to whatever format the ring keeps meanwhile. */
static void audio_driver_format_handover(audio_driver_state_t *audio_st,
      bool floating)
{
   struct audio_format_handover *h = &audio_driver_format_req;
   if (audio_driver_format_pending(audio_st)
         || audio_driver_transport_pending(audio_st)
         || audio_st->pipe_float == floating)
      return;
   audio_driver_format_handover_free(h);
   h->floating = floating;
   if (     audio_st->pipe_transport_mode != AUDIO_TRANSPORT_NONE
         && !audio_driver_transport_stage_new(audio_st,
            audio_st->pipe_transport_rate, audio_st->pipe_transport_search,
            floating, &h->stage, &h->output))
   {
      /* Keep the new source native even if optional state cannot be rebuilt. */
      h->drop_transport                = true;
      audio_st->pipe_transport_follow  = 0;
      audio_st->pipe_transport_search  = 0;
      audio_st->pipe_transport_rate    = 0;
      audio_st->pipe_transport_mode    = AUDIO_TRANSPORT_NONE;
   }
   audio_driver_request_post(audio_st, &audio_st->pipe_format_seq);
   audio_driver_pipeline_signal(audio_st);
}
#endif

/* Installs @userdata where the consumer runs no pass: by the consumer
 * itself, between two, or by the caller while it is parked. */
static void audio_driver_rate_apply(void *userdata)
{
   struct audio_driver_rate_change *change =
         (struct audio_driver_rate_change*)userdata;
   audio_driver_state_t *audio_st         = &audio_driver_st;
   const retro_resampler_t *resampler     = audio_st->resampler;
   void *resampler_data                   = audio_st->resampler_data;
   retro_resampler_int16_t res16;

#ifdef HAVE_THREADS
   if (audio_st->pipe_threaded)
   {
      if (change->ring.buffer)
         retro_spsc_grow_into(&audio_st->pipe_ring, &change->ring);
      audio_st->pipe_pass_frames     = change->pass_frames;
   }
#endif
   if (!change->swap)
      return;

   /* Siblings of the front pair's instances; remade at the new ratio. */
   audio_driver_extra_free(audio_st);

   res16.data    = audio_st->resampler_data_int16;
   res16.process = audio_st->resampler_int16_process;
   res16.reset   = audio_st->resampler_int16_reset;
   res16.free    = audio_st->resampler_int16_free;
   res16.sibling = audio_st->resampler_int16_sibling;

   audio_st->input                   = change->input;
   audio_st->src_ratio_orig          = change->ratio;
   audio_st->src_ratio_curr          = change->ratio;
   audio_st->resampler               = change->resampler;
   audio_st->resampler_data          = change->resampler_data;
   audio_st->resampler_hq            = change->hq;
   audio_st->resampler_bypassed      = false;
   if (res16.data)
   {
      audio_st->resampler_data_int16    = change->res16.data;
      audio_st->resampler_int16_process = change->res16.process;
      audio_st->resampler_int16_reset   = change->res16.reset;
      audio_st->resampler_int16_free    = change->res16.free;
      audio_st->resampler_int16_sibling = change->res16.sibling;
   }
   /* The sink estimate's windows are in the old ratio. */
   audio_st->sink_bias               = 1.0;
   retro_atomic_store_release_int(&audio_st->sink_bias_q, 0);
   audio_st->sink_started            = 0;
   audio_st->sink_offered            = 0.0;
   audio_st->sink_refused            = 0.0;
   audio_st->sink_offered_raw        = 0;
   audio_st->sink_accepted           = 0;
   audio_st->sink_accepted_seen      = 0;
   audio_st->sink_applied            = 0;
   audio_st->sink_rate_hz            = 0.0;
   audio_st->sink_source_hz          = 0.0;
   audio_driver_update_drc_threshold(audio_st);

   change->resampler      = resampler;
   change->resampler_data = resampler_data;
   change->res16          = res16;
}

/* What a change holds that is not installed: the new resamplers and ring
 * before it is, the old ones after. */
static void audio_driver_rate_change_free(struct audio_driver_rate_change *change)
{
   if (change->resampler && change->resampler_data)
      change->resampler->free(change->resampler_data);
   if (change->res16.data && change->res16.free)
      change->res16.free(change->res16.data);
#ifdef HAVE_THREADS
   retro_spsc_free(&change->ring);
#endif
   change->resampler      = NULL;
   change->resampler_data = NULL;
   memset(&change->res16, 0, sizeof(change->res16));
}

#ifdef HAVE_THREADS

static bool audio_driver_rate_pending(const audio_driver_state_t *audio_st)
{
   return retro_atomic_load_relaxed_int(&audio_st->pipe_rate_seq)
      != retro_atomic_load_acquire_int(&audio_st->pipe_rate_seen);
}

static void audio_driver_rate_install(void)
{
   audio_driver_rate_apply(&audio_driver_rate_req);
}

/* With nothing left to run it: what the last change holds is freed, and
 * one never installed is dropped. */
static void audio_driver_rate_drop(audio_driver_state_t *audio_st)
{
   audio_driver_rate_change_free(&audio_driver_rate_req);
   retro_atomic_store_release_int(&audio_st->pipe_rate_seen,
         retro_atomic_load_relaxed_int(&audio_st->pipe_rate_seq));
}

#ifdef HAVE_DSP_FILTER
/* The input rate as the main thread is to see it: the one a change on
 * its way to the consumer carries. */
static float audio_driver_input_rate(const audio_driver_state_t *audio_st)
{
   if (audio_driver_rate_pending(audio_st))
      return audio_driver_rate_req.input;
   return audio_st->input;
}
#endif
#endif

/* Decided here, at once: the threaded pipeline's consumer installs the
 * change before its next pass, and the producer writes nothing until it
 * has, so neither waits on the other. Only a consumer parked, or none,
 * has it installed here. */
bool audio_driver_set_input_rate(double input)
{
   struct audio_driver_rate_change local;
   struct audio_driver_rate_change *change = &local;
   audio_driver_state_t *audio_st = &audio_driver_st;
   settings_t *settings           = config_get_ptr();
   bool swap;
#ifdef HAVE_THREADS
   bool handover                  = false;
#endif

   if (!(input > 0.0))
      return false;
   if (     !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
         || !audio_st->context_audio_data
         || !audio_st->resampler_data
         || audio_st->callback.callback
         || audio_st->inline_transport
#ifdef HAVE_DSP_FILTER
         || retro_atomic_load_acquire_int(&audio_st->dsp_caps)
#endif
         || settings->bools.audio_time_stretch
         || settings->bools.audio_time_stretch_lowpass)
   {
      /* An intentionally idle output has no resampler or device to restart. */
      if (     !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
            && !audio_st->context_audio_data && !audio_st->resampler_data
            && (!settings->bools.audio_enable
               || (audio_st->current_audio && !audio_st->current_audio->init)))
      {
         audio_st->input = (float)input;
         return true;
      }
      return false;
   }
#ifdef HAVE_THREADS
   if (audio_st->pipe_transport_mode != AUDIO_TRANSPORT_NONE)
      return false;
   if (     audio_st->pipe_threaded
         && audio_st->current_audio
         && string_is_equal(audio_st->current_audio->ident, "audio-thread"))
   {
      handover = !audio_thread_parked(audio_st->context_audio_data);
      /* One change at a time; a parked consumer's is installed here. */
      if (audio_driver_rate_pending(audio_st))
      {
         if (handover)
            return false;
         audio_driver_state_lock();
         audio_driver_requests_apply(audio_st, false);
         audio_driver_state_unlock();
      }
      audio_driver_rate_change_free(&audio_driver_rate_req);
   }
   if (handover)
      change = &audio_driver_rate_req;
#endif
   memset(change, 0, sizeof(*change));
   change->input       = (float)input;
   change->ratio       = (double)audio_st->out_rate / change->input;
   change->swap        = change->input != audio_st->input;
#ifdef HAVE_THREADS
   /* Sized in video frames, so a new frame rate moves them too. */
   if (audio_st->pipe_threaded)
   {
      size_t ring_bytes = audio_driver_pipe_ring_frames(change->input,
            settings->bools.audio_sync, audio_st->pipe_latency,
            &change->pass_frames) * audio_st->pipe_frame_bytes;
      if (     !change->swap
            && change->pass_frames == audio_st->pipe_pass_frames
            && ring_bytes  <= audio_st->pipe_ring.capacity)
         return true;
      if (     ring_bytes > audio_st->pipe_ring.capacity
            && !(audio_st->pipe_ring.mirror
               ? retro_spsc_init_mirrored(&change->ring, ring_bytes)
               : retro_spsc_init(&change->ring, ring_bytes)))
         return false;
   }
   else
#endif
   if (!change->swap)
      return true;

   if (change->swap)
   {
      if (!retro_resampler_realloc_hq(&change->resampler_data, &change->resampler,
               audio_st->resampler_ident, audio_st->resampler_quality,
               change->ratio, settings->bools.audio_resampler_hq_oversampling))
      {
         audio_driver_rate_change_free(change);
         return false;
      }
      change->hq = settings->bools.audio_resampler_hq_oversampling
         && change->ratio >= 2.0
         && change->resampler
         && (change->resampler->caps & RESAMPLER_CAP_HQ_OVERSAMPLE);

      if (audio_st->resampler_data_int16)
      {
         retro_resampler_int16_new(&change->res16, change->resampler->short_ident,
               audio_st->resampler_quality, change->ratio, change->hq);
         if (!change->res16.data)
         {
            audio_driver_rate_change_free(change);
            return false;
         }
      }
   }

   swap = change->swap;
#ifdef HAVE_THREADS
   if (handover)
   {
      audio_driver_request_post(audio_st, &audio_st->pipe_rate_seq);
      audio_driver_pipeline_signal(audio_st);
   }
   else
#endif
   {
      audio_driver_rate_apply(change);
      audio_driver_rate_change_free(change);
   }

   if (swap)
      RARCH_LOG("[Audio] Input rate changed to %.2f Hz; the driver keeps running.\n",
            input);
   return true;
}

void audio_driver_set_core_float(bool core_float)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   audio_driver_inline_set_format(audio_st, core_float, audio_st->core_multi);
#ifdef HAVE_REWIND
   /* Captured samples belong to the previous native arena. */
   if (audio_st->core_float != core_float)
      audio_st->rewind_ptr = audio_st->rewind_size;
#endif
   audio_st->core_float = core_float;
#ifdef HAVE_THREADS
   if (audio_st->pipe_threaded)
   {
      if (     audio_st->current_audio
            && string_is_equal(audio_st->current_audio->ident, "audio-thread")
            && !audio_thread_parked(audio_st->context_audio_data))
         audio_driver_format_handover(audio_st, core_float);
      else
         audio_driver_pipe_set_format(audio_st);
   }
#endif
}

/* The speaker path in effect, for the overlay: the layout the device
 * opened with and how it is filled, in a few words. */
static const char *audio_layout_name(uint32_t layout, char *buf, size_t len)
{
   switch (layout)
   {
      case AUDIO_LAYOUT_STEREO:           return "stereo";
      case AUDIO_LAYOUT_QUAD:             return "4.0";
      case AUDIO_LAYOUT_5POINT1:          return "5.1";
      case AUDIO_LAYOUT_5POINT1_SURROUND: return "5.1 sides";
      case AUDIO_LAYOUT_7POINT1:          return "7.1";
      default: break;
   }
   if (layout == AUDIO_SPEAKER_FRONT_CENTER)
      return "mono";
   snprintf(buf, len, "%u channels", audio_layout_channels(layout));
   return buf;
}

size_t audio_driver_get_layout_desc(char *s, size_t len)
{
   const audio_driver_state_t *st = &audio_driver_st;
   size_t used = 0;
   char tmp[24];
   bool folded = st->core_layout && st->core_layout != AUDIO_LAYOUT_STEREO;

   if (st->out_channels > 2)
   {
      /* Consume the device name before reusing tmp for the core. */
      strlcpy_append(s, len, &used, audio_layout_name(st->out_layout, tmp, sizeof(tmp)));
      strlcpy_append(s, len, &used, " (upmixed from ");
   }
   else if (st->virtualize || !folded)
   {
      strlcpy_append(s, len, &used, st->virtualize
            ? "stereo, virtual 5.1 to headphones" : "stereo");
      return used;
   }
   else
      strlcpy_append(s, len, &used, "stereo (folded from ");

   strlcpy_append(s, len, &used, folded
         ? audio_layout_name(st->core_layout, tmp, sizeof(tmp)) : "stereo");
   strlcpy_append(s, len, &used, ")");
   return used;
}

const char *audio_driver_get_ident(void)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
   const audio_driver_t *audio    = audio_st->current_audio;
   if (!audio)
      return NULL;
#ifdef HAVE_THREADS
   /* Threaded pipeline: current_audio is the wrapper. Report the driver
    * it wraps, which is what every caller of this actually wants. */
   if (string_is_equal(audio->ident, "audio-thread"))
   {
      const char *wrapped = audio_thread_wrapped_ident(audio_st->context_audio_data);
      if (wrapped)
         return wrapped;
   }
#endif
   return audio->ident;
}

bool audio_driver_stop(void)
{
   bool stopped;
#ifdef HAVE_THREADS
   bool parked;
#endif
   audio_driver_state_t *audio_st = &audio_driver_st;
   const audio_driver_t *audio    = audio_st->current_audio;
   if (     !audio
         || !audio->stop
         || !audio_driver_st.context_audio_data
         || !audio_driver_alive()
      )
      return false;
   audio_driver_publish_runloop();
   stopped = audio->stop(audio_driver_st.context_audio_data);

   if (stopped)
   {
      /* The stopped interval is not part of the source cadence. */
      audio_driver_ff_mult_invalidate(audio_st);
#ifdef HAVE_THREADS
      retro_atomic_store_release_int(&audio_st->pipe_ff_mult_q16, 65536);
#endif
      /* The wrapper has parked its thread before returning from stop:
       * what it has yet to carry out is settled here, with no tail
       * written into the stopped device. */
#ifdef HAVE_THREADS
      parked = audio_st->pipe_threaded
         || string_is_equal(audio->ident, "audio-thread");
      if (parked)
      {
         audio_driver_state_lock();
         audio_driver_requests_apply(audio_st, false);
         audio_driver_state_unlock();
      }
      if (!audio_driver_pipeline_transport_discard(0))
#endif
      {
         audio_st->pipe_pending = NULL;
         audio_st->pipe_pending_bytes = 0;
#ifdef HAVE_THREADS
         if (!parked)
         {
            /* The thread that submits resets the inline state. */
            audio_driver_request_post(audio_st, &audio_st->inline_reset_seq);
            audio_driver_inline_kick(audio_st);
         }
         else
#endif
         {
            audio_driver_state_lock();
            audio_driver_inline_reset(audio_st);
            audio_driver_reset_resamplers(audio_st);
            audio_driver_state_unlock();
         }
      }
      AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_STARTED);
      RARCH_DBG("[Audio] Stopped audio driver: \"%s\".\n",
            audio_driver_get_ident());
   }

   return stopped;
}

void audio_driver_set_away(bool away)
{
   audio_driver_state_t *audio_st = &audio_driver_st;
#ifdef HAVE_MICROPHONE
   microphone_driver_state_t *mic_st = &mic_driver_st;
   retro_microphone_t    *microphone = &mic_st->microphone;
#endif
   audio_st->away = away;
   if (away)
   {
      if (     !audio_st->away_stopped
            && (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_STARTED)
            && audio_driver_stop())
         audio_st->away_stopped = true;
#ifdef HAVE_MICROPHONE
      /* A capture stream left open records in the background and keeps
       * the device awake as playback does */
      if (     !mic_st->away_stopped
            && mic_st->driver
            && mic_st->driver_context
            && (microphone->flags & (MICROPHONE_FLAG_ACTIVE
                  | MICROPHONE_FLAG_ENABLED | MICROPHONE_FLAG_PENDING))
               == (MICROPHONE_FLAG_ACTIVE | MICROPHONE_FLAG_ENABLED)
            && mic_st->driver->mic_alive(mic_st->driver_context,
               microphone->microphone_context)
            && microphone_driver_stop())
         mic_st->away_stopped = true;
#endif
      return;
   }
   if (audio_st->away_stopped)
   {
      audio_st->away_stopped = false;
      if (audio_st->context_audio_data)
         audio_driver_start(false);
   }
#ifdef HAVE_MICROPHONE
   if (mic_st->away_stopped)
   {
      mic_st->away_stopped = false;
      microphone_driver_start();
   }
#endif
}

#ifdef HAVE_REWIND
void audio_driver_frame_is_reverse(void)
{
   audio_driver_state_t *audio_st  = &audio_driver_st;
   uint32_t runloop_flags          = (uint32_t)retro_atomic_load_acquire_int(
         &audio_st->runloop_snapshot);

   bool  rewind_float = audio_st->core_float && audio_st->rewind_buf_f;

   if (audio_st->rewind_ptr >= audio_st->rewind_size
         || (!rewind_float && !audio_st->rewind_buf))
      return;

   audio_driver_record_push(audio_st,
         rewind_float ? (const void*)(audio_st->rewind_buf_f + audio_st->rewind_ptr)
                      : (const void*)(audio_st->rewind_buf + audio_st->rewind_ptr),
         (audio_st->rewind_size - audio_st->rewind_ptr) / 2,
         2, AUDIO_LAYOUT_STEREO, rewind_float);

   if (!(
             (runloop_flags & AUDIO_SNAP_PAUSED)
         || !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
         || !(audio_st->output_samples_buf)))
      if (!(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED))
         audio_driver_submit(audio_st,
               audio_driver_snapshot_slowmotion(audio_st),
               rewind_float
                  ? (const void*)(audio_st->rewind_buf_f + audio_st->rewind_ptr)
                  : (const void*)(audio_st->rewind_buf   + audio_st->rewind_ptr),
               audio_st->rewind_size - audio_st->rewind_ptr, rewind_float,
               (runloop_flags & AUDIO_SNAP_SLOWMOTION) ? true : false,
               (runloop_flags & AUDIO_SNAP_FASTMOTION) ? true : false,
               true);

   /* A reversed frame is published here, before the frame end that
    * follows it, which will wake the consumer for it. */
}
#endif

void audio_set_float(enum audio_action action, float val)
{
   switch (action)
   {
      case AUDIO_ACTION_VOLUME_GAIN:
         audio_driver_st.volume_gain        = DB_TO_GAIN(val);
         break;
      case AUDIO_ACTION_MIXER_VOLUME_GAIN:
#ifdef HAVE_AUDIOMIXER
         audio_driver_st.mixer_volume_gain  = DB_TO_GAIN(val);
#endif
         break;
      case AUDIO_ACTION_RATE_CONTROL_DELTA:
         audio_driver_st.rate_control_delta = val;
         break;
      case AUDIO_ACTION_NONE:
      default:
         break;
   }
}

bool *audio_get_bool_ptr(enum audio_action action)
{
   switch (action)
   {
      case AUDIO_ACTION_MIXER_MUTE_ENABLE:
#ifdef HAVE_AUDIOMIXER
         return &audio_driver_st.mixer_mute_enable;
#else
         break;
#endif
      case AUDIO_ACTION_MUTE_ENABLE:
         return &audio_driver_st.mute_enable;
      case AUDIO_ACTION_NONE:
      default:
         break;
   }

   return NULL;
}

bool audio_compute_buffer_statistics(audio_statistics_t *stats)
{
   unsigned i, low_water_size, high_water_size, avg, stddev;
   uint64_t accum                 = 0;
   uint64_t accum_var             = 0;
   unsigned low_water_count       = 0;
   unsigned high_water_count      = 0;
   audio_driver_state_t *audio_st = &audio_driver_st;
   unsigned samples               = MIN(
         (unsigned)audio_st->free_samples_count,
         AUDIO_BUFFER_FREE_SAMPLES_COUNT);

   if (samples < 3)
      return false;

   stats->samples                 = (unsigned)
      audio_st->free_samples_count;

   if (!(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_CONTROL))
      return false;

   low_water_size  = (unsigned)(audio_st->buffer_size * 3 / 4);
   high_water_size = (unsigned)(audio_st->buffer_size     / 4);

   /* Skip the initial sample as before. Count both thresholds while
    * the sample is in hand, giving the low watermark precedence. */
   for (i = 1; i < samples; i++)
   {
      unsigned avail = audio_st->free_samples_buf[i];
      if (avail >= low_water_size)
         low_water_count++;
      else if (avail <= high_water_size)
         high_water_count++;
#if !defined(WARPUP) && (!defined(_MSC_VER) || _MSC_VER > 1200)
      accum            += avail;
      accum_var        += (uint64_t)avail * avail;
#endif
   }

#ifdef WARPUP
   /* uint64 to double not implemented, fair chance
    * signed int64 to double doesn't exist either */
   /* https://forums.libretro.com/t/unsupported-platform-help/13903/ */
   (void)stddev;
#elif defined(_MSC_VER) && _MSC_VER <= 1200
   /* FIXME: error C2520: conversion from unsigned __int64
    * to double not implemented, use signed __int64 */
   (void)stddev;
#else
   avg = (unsigned)(accum / (samples - 1));

   /* Expand the squared differences around the truncated mean.
    * Unsigned products can wrap and cancel without losing precision. */
   accum_var -= avg * (2 * accum - (uint64_t)(samples - 1) * avg);

   stddev                                = (unsigned)
      sqrt((double)accum_var / (samples - 2));

   stats->average_buffer_saturation      = (1.0f - (float)avg
         / audio_st->buffer_size) * 100.0;
   stats->std_deviation_percentage       = ((float)stddev
         / audio_st->buffer_size)  * 100.0;
#endif

   stats->close_to_underrun      = (100.0f * low_water_count)  / (samples - 1);
   stats->close_to_blocking      = (100.0f * high_water_count) / (samples - 1);

   return true;
}

#ifdef HAVE_MENU
void audio_driver_menu_sample(retro_time_t now)
{
   /* Both sinks borrow silence in chunks of at most 512 frames. The
    * recorder reads its configured channel count, even in the menu. */
   static int16_t samples_buf[512 * AUDIO_PIPE_CANON_CHANNELS] = {0};
   settings_t *settings                   = config_get_ptr();
   float slowmotion_ratio                 = settings->floats.slowmotion_ratio;
   video_driver_state_t *video_st         = video_state_get_ptr();
   recording_state_t *recording_st        = recording_state_get_ptr();
   struct retro_system_av_info *av_info   = &video_st->av_info;
   const struct retro_system_timing *info =
      (const struct retro_system_timing*)&av_info->timing;
   unsigned sample_count, device_count;
   bool capped                            = false;
   double frames;
   uint64_t rate_bits, fps_bits;
   audio_driver_state_t *audio_st         = &audio_driver_st;
   bool check_flush                       = !(
            !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
         || !audio_st->output_samples_buf);

#ifdef HAVE_AUDIOMIXER
   audio_driver_mixer_reap();
#endif
#ifdef HAVE_DSP_FILTER
   audio_driver_dsp_reap(audio_st);
#endif

#ifdef HAVE_THREADS
   /* The audio consumer supplies menu silence at the device's cadence. */
   if (audio_st->pipe_threaded)
      audio_st->menu_source_enabled = true;
#endif
   /* No core frame publishes behind the menu. */
   audio_driver_publish_runloop();
   if (retro_atomic_load_acquire_int(&audio_st->runloop_snapshot) & AUDIO_SNAP_MENU_SOURCE)
      check_flush = false;

   memcpy(&rate_bits, &info->sample_rate, sizeof(rate_bits));
   memcpy(&fps_bits, &info->fps, sizeof(fps_bits));
   if (rate_bits >= UINT64_C(0x7ff0000000000000)
         || fps_bits >= UINT64_C(0x7ff0000000000000)
         || info->sample_rate <= 0.0 || info->fps <= 0.0)
      return;
   frames = floor(info->sample_rate / info->fps);
   if (now)
   {
      /* What has played since the last feed, carrying the part of a
       * frame that did not make a whole one. The first feed is one
       * content frame; a gap longer than a tenth of a second is a
       * stall or a return to the menu, not time to make up. */
      if (audio_st->menu_feed_last)
      {
         retro_time_t elapsed = now - audio_st->menu_feed_last;
         double       owed;
         if (elapsed < 0)
            elapsed = 0;
         else if (elapsed > 100000)
            elapsed = 100000;
         owed                    = info->sample_rate
            * (double)elapsed / 1000000.0 + audio_st->menu_feed_frac;
         frames                  = floor(owed);
         audio_st->menu_feed_frac = owed - frames;
      }
      audio_st->menu_feed_last   = now;
   }
   else
   {
      audio_st->menu_feed_last   = 0;
      audio_st->menu_feed_frac   = 0.0;
   }
   /* Validate before conversion and the stereo sample-count multiply. */
   if (!(frames >= 0.0 && frames <= UINT_MAX / 2))
      return;
   sample_count = (unsigned)frames * 2;
   /* Less than a frame has played since the last feed */
   if (now && !sample_count)
      return;

   if ((AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED))
      check_flush                         = false;

   /* Record Game Only: the menu's filler silence (and so the time spent
    * in the menu) stays out of the recording, like its frames do. */
   if (settings->bools.video_record_game_only)
      recording_st                        = NULL;

   device_count = check_flush ? sample_count : 0;
   /* A callback core's driver is the threaded wrapper, which keeps the
    * device blocking whatever the menu asks, so at 'Display Rate' a
    * write here would wait on the device - and the wait would come back
    * as time owed on the next feed, holding the menu to the device
    * from then on. Only what the device takes now is written, keeping
    * half its buffer as the blocking path does; time it could not take
    * is not made up. The recording still gets all of it. */
   if (now && device_count && audio_st->callback.callback)
   {
      const audio_driver_t *audio = audio_st->current_audio;
      size_t room = 0;
      size_t fb   = audio_driver_dev_frame_bytes(audio_st);
      size_t keep = audio_st->buffer_size / 2;
      double fit;
      if (     audio && audio->write_avail && fb
            && audio_st->buffer_size
            && audio_st->src_ratio_curr > 0.0)
         room = audio->write_avail(audio_st->context_audio_data);
      room = (room > keep) ? (room - keep) / fb : 0;
      fit  = floor((double)room / audio_st->src_ratio_curr);
      if (fit * 2.0 < (double)device_count)
      {
         device_count             = (unsigned)fit * 2;
         audio_st->menu_feed_frac = 0.0;
         capped                   = true;
      }
   }

   /* Only a live recorder needs silence beyond what the device accepts. */
   if (!recording_st || !recording_st->data || !recording_st->driver
         || !recording_st->driver->push_audio)
   {
      recording_st = NULL;
      sample_count = device_count;
   }

   while (sample_count > 1024)
   {
      unsigned dev = (device_count > 1024) ? 1024 : device_count;
      if (recording_st)
      {
         struct record_audio_data ffemu_data;

         ffemu_data.data                    = samples_buf;
         ffemu_data.frames                  = 1024 / 2;

         recording_st->driver->push_audio(
               recording_st->data, &ffemu_data);
      }
      if (dev)
         audio_driver_submit(audio_st,
               slowmotion_ratio,
               samples_buf,
               dev, false,
               false, false, false);
      sample_count -= 1024;
      device_count -= dev;
   }

   if (recording_st)
   {
      struct record_audio_data ffemu_data;

      ffemu_data.data                    = samples_buf;
      ffemu_data.frames                  = sample_count / 2;

      recording_st->driver->push_audio(
            recording_st->data, &ffemu_data);
   }

   if (device_count || (check_flush && !capped))
      audio_driver_submit(audio_st, slowmotion_ratio, samples_buf, device_count, false,
            false, false, false);

   /* This is the menu's frame; no frame end follows it. */
#ifdef HAVE_THREADS
   retro_atomic_store_release_int(&audio_st->pipe_first_publish, 1);
#endif
   audio_driver_ff_frame_end(audio_st);
   audio_driver_pipeline_signal(audio_st);
}
#endif

#ifdef HAVE_MICROPHONE
microphone_driver_state_t *microphone_state_get_ptr(void)
{
   return &mic_driver_st;
}

#define mic_driver_get_sample_size(microphone) \
   (((microphone)->flags & MICROPHONE_FLAG_USE_FLOAT) ? sizeof(float) : sizeof(int16_t))

#ifdef HAVE_THREADS
/* Defined below, next to microphone_driver_read(), which is the other
 * half of the same split. */
static void microphone_driver_capture_thread(void *data);
#endif

static bool mic_driver_open_mic_internal(retro_microphone_t* microphone);
/* What is queued for the core and was never read is old by the time it
 * reads again, and would stay as delay: the core takes samples no faster
 * than the device makes them. Consumer side only. */
static void microphone_discard_queued(retro_microphone_t *microphone)
{
   if (microphone->outgoing_init)
      retro_spsc_skip(&microphone->outgoing_samples,
            retro_spsc_read_avail(&microphone->outgoing_samples));
#ifdef HAVE_THREADS
   if (microphone->capture_thread)
      retro_eventcount_notify(&microphone->capture_park);
#endif
}

/* The worker leaves a stopped device alone. */
static void microphone_capture_enable(retro_microphone_t *microphone, bool on)
{
#ifdef HAVE_THREADS
   if (microphone->capture_thread)
   {
      retro_atomic_store_release_int(&microphone->capture_enabled, on ? 1 : 0);
      retro_eventcount_notify(&microphone->capture_park);
   }
#endif
}

bool microphone_driver_start(void)
{
   microphone_driver_state_t *mic_st = &mic_driver_st;
   retro_microphone_t    *microphone = &mic_st->microphone;

   /* If there's an opened microphone that the core turned on... */
   if (microphone->flags & MICROPHONE_FLAG_ACTIVE)
   {
      /* If this microphone was requested before the driver was ready...*/
      if (microphone->flags & MICROPHONE_FLAG_PENDING)
      {
         retro_assert(microphone->microphone_context == NULL);
         /* The microphone context shouldn't have been created yet */

         /* Now that the driver and driver context are ready, let's initialize the mic */
         if (mic_driver_open_mic_internal(microphone))
         {
            /* open_mic_internal will start the microphone if it's enabled */
            RARCH_DBG("[Microphone] Initialized a previously-pending microphone.\n");
         }
         else
            /* It stays pending, and the core's reads try it again: what
             * if the player just unplugged their mic? */
            RARCH_ERR("[Microphone] Failed to initialize a previously pending microphone; it will be tried again.\n");
      }
      /* The microphone was already created, so unpause it if the core
       * had it on; microphone_driver_stop() leaves ENABLED as the core set it. */
      else if (microphone->flags & MICROPHONE_FLAG_ENABLED)
      {
         microphone_driver_set_mic_state(microphone, true);

         RARCH_DBG("[Microphone] Started a microphone that was enabled when the driver was last stopped.\n");
      }
   }

   return true;
}

bool microphone_driver_stop(void)
{
   microphone_driver_state_t *mic_st = &mic_driver_st;
   retro_microphone_t    *microphone = &mic_st->microphone;

   /* If there's an opened microphone that the core
    * turned on and received... */
   if (      (microphone->flags & MICROPHONE_FLAG_ACTIVE)
         &&  (microphone->flags & MICROPHONE_FLAG_ENABLED)
         && !(microphone->flags & MICROPHONE_FLAG_PENDING))
   {
      if (!mic_st->driver->stop_mic(mic_st->driver_context,
               microphone->microphone_context))
         return false;
      microphone_capture_enable(microphone, false);
   }
   /* If the mic is pending, then we don't need to do anything. */
   return true;
}

/**
 * config_get_microphone_driver_options:
 *
 * Get an enumerated list of all microphone driver names, separated by '|'.
 *
 * Returns: string listing of all microphone driver names, separated by '|'.
 **/
const char *config_get_microphone_driver_options(void)
{
   return char_list_new_special(STRING_LIST_MICROPHONE_DRIVERS, NULL);
}

bool microphone_driver_find_driver(void *settings_data, const char *prefix,
      bool verbosity_enabled)
{
   settings_t *settings = (settings_t*)settings_data;
   int i;

#ifdef HAVE_ALSA
   /* "alsathread" was a second ALSA capture driver, removed once the
    * frontend's threaded capture covered what it did; a config that
    * still names it means ALSA, not the first entry in the table.
    * Aliased for a release, then to go. */
   if (string_is_equal(settings->arrays.microphone_driver, "alsathread"))
      strlcpy(settings->arrays.microphone_driver, "alsa",
            sizeof(settings->arrays.microphone_driver));
#endif

   i = (int)driver_find_index("microphone_driver",
         settings->arrays.microphone_driver);

   if (i >= 0)
      mic_driver_st.driver = (const microphone_driver_t *)
            microphone_drivers[i];
   else
   {
      const microphone_driver_t *tmp = NULL;
      if (verbosity_enabled)
      {
         unsigned d;
         RARCH_ERR("Couldn't find any %s named \"%s\".\n", prefix,
                   settings->arrays.microphone_driver);

         RARCH_LOG_OUTPUT("Available %ss are:\n", prefix);
         for (d = 0; microphone_drivers[d]; d++)
         {
            if (microphone_drivers[d])
               RARCH_LOG_OUTPUT("\t%s\n", microphone_drivers[d]->ident);
         }
         RARCH_WARN("Going to default to first %s...\n", prefix);
      }

      tmp = (const microphone_driver_t *)microphone_drivers[0];

      if (!tmp)
         return false;
      mic_driver_st.driver = tmp;
   }

   return true;
}

static void mic_driver_microphone_handle_init(retro_microphone_t *microphone,
      const retro_microphone_params_t *params)
{
   if (microphone)
   {
      const settings_t *settings        = config_get_ptr();
      unsigned microphone_sample_rate   = settings->uints.microphone_sample_rate;
      microphone->microphone_context    = NULL;
      microphone->flags                 = MICROPHONE_FLAG_ACTIVE;
      microphone->requested_params.rate = params ? params->rate : microphone_sample_rate;
      microphone->actual_params.rate    = 0;
      /* We don't set the actual parameters until we actually open the mic.
       * (Remember, the core can request one before the driver is ready.) */
      microphone->effective_params.rate = params ? params->rate : microphone_sample_rate;
      /* We set the effective parameters because
       * the frontend has to do what it can
       * to give the core what it asks for. */
   }
}

static void mic_driver_microphone_handle_free(retro_microphone_t *microphone, bool is_reset)
{
   microphone_driver_state_t *mic_st     = &mic_driver_st;
   const microphone_driver_t *mic_driver = mic_st->driver;
   void *driver_context                  = mic_st->driver_context;

   if (!microphone)
      return;

   if (!driver_context)
      RARCH_WARN("[Microphone] Attempted to free a microphone without an active driver context.\n");

#ifdef HAVE_THREADS
   /* First of all, before anything it touches goes away. The worker
    * holds the microphone context across a bounded wait_readable() and
    * a read(), and it writes into the fifo - so closing the device or
    * freeing the fifo underneath it is a use-after-free, which is what
    * ThreadSanitizer reported here: close_mic() used to run first and
    * raced the worker's read on the same handle. */
   if (microphone->capture_thread)
   {
      retro_atomic_store_release_int(&microphone->capture_running, 0);
      /* The worker re-reads capture_running after every return from its
       * park, so releasing it is all this has to do. */
      retro_eventcount_notify(&microphone->capture_park);
      sthread_join(microphone->capture_thread);
      microphone->capture_thread = NULL;
      microphone->worker_sample_size = 0;
   }
   /* Safe on a microphone that never had a worker: init zeroes it and
    * free tolerates that. */
   retro_eventcount_free(&microphone->capture_park);
#endif

   if (microphone->microphone_context)
   {
      mic_driver->close_mic(driver_context, microphone->microphone_context);
      microphone->microphone_context = NULL;
   }

   if (microphone->outgoing_init)
   {
      retro_spsc_free(&microphone->outgoing_samples);
      microphone->outgoing_init = false;
   }

   if (microphone->resampler && microphone->resampler->free && microphone->resampler_data)
      microphone->resampler->free(microphone->resampler_data);

   if (microphone->resampler_data_int16 && microphone->resampler_int16_free)
      microphone->resampler_int16_free(microphone->resampler_data_int16);

   microphone->resampler                = NULL;
   microphone->resampler_data           = NULL;
   microphone->resampler_data_int16     = NULL;
   microphone->resampler_int16_process  = NULL;
   microphone->resampler_int16_free     = NULL;

   /* If the mic driver is being reset and the microphone was already valid... */
   if ((microphone->flags & MICROPHONE_FLAG_ACTIVE) && is_reset)
      microphone->flags |= MICROPHONE_FLAG_PENDING;
      /* ...then we need to keep the handle itself valid
       * so it can be reinitialized.
       * Otherwise the core will lose mic input. */
   else
      memset(microphone, 0, sizeof(*microphone));
   /* Do NOT free the microphone handle itself! It's allocated statically! */
}

/* Matching-rate float input and mono resamplers need one input slice for
 * capture. A later open can grow it before capture starts.
 * Other resamplers need two disjoint stereo regions shared by the integer
 * and float paths. Device input expires after dual-mono expansion,
 * so the resampler can reuse its storage for output. */
static bool mic_driver_allocate_frames(microphone_driver_state_t *mic_st,
      bool resample, size_t sample_size)
{
   /* Use the device width for direct capture and the selected backend
    * width for resampling, including float fallback for integer input.
    * Either stereo output region can stage a full float slice on reopen. */
   size_t input_frames = AUDIO_CHUNK_SIZE_NONBLOCKING;
   size_t max_frames   = input_frames * AUDIO_MAX_RATIO;
   size_t dual_mono    = AUDIO_ARENA_NEXT(0, max_frames * 2 * sample_size, 64);
   size_t input_bytes  = input_frames * (resample ? sizeof(float) : sample_size);
   size_t bytes        = resample ? dual_mono + input_frames * 2 * sample_size
                                  : input_bytes;
   float *arena;

   if (mic_st->arena_float)
   {
      if (!resample && mic_st->input_frames_length >= input_bytes)
         return true;
      if (mic_st->dual_mono_frames
            || (sample_size == sizeof(int16_t) && mic_st->dual_mono_frames_int16))
         return true;
   }

   arena = (float*)memalign_alloc(64, bytes);
   if (!arena)
      return false;

   if (mic_st->arena_float)
      memalign_free(mic_st->arena_float);
   mic_st->arena_float                   = arena;
   mic_st->input_frames                  = arena;
   mic_st->input_frames_length           = input_bytes;
   if (!resample)
      return true;

   if (sample_size == sizeof(float))
   {
      mic_st->dual_mono_frames        = (float*)((uint8_t*)arena + dual_mono);
      mic_st->dual_mono_frames_length = input_frames * sizeof(float) * 2;
      mic_st->resampled_frames        = arena;
      mic_st->resampled_frames_length = max_frames * sizeof(float) * 2;
   }

   /* A float arena also accommodates integer resampling on reopen. */
   mic_st->dual_mono_frames_int16        = (int16_t*)((uint8_t*)arena + dual_mono);
   mic_st->dual_mono_frames_int16_length = input_frames * sizeof(int16_t) * 2;
   mic_st->resampled_frames_int16        = (int16_t*)arena;
   mic_st->resampled_frames_int16_length = max_frames * sizeof(int16_t) * 2;

   return true;
}

bool microphone_driver_init_internal(void *settings_data)
{
   settings_t *settings   = (settings_t*)settings_data;
   microphone_driver_state_t *mic_st = &mic_driver_st;
   bool verbosity_enabled = verbosity_is_enabled();

   /* If the user has mic support turned off... */
   if (!settings->bools.microphone_enable)
   {
      mic_st->flags &= ~MICROPHONE_DRIVER_FLAG_ACTIVE;
      /* Ensure microphone struct is clean to prevent crashes on deinit
       * if there was stale data from a previous session */
      memset(&mic_st->microphone, 0, sizeof(mic_st->microphone));
      return false;
   }

   convert_s16_to_float_init_simd();
   convert_float_to_s16_init_simd();
   audio_driver_clamp_init_simd();

   if (!(microphone_driver_find_driver(settings,
               "microphone driver", verbosity_enabled)))
   {
      RARCH_ERR("[Microphone] Failed to initialize microphone driver. Will continue without mic input.\n");
      goto error;
   }

   if (!mic_st->driver || !mic_st->driver->init)
      goto error;

   mic_st->driver_context = mic_st->driver->init();
   /* With a microphone of the core's waiting, its reads try again. */
   if (     !mic_st->driver_context
         && !(mic_st->microphone.flags & MICROPHONE_FLAG_PENDING))
      goto error;

   if (*settings->arrays.microphone_resampler)
      strlcpy(mic_st->resampler_ident,
            settings->arrays.microphone_resampler,
            sizeof(mic_st->resampler_ident));
   else
      mic_st->resampler_ident[0] = '\0';

   mic_st->resampler_quality     = (enum resampler_quality)settings->uints.microphone_resampler_quality;

   if (!mic_st->driver_context)
   {
      RARCH_WARN("[Microphone] The driver would not start; it will be tried again.\n");
      mic_st->flags       |= MICROPHONE_DRIVER_FLAG_ACTIVE;
      mic_st->reopen_tries = 1;
      mic_st->reopen_at    = cpu_features_get_time_usec() + 1000000;
      return true;
   }

   RARCH_LOG("[Microphone] Initialized microphone driver.\n");

   /* The mic driver was initialized, now we're ready to open mics */
   mic_st->flags |= MICROPHONE_DRIVER_FLAG_ACTIVE;

   if (!microphone_driver_start())
      goto error;

   return true;

error:
   RARCH_ERR("[Microphone] Failed to start microphone driver. Will continue without audio input.\n");
   mic_st->flags &= ~MICROPHONE_DRIVER_FLAG_ACTIVE;
   return microphone_driver_deinit(false);
}

static bool microphone_uses_mono_resampler(const retro_microphone_t *mic,
      size_t sample_size)
{
   if (sample_size == sizeof(float))
   {
#if defined(HAVE_CC_RESAMPLER) && !defined(_MIPS_ARCH_ALLEGREX)
      if (mic->resampler == &CC_resampler)
         return cc_resampler_has_mono(mic->resampler_data);
#endif
#ifdef HAVE_NEAREST_RESAMPLER
      if (mic->resampler == &nearest_resampler)
         return true;
#endif
      return mic->resampler == &sinc_resampler
            && sinc_resampler_has_mono(mic->resampler_data);
   }
#ifdef HAVE_CC_RESAMPLER
   if (mic->resampler_int16_process == cc_resampler_int16_process)
      return true;
#endif
#ifdef HAVE_NEAREST_RESAMPLER
   if (mic->resampler_int16_process == nearest_resampler_int16_process)
      return true;
#endif
   return mic->resampler_int16_process == sinc_resampler_int16_process;
}

/**
 *
 * @param microphone Handle to the microphone to init with a context
 */
static bool mic_driver_open_mic_internal(retro_microphone_t* microphone)
{
   microphone_driver_state_t *mic_st     = &mic_driver_st;
   settings_t *settings                  = config_get_ptr();
   const microphone_driver_t *mic_driver = mic_st->driver;
   void *driver_context                  = mic_st->driver_context;
   unsigned runloop_audio_latency        = runloop_state_get_ptr()->audio_latency;
   unsigned setting_audio_latency        = settings->uints.microphone_latency;
   unsigned audio_latency                = MAX(runloop_audio_latency, setting_audio_latency);
   size_t max_samples                    = AUDIO_CHUNK_SIZE_NONBLOCKING * 1 * AUDIO_MAX_RATIO;
   bool rates_match, stereo_resampler, started;

   if (!microphone || !mic_driver || !(mic_st->flags & MICROPHONE_DRIVER_FLAG_ACTIVE))
      return false;

   microphone->outgoing_size = max_samples * sizeof(int16_t);
   microphone->outgoing_init = retro_spsc_init_mirrored(&microphone->outgoing_samples,
         microphone->outgoing_size);
   if (!microphone->outgoing_init)
      goto error;

   /* This open finds the default as it is now. */
   retro_atomic_store_release_int(&mic_st->reopen_request, 0);
   microphone->microphone_context = mic_driver->open_mic(driver_context,
      *settings->arrays.microphone_device ? settings->arrays.microphone_device : NULL,
      microphone->requested_params.rate,
      audio_latency,
      &microphone->actual_params.rate);

   if (!microphone->microphone_context)
      goto error;

   microphone->stalled = false;
   started = (microphone->flags & MICROPHONE_FLAG_ENABLED) != 0;
   if (!microphone_driver_set_mic_state(microphone, started))
      started = false;

   RARCH_LOG("[Microphone] Requested microphone sample rate of %uHz, got %uHz.\n",
             microphone->requested_params.rate,
             microphone->actual_params.rate
   );

   /* A microphone kept across a driver reset carries the last device's. */
   microphone->flags         &= ~MICROPHONE_FLAG_USE_FLOAT;
   if (     mic_driver->mic_use_float
         && mic_driver->mic_use_float(mic_st->driver_context, microphone->microphone_context))
      microphone->flags      |= MICROPHONE_FLAG_USE_FLOAT;

   microphone->orig_ratio = (double)microphone->effective_params.rate / microphone->actual_params.rate;

   /* The flush passes samples straight through when the rates match (by
    * the same test it applies), and runs the deterministic integer path
    * when the device also delivers int16, which the libretro microphone
    * interface hands the core unconditionally: no s16->float->s16
    * round-trip. The format and both rates are fixed at open, so only the
    * resampler the flush will use is built - the float one for float
    * devices and for backends with no integer implementation. */
   microphone->resampler_data_int16    = NULL;
   microphone->resampler_int16_process = NULL;
   microphone->resampler_int16_free    = NULL;
   rates_match = fabs(microphone->orig_ratio - 1.0f) < 1e-8;
   if (rates_match)
      RARCH_LOG("[Microphone] Resampler path: none (rates match).\n");
   else
   {
      const retro_resampler_t *backend =
            audio_resampler_driver_find(mic_st->resampler_ident);
      if (     !(microphone->flags & MICROPHONE_FLAG_USE_FLOAT)
            &&   backend && backend->short_ident)
      {
         retro_resampler_int16_t rs;
         retro_resampler_int16_new_capture(&rs, backend,
               mic_st->resampler_quality, microphone->orig_ratio);
         microphone->resampler_data_int16    = rs.data;
         microphone->resampler_int16_process = rs.process;
         microphone->resampler_int16_free    = rs.free;
         if (!microphone->resampler_data_int16)
         {
            microphone->resampler_int16_process = NULL;
            microphone->resampler_int16_free    = NULL;
         }
      }
      if ((microphone->flags & MICROPHONE_FLAG_USE_FLOAT)
            && backend == &sinc_resampler)
      {
         microphone->resampler = backend;
         microphone->resampler_data = sinc_resampler_init_capture(
               microphone->orig_ratio, mic_st->resampler_quality,
               (resampler_simd_mask_t)cpu_features_get());
      }
      else if (!microphone->resampler_data_int16)
         retro_resampler_realloc(&microphone->resampler_data,
               &microphone->resampler, mic_st->resampler_ident,
               mic_st->resampler_quality, microphone->orig_ratio);
      if (!microphone->resampler_data_int16 && !microphone->resampler_data)
      {
         RARCH_ERR("[Microphone] Failed to initialize resampler: \"%s\".\n", mic_st->resampler_ident);
         goto error;
      }
      RARCH_LOG("[Microphone] Resampler path: \"%s\".\n",
            microphone->resampler_data_int16
                  ? "integer s16 (no float round-trip)" : "float");
   }

   /* Matching int16 goes straight to the core or a writable ring span. */
   if (!rates_match || mic_driver_get_sample_size(microphone) == sizeof(float))
   {
      size_t width = microphone->resampler_data_int16
            && microphone->resampler_int16_process ? sizeof(int16_t) : sizeof(float);
      stereo_resampler = !rates_match && !microphone_uses_mono_resampler(
            microphone, mic_driver_get_sample_size(microphone));
      if (!mic_driver_allocate_frames(mic_st, stereo_resampler, width))
         goto error;
   }

   microphone->flags &= ~MICROPHONE_FLAG_PENDING;
   RARCH_LOG("[Microphone] Initialized microphone.\n");
#ifdef HAVE_THREADS
   /* Last, after every field the worker reads has been written: the
    * flags, orig_ratio and both resamplers above. Starting it earlier
    * raced all three - ThreadSanitizer caught the worker reading them
    * while this function was still filling them in. */
   /* Threaded capture, on the same setting as the playback pipeline and
    * the same condition: the driver must be able to wait on its device,
    * or offer a bounded read directly into the destination. Other drivers keep
    * the frame-synchronous path, exactly as a playback driver without
    * wait_writable() does. */
   if (     settings->bools.audio_threaded_pipeline
         && (mic_driver->wait_readable || mic_driver->bounded_device_read))
   {
      /* Before the thread exists, so it never reads ::flags itself. */
      microphone->worker_sample_size = mic_driver_get_sample_size(microphone);
      retro_atomic_int_init(&microphone->capture_running, 1);
      retro_atomic_int_init(&microphone->capture_enabled, started ? 1 : 0);

      if (     retro_eventcount_init(&microphone->capture_park)
            && (microphone->capture_thread = sthread_create(
                  microphone_driver_capture_thread, mic_st)))
         RARCH_LOG("[Microphone] Threaded capture: The worker owns the read"
               " and the resampler.\n");
      else
      {
         /* Any part missing and the whole thing is off; the
          * frame-synchronous path below needs none of it. */
         retro_atomic_store_release_int(&microphone->capture_running, 0);
         retro_eventcount_free(&microphone->capture_park);
         microphone->worker_sample_size = 0;
         RARCH_WARN("[Microphone] Could not start the capture worker;"
               " reading on the frame instead.\n");
      }
   }
   else if (settings->bools.audio_threaded_pipeline)
      RARCH_LOG("[Microphone] Threaded capture requested, but driver \"%s\""
            " has no bounded capture operation; reading on the frame.\n",
            mic_driver->ident);
#endif
   return true;
error:
   /* The handle is the core's: left pending. */
   mic_driver_microphone_handle_free(microphone, true);
   RARCH_ERR("[Microphone] Driver attempted to initialize the microphone but failed.\n");
   return false;
}

static void microphone_driver_close_mic_internal(retro_microphone_t *microphone, bool is_reset)
{
   microphone_driver_state_t *mic_st     = &mic_driver_st;
   const microphone_driver_t *mic_driver = mic_st->driver;
   void *driver_context                  = mic_st->driver_context;

   if (     microphone
         && driver_context
         && mic_driver
         && mic_driver->close_mic)
      mic_driver_microphone_handle_free(microphone, is_reset);
}

void microphone_driver_close_mic(retro_microphone_t *microphone)
{
   mic_driver_microphone_handle_free(microphone, false);
}

bool microphone_driver_set_mic_state(retro_microphone_t *microphone, bool state)
{
   microphone_driver_state_t *mic_st     = &mic_driver_st;
   const microphone_driver_t *mic_driver = mic_st->driver;
   void *driver_context                  = mic_st->driver_context;

   if (!microphone
         || !(microphone->flags & MICROPHONE_FLAG_ACTIVE)
         || !mic_driver
         || !mic_driver->start_mic
         || !mic_driver->stop_mic)
      return false;
   /* If the provided microphone was null or invalid, or the driver is incomplete, stop. */

   /* If the driver is initialized... */
   if (driver_context && microphone->microphone_context)
   {
      bool success;

      /* If we want to enable this mic... */
      if (state)
      {
         bool alive = mic_driver->mic_alive
               && mic_driver->mic_alive(driver_context, microphone->microphone_context);
         success = mic_driver->start_mic(driver_context, microphone->microphone_context);
         /* Enable the mic. (Enabling an active mic is a successful noop.) */

         if (success)
         {
            microphone->flags |= MICROPHONE_FLAG_ENABLED;
            microphone->stalled = false;
            if (!alive)
               microphone_discard_queued(microphone);
            microphone_capture_enable(microphone, true);
            RARCH_LOG("[Microphone] Enabled microphone.\n");
         }
         else
         {
            RARCH_ERR("[Microphone] Failed to enable microphone.\n");
         }
      }
      else
      { /* If we want to pause this mic... */
         success = mic_driver->stop_mic(driver_context, microphone->microphone_context);

         /* Disable the mic. (If the mic is already stopped, disabling it should still be successful.) */
         if (success)
         {
            microphone->flags &= ~MICROPHONE_FLAG_ENABLED;
            microphone_capture_enable(microphone, false);
            RARCH_LOG("[Microphone] Disabled microphone.\n");
         }
         else
         {
            RARCH_ERR("[Microphone] Failed to disable microphone.\n");
         }
      }

      return success;
   }
   else
   { /* The driver's not ready yet, so we'll make a note
      * of what the mic's state should be */
      if (state)
         microphone->flags |= MICROPHONE_FLAG_ENABLED;
      else
         microphone->flags &= ~MICROPHONE_FLAG_ENABLED;

      RARCH_DBG("[Microphone] Set pending state to %s.\n",
                state ? "enabled" : "disabled");
      return true;
      /* This isn't an error */
   }
}

bool microphone_driver_get_mic_state(const retro_microphone_t *microphone)
{
   if (!microphone || !(microphone->flags & MICROPHONE_FLAG_ACTIVE))
      return false;
   return microphone->flags & MICROPHONE_FLAG_ENABLED;
}

enum retro_capture_status microphone_driver_get_mic_status(
      const retro_microphone_t *microphone)
{
   const microphone_driver_state_t *mic_st = &mic_driver_st;
   const settings_t *settings              = config_get_ptr();

   if (!settings->bools.microphone_enable)
      return RETRO_CAPTURE_STATUS_DENIED;
   /* (open_mic's refusals, in its order) */
   if (     mic_st->driver == &microphone_null
         || (!mic_st->driver
            && (  string_is_equal(settings->arrays.microphone_driver, "null")
               || !*settings->arrays.microphone_driver)))
      return RETRO_CAPTURE_STATUS_NO_DEVICE;
   if (!microphone)
      return RETRO_CAPTURE_STATUS_STOPPED;
   /* Closed, or its device would not open */
   if (!(microphone->flags & MICROPHONE_FLAG_ACTIVE))
      return RETRO_CAPTURE_STATUS_FAILED;
   if (     (microphone->flags & MICROPHONE_FLAG_PENDING)
         && (mic_st->flags & MICROPHONE_DRIVER_FLAG_ACTIVE))
      return RETRO_CAPTURE_STATUS_FAILED;
   if (     (microphone->flags & MICROPHONE_FLAG_PENDING)
         || !(microphone->flags & MICROPHONE_FLAG_ENABLED))
      return RETRO_CAPTURE_STATUS_STOPPED;
   return RETRO_CAPTURE_STATUS_ACTIVE;
}

/**
 * Pull queued microphone samples from the driver
 * and copy them to the provided buffer(s).
 *
 * Note that microphone samples are provided in mono,
 * so a "sample" and a "frame" are equivalent here.
 *
 * @param mic_st The overall state of the audio driver.
 * @param[out] frames The buffer in which the core will receive microphone samples.
 * @param num_frames The size of \c frames, in samples.
 */
/* Room in the outgoing ring, in bytes, against the size asked for:
 * retro_spsc rounds capacity up to a power of two. */
static size_t microphone_outgoing_room(const retro_microphone_t *microphone)
{
   size_t room   = retro_spsc_write_avail(&microphone->outgoing_samples);
   size_t excess = microphone->outgoing_samples.capacity - microphone->outgoing_size;
   return room > excess ? room - excess : 0;
}

/* write_begin already bounds the span by free space. Only a rounded-up
 * ring needs a second limit to honor the requested queue size. */
static size_t microphone_write_span(retro_microphone_t *mic, void **span)
{
   size_t bytes = retro_spsc_write_begin(&mic->outgoing_samples, span);
   if (mic->outgoing_samples.capacity != mic->outgoing_size)
   {
      size_t room = microphone_outgoing_room(mic);
      if (bytes > room)
         bytes = room;
   }
   return bytes;
}

/* A fill is bounded by one capture slice times AUDIO_MAX_RATIO.
 * Keeping that count narrow lets Clang vectorize both strided copies. */
static void microphone_fill(int16_t *dst, const void *src,
      size_t done, unsigned n, enum mic_fill fill)
{
   if (fill == MIC_FILL_FLOAT)
      convert_float_to_s16(dst, (const float*)src + done, n);
   else if (fill == MIC_FILL_LEFT_FLOAT)
      convert_float_to_s16_left(dst, (const float*)src + done * 2, n);
   else
   {
      const int16_t *in = (const int16_t*)src + (done << 1);
      size_t k;
      for (k = 0; k < n; k++)
         dst[k] = in[k << 1];
   }
}

/* @frames samples of @src into the outgoing ring where the core reads
 * them, in the one span or two its wrap leaves, instead of produced in
 * a buffer of its own and copied in by retro_spsc_write(). The ring holds
 * whole samples, so every span does. Returns the samples that went. */
static size_t microphone_enqueue(retro_microphone_t *microphone,
      const void *src, size_t frames, enum mic_fill fill)
{
   retro_spsc_t *q = &microphone->outgoing_samples;
   void *first, *second;
   size_t bytes, span;
   if (!frames)
      return 0;
   /* Try the cached producer reservation first. On a short queue,
    * reserve just the prefix that fits. Only the consumer can free room. */
   if (q->capacity != microphone->outgoing_size
         || frames > q->capacity / sizeof(int16_t)
         || !(span = retro_spsc_write_reserve_pair(q, &first, &second,
               frames * sizeof(int16_t))))
   {
      size_t room = microphone_outgoing_room(microphone) / sizeof(int16_t);
      if (frames > room)
         frames = room;
      if (!frames)
         return 0;
      span = retro_spsc_write_reserve_pair(q, &first, &second,
            frames * sizeof(int16_t));
      if (!span)
         return 0;
   }
   bytes = frames * sizeof(int16_t);
   span /= sizeof(int16_t);
   microphone_fill((int16_t*)first, src, 0, span, fill);
   if (second)
      microphone_fill((int16_t*)second, src, span, frames - span, fill);
   retro_spsc_write_end(q, bytes);
   return frames;
}

/* Only synchronous reads lend a destination. Once it is full, queue
 * the surplus stereo frames as mono for the next read. */
static size_t microphone_resampled_output(retro_microphone_t *microphone,
      const void *src, size_t frames, enum mic_fill fill,
      int16_t *dst, size_t remaining)
{
   size_t direct = dst ? MIN(frames, remaining) : 0;
   if (direct)
   {
      microphone_fill(dst, src, 0, direct, fill);
      if (direct == frames)
         return direct;
      src = (const uint8_t*)src + direct * 2 *
            (fill == MIC_FILL_LEFT_FLOAT ? sizeof(float) : sizeof(int16_t));
   }
   frames = microphone_enqueue(microphone, src, frames - direct, fill);
   return dst ? direct : frames;
}

static size_t microphone_mono_span(retro_microphone_t *mic,
      const void **input, size_t *frames, double ratio,
      int16_t *dst, size_t capacity)
{
   size_t n;
   if (!mic->resampler_data_int16 && mic->resampler == &sinc_resampler)
   {
      const float *in = (const float*)*input;
      n = sinc_resampler_float_mono_s16(mic->resampler_data,
            &in, frames, ratio, dst, capacity);
      *input = in;
      return n;
   }
#if defined(HAVE_CC_RESAMPLER) && !defined(_MIPS_ARCH_ALLEGREX)
   if (!mic->resampler_data_int16 && mic->resampler == &CC_resampler)
   {
      const float *in = (const float*)*input;
      n = cc_resampler_float_mono_s16(mic->resampler_data,
            &in, frames, ratio, dst, capacity);
      *input = in;
      return n;
   }
#endif
#ifdef HAVE_CC_RESAMPLER
   if (mic->resampler_int16_process == cc_resampler_int16_process)
   {
      const int16_t *in = (const int16_t*)*input;
      n = cc_resampler_int16_mono(mic->resampler_data_int16,
            &in, frames, ratio, dst, capacity);
      *input = in;
      return n;
   }
#endif
#ifdef HAVE_NEAREST_RESAMPLER
   if (mic->resampler_int16_process != sinc_resampler_int16_process)
   {
      if (mic->resampler_data_int16)
      {
         const int16_t *in = (const int16_t*)*input;
         n = nearest_resampler_int16_mono(mic->resampler_data_int16,
               &in, frames, ratio, dst, capacity);
         *input = in;
      }
      else
      {
         const float *in = (const float*)*input;
         n = nearest_resampler_float_mono_s16(mic->resampler_data,
               &in, frames, ratio, dst, capacity);
         *input = in;
      }
      if (!*frames)
         *input = NULL;
      return n;
   }
#endif
   {
      const int16_t *in = (const int16_t*)*input;
      n = sinc_resampler_int16_mono(mic->resampler_data_int16,
            &in, frames, ratio, dst, capacity);
      *input = in;
   }
   return n;
}

/* Use the same ratio limit as the stereo path, independent of how
 * many output spans a single device read crosses. */
static size_t microphone_resample_mono(retro_microphone_t *mic,
      const void *input, size_t frames, double ratio,
      int16_t *dst, size_t remaining)
{
   size_t direct = 0, queued = 0;
   if (!frames)
      return 0;
   ratio = audio_driver_bound_ratio(ratio, frames,
         AUDIO_CHUNK_SIZE_NONBLOCKING * AUDIO_MAX_RATIO);
   if (dst)
      direct = microphone_mono_span(mic, &input, &frames,
            ratio, dst, remaining);
   while (input)
   {
      void *span = NULL;
      size_t count = microphone_write_span(mic, &span) / sizeof(int16_t);
      size_t n = microphone_mono_span(mic, &input, &frames,
            ratio, count ? (int16_t*)span : NULL, count);
      retro_spsc_write_end(&mic->outgoing_samples, n * sizeof(int16_t));
      queued += n;
   }
   return dst ? direct : queued;
}

static size_t microphone_process_input(microphone_driver_state_t *mic_st,
      retro_microphone_t *microphone, const void *input, size_t input_frames,
      unsigned sample_size, size_t num_frames, int16_t *dst)
{
   struct resampler_data resampler_data;
   size_t frames_to_enqueue;
   resampler_data.input_frames = input_frames;
   /* This is in frames, not samples or bytes;
    * we're up-channeling the audio to stereo,
    * so this number still applies. */

   resampler_data.output_frames = 0;
   /* The resampler sets the value of output_frames */

   resampler_data.data_in  = mic_st->dual_mono_frames;
   resampler_data.data_out = mic_st->resampled_frames;
   /* The buffers that will be used for the resampler's input and output */

   resampler_data.ratio    = (double)microphone->effective_params.rate / (double)microphone->actual_params.rate;

   if (fabs(resampler_data.ratio - 1.0f) < 1e-8)
   { /* If the mic's native rate is practically the same as the requested one... */

      if (dst)
      {
         convert_float_to_s16(dst, (const float*)input, resampler_data.input_frames);
         return resampler_data.input_frames;
      }
      if (sample_size == sizeof(float))
         return microphone_enqueue(microphone, input,
               resampler_data.input_frames, MIC_FILL_FLOAT);
      frames_to_enqueue = MIN(microphone_outgoing_room(microphone) / sizeof(int16_t),
            resampler_data.input_frames);
      retro_spsc_write(&microphone->outgoing_samples, input,
            frames_to_enqueue * sizeof(int16_t));
      return frames_to_enqueue;
   }
   /* Couldn't take the fast path, so let's resample the mic input */

   if (microphone_uses_mono_resampler(microphone, sample_size))
      return microphone_resample_mono(microphone,
            input, resampler_data.input_frames,
            resampler_data.ratio, dst, num_frames);

   /* Deterministic integer path: the device gave us int16 and the selected
    * resampler has an integer implementation, so the whole flush stays in
    * the integer domain. Structurally identical to the float path below --
    * duplicate mono into interleaved stereo, resample, take the left
    * channel -- but without the s16->float->s16 round-trip, which is pure
    * requantisation on a signal that starts and ends as int16. */
   if (     !(sample_size == sizeof(float))
         &&   microphone->resampler_data_int16
         &&   microphone->resampler_int16_process)
   {
      struct resampler_data_int16 s16;
      const int16_t *src = (const int16_t*)input;
      int16_t       *stereo = mic_st->dual_mono_frames_int16;
      size_t         n;

      for (n = 0; n < resampler_data.input_frames; n++)
      {
         stereo[(n << 1)    ] = src[n];
         stereo[(n << 1) + 1] = src[n];
      }

      s16.data_in       = stereo;
      s16.data_out      = mic_st->resampled_frames_int16;
      s16.input_frames  = resampler_data.input_frames;
      s16.output_frames = 0;
      /* Same unbounded-output contract as the game path: the driver emits
       * until its input runs out, with no reference to the destination
       * size. */
      s16.ratio         = audio_driver_bound_ratio(resampler_data.ratio,
            resampler_data.input_frames,
            mic_st->resampled_frames_int16_length
                     / (2 * sizeof(int16_t)));
      microphone->resampler_int16_process(
            microphone->resampler_data_int16, &s16);

      return microphone_resampled_output(microphone, mic_st->resampled_frames_int16,
            s16.output_frames, MIC_FILL_LEFT_S16, dst, num_frames);
   }

   /* First we need to format the input for the resampler. */
   /* If this mic provides floating-point samples... */
   if (sample_size == sizeof(float))
      /* Samples are already in floating-point, so we just need to up-channel them. */
      convert_to_dual_mono_float(mic_st->dual_mono_frames,
            (const float*)input, resampler_data.input_frames);
   else
   {
      /* Samples are 16-bit, so we need to convert them first. */
      const int16_t *in = (const int16_t*)input;
      size_t k;
      for (k = 0; k < resampler_data.input_frames; k++)
         mic_st->dual_mono_frames[2 * k] = mic_st->dual_mono_frames[2 * k + 1]
               = in[k] * (1.0f / 32768.0f);
   }

   resampler_data.ratio = audio_driver_bound_ratio(resampler_data.ratio,
         resampler_data.input_frames,
         mic_st->resampled_frames_length / (2 * sizeof(float)));

   if (microphone->resampler_data)
      microphone->resampler->process(microphone->resampler_data, &resampler_data);
   else
      resampler_data.output_frames = 0;

   return microphone_resampled_output(microphone, mic_st->resampled_frames,
         resampler_data.output_frames, MIC_FILL_LEFT_FLOAT, dst, num_frames);
}

static size_t microphone_driver_flush(
      microphone_driver_state_t *mic_st,
      retro_microphone_t *microphone,
      size_t num_frames, int16_t *dst)
{
   /* The worker's snapshot when it is running, so the capture path does
    * not read ::flags on a thread that does not own it; the
    * frame-synchronous path derives it as before. The sample size and
    * the USE_FLOAT bit say the same thing - the device's format, fixed
    * at open - so every test below asks this rather than the flags word
    * the main thread keeps writing. */
#ifdef HAVE_THREADS
   unsigned sample_size = microphone->worker_sample_size
         ? microphone->worker_sample_size
         : mic_driver_get_sample_size(microphone);
#else
   /* No worker without threads; the frame-synchronous path derives it. */
   unsigned sample_size = mic_driver_get_sample_size(microphone);
#endif
   size_t bytes_to_read = MIN(num_frames, AUDIO_CHUNK_SIZE_NONBLOCKING) * sample_size;
   int bytes_read;

   /* 16-bit at the requested rate has nothing to change: the device
    * reads into the core buffer or ring. The worker waits for room
    * before calling and is the only producer. */
   if (     sample_size == sizeof(int16_t)
         && fabs((double)microphone->effective_params.rate
            / (double)microphone->actual_params.rate - 1.0) < 1e-8)
   {
      void  *span = NULL;
      size_t want;
      if (dst)
      {
         bytes_read = mic_st->driver->read(mic_st->driver_context,
               microphone->microphone_context, dst, bytes_to_read);
         return bytes_read > 0 ? MIN((size_t)bytes_read, bytes_to_read) / sizeof(*dst) : 0;
      }
      want = microphone_write_span(microphone, &span);
      if (want > bytes_to_read)
         want = bytes_to_read;
      want &= ~(size_t)1;
      if (want && span)
      {
         bytes_read = mic_st->driver->read(mic_st->driver_context,
               microphone->microphone_context, span, want);
         if (bytes_read < 0)
            bytes_read = 0;
         if ((size_t)bytes_read > want)
            bytes_read = (int)want;
         bytes_read &= ~1;
         retro_spsc_write_end(&microphone->outgoing_samples,
               (size_t)bytes_read);
         return (size_t)bytes_read / sizeof(int16_t);
      }
      retro_spsc_write_end(&microphone->outgoing_samples, 0);
      if (!mic_st->input_frames)
         return 0;
   }

   retro_assert(mic_st->input_frames != NULL);
   bytes_to_read = MIN(bytes_to_read, mic_st->input_frames_length);
   /* Keep a device queue loan local to this flush. A short or wrapped
    * batch uses read() so its wait policy and batch boundaries stand. */
   if (bytes_to_read && mic_st->driver->release_read)
   {
      size_t loan = bytes_to_read;
      const void *input = NULL;
      if (mic_st->driver->borrow_read_some)
         input = mic_st->driver->borrow_read_some(microphone->microphone_context, &loan);
      else if (mic_st->driver->borrow_read)
         input = mic_st->driver->borrow_read(microphone->microphone_context, loan);
      if (input)
      {
         size_t result = microphone_process_input(mic_st, microphone,
               input, loan / sample_size, sample_size, num_frames, dst);
         mic_st->driver->release_read(microphone->microphone_context, loan);
         return result;
      }
   }

   bytes_read = mic_st->driver->read(
         mic_st->driver_context,
         microphone->microphone_context,
         mic_st->input_frames,
         bytes_to_read);

   if (bytes_read <= 0)
      return 0;

   /* A driver must not report more than it was asked for.  Nothing else
    * validates this, and every buffer below is sized from the request, so
    * an over-report would run the dual-mono up-channel and the resampler
    * off the end of their allocations. */
   if ((size_t)bytes_read > bytes_to_read)
      bytes_read = (int)bytes_to_read;

   return microphone_process_input(mic_st, microphone, mic_st->input_frames,
         bytes_read / sample_size, sample_size, num_frames, dst);
}

#ifdef HAVE_THREADS
/* The capture worker: block on the device, flush a slice, repeat.
 *
 * Everything expensive in the old read path happens here instead - the
 * blocking read, the dual-mono up-channel and the resampler - so the
 * core's retro_microphone_read() is left with a fifo read. That is the
 * same split the threaded playback pipeline makes, in the same place,
 * for the same reason: none of it belongs inside a frame.
 *
 * wait_readable() is bounded by contract, so a device that stops
 * delivering returns 0 and this loops back to check capture_running
 * rather than parking. */
static void microphone_driver_capture_thread(void *data)
{
   microphone_driver_state_t *mic_st = (microphone_driver_state_t*)data;
   retro_microphone_t *microphone    = &mic_st->microphone;
   unsigned empty                    = 0;

   while (retro_atomic_load_acquire_int(&microphone->capture_running))
   {
      size_t slice = AUDIO_CHUNK_SIZE_NONBLOCKING;
      unsigned sample_size;
      size_t room;
      int demand_key = 0;

      if (     !mic_st->driver
            || !microphone->outgoing_init)
         break;

      if (!retro_atomic_load_acquire_int(&microphone->capture_enabled))
      {
         int key = retro_eventcount_prepare_wait(&microphone->capture_park);
         if (     retro_atomic_load_acquire_int(&microphone->capture_enabled)
               || !retro_atomic_load_acquire_int(&microphone->capture_running))
            retro_eventcount_cancel_wait(&microphone->capture_park);
         else
            retro_eventcount_commit_wait(&microphone->capture_park, key);
         continue;
      }

      /* Do not read more than the ring can take, or the flush would
       * discard what it could not enqueue and the device would run
       * ahead of the core.  Producer-side query, no lock needed. */
      room = microphone_outgoing_room(microphone);

      sample_size = microphone->worker_sample_size;
      if (room < slice * sizeof(int16_t))
      {
         /* The core is not consuming; wait for it rather than spin.
          * Registered before the room is read again, so a read that
          * lands from here on either shows up in the re-check or makes
          * the commit return at once. */
         int key = retro_eventcount_prepare_wait(&microphone->capture_park);
         if (     microphone_outgoing_room(microphone) >= slice * sizeof(int16_t)
               || !retro_atomic_load_acquire_int(&microphone->capture_running))
            retro_eventcount_cancel_wait(&microphone->capture_park);
         else
            retro_eventcount_commit_wait_timeout(&microphone->capture_park,
                  key, 20000);
         continue;
      }

      /* Register before probing the device. A core read may request
       * more samples while the probe or the transfer is in progress. */
      if (mic_st->driver->bounded_device_read)
         demand_key = retro_eventcount_prepare_wait(&microphone->capture_park);

      /* What the device has now, which can be less than was asked for:
       * a driver returns short whenever its bounded wait expires with
       * something in hand, and alsa returns a period even when the
       * slice spans several. read() blocks until it has everything it
       * was asked for, so reading the whole slice on a short count
       * parks the worker inside the driver - and teardown joins this
       * thread unconditionally. A bounded direct read needs no probe. */
      if (mic_st->driver->wait_readable)
      {
         size_t want = slice * sample_size;
         size_t got  = mic_st->driver->wait_readable(mic_st->driver_context,
               microphone->microphone_context, want);

         if (got < sample_size && !mic_st->driver->bounded_device_read)
         {
            /* A lost or still connecting device answers at once, so
             * after a run of empty waits the pace has to come from here. */
            if (++empty > 8)
            {
               int key = retro_eventcount_prepare_wait(&microphone->capture_park);
               if (     retro_atomic_load_acquire_int(&microphone->capture_enabled)
                     && retro_atomic_load_acquire_int(&microphone->capture_running))
                  retro_eventcount_commit_wait_timeout(&microphone->capture_park,
                        key, 10000);
               else
                  retro_eventcount_cancel_wait(&microphone->capture_park);
            }
            continue;
         }
         empty = 0;
         if (got < want)
            slice = got / sample_size;
      }

      /* The flush - device read, up-channel, resample, ring write -
       * runs without the lock: SPSC, this thread is the producer.  The
       * core's read no longer waits behind the resampler. */
      if ((!slice || !microphone_driver_flush(mic_st, microphone, slice, NULL))
            && mic_st->driver->bounded_device_read)
      {
         /* No samples. The next core read asks for another transfer;
          * teardown also wakes us. No timer paces an idle device. */
         if (retro_atomic_load_acquire_int(&microphone->capture_running))
            retro_eventcount_commit_wait(&microphone->capture_park, demand_key);
         else
            retro_eventcount_cancel_wait(&microphone->capture_park);
         continue;
      }
      if (mic_st->driver->bounded_device_read)
         retro_eventcount_cancel_wait(&microphone->capture_park);
      retro_eventcount_notify(&microphone->capture_park);
   }
}

/* True when this microphone is being served by the worker. */
static bool microphone_driver_capture_threaded(
      const microphone_driver_state_t *mic_st,
      const retro_microphone_t *microphone)
{
   return microphone->capture_thread != NULL;
}
#endif

/* How long a frame-synchronous read stays with a device that delivers
 * nothing. Past the period of any latency worth setting. */
#define MICROPHONE_STALL_USEC 100000

/* With no worker nothing empties the device while the core is not
 * listening. Take what it has, and never wait for more: a fast-forward
 * would be held to the speed of the capture. @scratch is the core's own
 * buffer, about to be silenced. */
static void microphone_drain_device(microphone_driver_state_t *mic_st,
      retro_microphone_t *microphone, void *scratch, size_t len)
{
   const microphone_driver_t *driver = mic_st->driver;
   void *ctx                         = microphone->microphone_context;

   if (driver->drop_queued)
      driver->drop_queued(mic_st->driver_context, ctx);
   else if (driver->borrow_read_some && driver->release_read)
   {
      unsigned blocks;
      for (blocks = 0; blocks < 64; blocks++)
      {
         size_t loan = INT_MAX;
         if (!driver->borrow_read_some(ctx, &loan))
            break;
         driver->release_read(ctx, loan);
      }
   }
   else if (driver->wait_readable)
   {
      size_t avail = driver->wait_readable(mic_st->driver_context, ctx, 0);
      len         -= len % mic_driver_get_sample_size(microphone);
      while (avail && len)
      {
         int got = driver->read(mic_st->driver_context, ctx, scratch,
               MIN(avail, len));
         if (got <= 0 || (size_t)got >= avail)
            break;
         avail -= (size_t)got;
      }
   }
}

/* Opens a lost microphone again, on whatever its driver now finds. The
 * core keeps its handle and gets silence in between. An open can take a
 * while and this is the core's frame, so the tries get rarer: at once,
 * then after 1, 2, 4... up to 32 seconds, or when a new default is there. */
static bool microphone_driver_reopen(microphone_driver_state_t *mic_st,
      retro_microphone_t *microphone)
{
   const microphone_driver_t *driver = mic_st->driver;
   retro_time_t now                  = cpu_features_get_time_usec();

   if (!(microphone->flags & MICROPHONE_FLAG_PENDING))
   {
      RARCH_WARN("[Microphone] The capture device was lost or replaced.\n");
      mic_driver_microphone_handle_free(microphone, true);
   }
   if (     mic_st->reopen_tries && now < mic_st->reopen_at
         && !(    retro_atomic_load_acquire_int(&mic_st->reopen_request)
               && retro_atomic_fetch_and_int(&mic_st->reopen_request, 0)))
      return false;

   /* What the driver holds may be gone along with the device: PipeWire's
    * connection is, when the daemon restarts. */
   if (mic_st->reopen_tries || !mic_st->driver_context)
   {
      if (mic_st->driver_context && driver->free)
         driver->free(mic_st->driver_context);
      mic_st->driver_context = driver->init ? driver->init() : NULL;
   }
   if (     mic_st->driver_context
         && mic_driver_open_mic_internal(microphone)
         && !driver->mic_alive(mic_st->driver_context,
               microphone->microphone_context))
      mic_driver_microphone_handle_free(microphone, true);

   mic_st->reopen_at = cpu_features_get_time_usec()
         + ((retro_time_t)1000000 << MIN(mic_st->reopen_tries, 5));
   mic_st->reopen_tries++;
   if (microphone->flags & MICROPHONE_FLAG_PENDING)
      return false;
   RARCH_LOG("[Microphone] Capturing again.\n");
   return true;
}

int microphone_driver_read(retro_microphone_t *microphone, int16_t* frames, size_t num_frames)
{
   uint32_t runloop_flags            = runloop_get_flags();
   size_t frames_remaining           = num_frames;
   microphone_driver_state_t *mic_st = &mic_driver_st;
   const microphone_driver_t *driver = mic_st->driver;
   bool core_paused                  = (runloop_flags & RUNLOOP_FLAG_PAUSED)           ? true : false;
   bool is_fastforward               = (runloop_flags & RUNLOOP_FLAG_FASTMOTION)       ? true : false;
   bool is_slowmo                    = (runloop_flags & RUNLOOP_FLAG_SLOWMOTION)       ? true : false;
   bool is_rewind                    = state_manager_frame_is_reversed();
   bool driver_active                = (mic_st->flags & MICROPHONE_DRIVER_FLAG_ACTIVE) ? true : false;

   /* If the provided arguments aren't valid... */
   if (!frames || !microphone)
      return -1;

   /* If the microphone or driver aren't active... */
   if (!driver_active || !(microphone->flags & MICROPHONE_FLAG_ACTIVE))
      return -1;

   /* If the driver is invalid or doesn't have the functions it needs... */
   if (!driver || !driver->read || !driver->mic_alive)
      return -1;

   /* If the core didn't actually ask for any frames... */
   if (num_frames == 0)
      return 0;

   if (    (microphone->flags & MICROPHONE_FLAG_ENABLED)
      && !(microphone->flags & MICROPHONE_FLAG_SUSPENDED)
      && !(is_fastforward || is_slowmo || is_rewind || core_paused))
   {
      if (     (microphone->flags & MICROPHONE_FLAG_PENDING)
            || !mic_st->driver_context || !microphone->microphone_context
            || (     retro_atomic_load_acquire_int(&mic_st->reopen_request)
                  && retro_atomic_fetch_and_int(&mic_st->reopen_request, 0))
            || !driver->mic_alive(mic_st->driver_context,
                  microphone->microphone_context))
         microphone_driver_reopen(mic_st, microphone);
      else if (mic_st->reopen_tries
            && cpu_features_get_time_usec() >= mic_st->reopen_at)
         mic_st->reopen_tries = 0;
   }

   if (   (microphone->flags & MICROPHONE_FLAG_PENDING)
      ||  (microphone->flags & MICROPHONE_FLAG_SUSPENDED)
      || !(microphone->flags & MICROPHONE_FLAG_ENABLED)
      || is_fastforward
      || is_slowmo
      || is_rewind
      || core_paused
      )
   { /* If the microphone is pending, suspended, or disabled...
        ...or if the core is paused, in fast-forward, slow-mo, or rewind...*/
      /* Capture goes on through fast-forward, slow-mo and rewind, unheard. */
      microphone_discard_queued(microphone);
      if (     !core_paused
            && !(microphone->flags & (MICROPHONE_FLAG_PENDING | MICROPHONE_FLAG_SUSPENDED))
            &&  (microphone->flags & MICROPHONE_FLAG_ENABLED)
            &&   microphone->microphone_context
#ifdef HAVE_THREADS
            &&  !microphone->capture_thread
#endif
         )
         microphone_drain_device(mic_st, microphone, frames,
               num_frames * sizeof(*frames));
      memset(frames, 0, num_frames * sizeof(*frames));
      return (int)num_frames;
      /* ...then copy silence to the provided buffer. Not an error if the mic is pending,
       * because the user might have requested a microphone
       * before the driver could provide it. */
   }

   /* Why mute the mic when the core isn't running at standard speed?
    * Because I couldn't think of anything useful for the mic to do.
    * If you can, send a PR! */

   /* If the core asked for more frames than the ring can hold... */
   if (num_frames > microphone->outgoing_size / sizeof(*frames))
      return -1;

#ifdef HAVE_THREADS
   if (microphone_driver_capture_threaded(mic_st, microphone))
   {
      /* The worker is doing the reading, the up-channelling and the
       * resampling; all that is left here is to take what it has, and
       * to wait a bounded moment if it has not caught up. Silence is
       * the same answer the synchronous path gives for a device that
       * will not deliver, arrived at without blocking the frame on it. */
      size_t want   = num_frames * sizeof(int16_t);
      size_t queued = retro_spsc_read_avail(&microphone->outgoing_samples);
      size_t keep   = want + (size_t)microphone->effective_params.rate
            * config_get_ptr()->uints.microphone_latency / 1000 * sizeof(int16_t);
      size_t got;

      /* The core takes samples as fast as they are made and no faster,
       * so what gathers while it is held up - a load, a stalled device
       * catching up - would be delay for good. Past what the worker's
       * slices and the latency account for, the oldest go. */
      if (queued > MAX(2 * keep, 4 * AUDIO_CHUNK_SIZE_NONBLOCKING * sizeof(int16_t)))
      {
         retro_spsc_skip(&microphone->outgoing_samples, queued - keep);
         retro_eventcount_notify(&microphone->capture_park);
      }

      if (!driver->bounded_device_read &&
            retro_spsc_read_avail(&microphone->outgoing_samples) < want)
      {
         int key = retro_eventcount_prepare_wait(&microphone->capture_park);
         /* One bounded wait, not a loop: a frame does not get held for
          * a device that will not deliver, and silence below is the
          * same answer the synchronous path gives. */
         if (retro_spsc_read_avail(&microphone->outgoing_samples) >= want)
            retro_eventcount_cancel_wait(&microphone->capture_park);
         else
            retro_eventcount_commit_wait_timeout(&microphone->capture_park,
                  key, 10000);
      }
      /* Consumer side, no lock: SPSC. */
      got = retro_spsc_read(&microphone->outgoing_samples, frames, want);
      retro_eventcount_notify(&microphone->capture_park);

      if (got < want)
         memset((uint8_t*)frames + got, 0, want - got);
      return (int)num_frames;
   }
#endif

   {
      unsigned stall_count     = 0;
      retro_time_t stall_start = 0;

      if (     microphone->stalled
            && driver->wait_readable
            && !driver->wait_readable(mic_st->driver_context,
                  microphone->microphone_context, 0))
      {
         memset(frames, 0, num_frames * sizeof(*frames));
         return (int)num_frames;
      }
      microphone->stalled = false;

      /* With no worker, drain earlier surplus before lending the
       * rest of the core buffer to each synchronous flush. */
      frames_remaining -= retro_spsc_read(&microphone->outgoing_samples,
            frames, num_frames * sizeof(*frames)) / sizeof(*frames);
      while (frames_remaining)
      {
         size_t frames_read = microphone_driver_flush(mic_st, microphone,
               frames_remaining, frames + (num_frames - frames_remaining));
         if (frames_read == 0)
         {
            if (driver->bounded_device_read)
            {
               memset(frames + (num_frames - frames_remaining), 0,
                     frames_remaining * sizeof(*frames));
               return (int)num_frames;
            }
            /* Counted for a driver that returns at once, timed for one
             * that waits before it comes back empty. */
            if (!stall_count++)
               stall_start = cpu_features_get_time_usec();
            if (     stall_count > 512
                  || cpu_features_get_time_usec() - stall_start
                        > MICROPHONE_STALL_USEC)
            { /* Driver isn't providing data; return silence */
               microphone->stalled = true;
               /* Preserve a partial direct read just as the queued path does. */
               if (frames_remaining < num_frames)
                  retro_spsc_write(&microphone->outgoing_samples, frames,
                        (num_frames - frames_remaining) * sizeof(*frames));
               memset(frames, 0, num_frames * sizeof(int16_t));
               return (int)num_frames;
            }
         }
         else
            stall_count = 0;
         frames_remaining -= frames_read;
      }
   }
   return (int)num_frames;
}

bool microphone_driver_get_effective_params(const retro_microphone_t *microphone, retro_microphone_params_t *params)
{
   /* If the arguments are null... */
   if (!microphone || !params)
      return false;
   /* If this isn't an opened microphone... */
   if (!(microphone->flags & MICROPHONE_FLAG_ACTIVE))
      return false;
   *params = microphone->effective_params;
   return true;
}

/* NOTE: The core may request a microphone before the driver is ready.
 * A pending handle will be provided in that case, and the frontend will
 * initialize the microphone when the time is right;
 * do not call this function twice on the same mic. */
retro_microphone_t *microphone_driver_open_mic(const retro_microphone_params_t *params)
{
   microphone_driver_state_t *mic_st     = &mic_driver_st;
   const settings_t *settings            = config_get_ptr();
   const microphone_driver_t *mic_driver = mic_st->driver;
   void *driver_context                  = mic_st->driver_context;

   if (!settings)
      return NULL;

   /* Not checking mic_st->flags because they might not be set yet;
    * don't forget, the core can ask for a mic
    * before the audio driver is ready to create one. */
   if (!settings->bools.microphone_enable)
   {
      RARCH_DBG("[Microphone] Refused to open microphone because it's disabled in the settings.\n");
      return NULL;
   }

   if (mic_driver == &microphone_null)
   {
      RARCH_WARN("[Microphone] Cannot open microphone, null driver is configured.\n");
      return NULL;
   }

   if (        !mic_driver
            && (string_is_equal(settings->arrays.microphone_driver, "null")
            || !*settings->arrays.microphone_driver))
   { /* If the mic driver hasn't been initialized, but it's not going to be... */
      RARCH_ERR("[Microphone] Cannot open microphone as the driver won't be initialized.\n");
      return NULL;
   }

   /* If the core has requested a second microphone... */
   if (mic_st->microphone.flags & MICROPHONE_FLAG_ACTIVE)
   {
      RARCH_ERR("[Microphone] Failed to open a second microphone, frontend only supports one at a time right now.\n");
      if (mic_st->microphone.flags & MICROPHONE_FLAG_PENDING)
         /* If that mic is pending... */
         RARCH_ERR("[Microphone] A microphone is pending initialization.\n");
      else
         /* That mic is initialized */
         RARCH_ERR("[Microphone] An initialized microphone exists.\n");

      return NULL;
   }

   /* Cores might ask for a microphone before the audio driver is ready to provide them;
    * if that happens, we have to initialize the microphones later.
    * But the user still wants a handle, so we'll give them one.
    */
   mic_driver_microphone_handle_init(&mic_st->microphone, params);

   /* If driver_context is NULL, the handle won't have
    * a valid microphone context (but we'll create one later) */
   if (driver_context)
   {
      /* If the microphone driver is ready to open a microphone... */
      if (mic_driver_open_mic_internal(&mic_st->microphone)) /* If the microphone was successfully initialized... */
         RARCH_LOG("[Microphone] Opened the requested microphone successfully.\n");
      else
         goto error;
   }
   else
   { /* If the driver isn't ready to create a microphone... */
      mic_st->microphone.flags |= MICROPHONE_FLAG_PENDING;
      RARCH_LOG("[Microphone] Microphone requested before driver context was ready; deferring initialization.\n");
   }

   return &mic_st->microphone;
error:
   mic_driver_microphone_handle_free(&mic_st->microphone, false);
   /* This function cleans up any resources and unsets all flags */

   return NULL;
}

static bool microphone_driver_free_devices_list(void)
{
   microphone_driver_state_t *mic_st = &mic_driver_st;
   const microphone_driver_t *mic    = mic_st->devices_list_driver;
   if (!mic_st->devices_list)
      return false;
   /* Released by the driver that built it, with no context: none of
    * the microphone drivers' frees read one, and the context it was
    * built with may be gone. */
   if (mic && mic->device_list_free)
      mic->device_list_free(NULL, mic_st->devices_list);
   else
      audio_device_list_free(mic_st->devices_list);
   mic_st->devices_list        = NULL;
   mic_st->devices_list_driver = NULL;
   return true;
}

/* The driver whose device_list_new to call, as for audio: the running
 * driver when it is the one configured, the configured driver with no
 * context otherwise. The list was built once at init, only when the
 * driver had opened, and always from the running driver: a driver
 * picked in the menu showed the old driver's devices until a restart,
 * and one that failed to open showed nothing to pick instead. */
static const microphone_driver_t *microphone_driver_enumeration_driver(
      microphone_driver_state_t *mic_st, const void **ctx)
{
   settings_t *settings           = config_get_ptr();
   const microphone_driver_t *mic = mic_st->driver;
   *ctx                           = mic_st->driver_context;
   if (     mic && mic_st->driver_context
         && string_is_equal(mic->ident, settings->arrays.microphone_driver))
      return mic;
   {
      int i = (int)driver_find_index("microphone_driver",
            settings->arrays.microphone_driver);
      *ctx  = NULL;
      if (i >= 0)
         return microphone_drivers[i];
   }
   return NULL;
}

void microphone_driver_refresh_devices_list(void)
{
   microphone_driver_state_t *mic_st = &mic_driver_st;
   const void *ctx                   = NULL;
   const microphone_driver_t *mic;
   microphone_driver_free_devices_list();
   mic = microphone_driver_enumeration_driver(mic_st, &ctx);
   if (mic && mic->device_list_new)
   {
      mic_st->devices_list        = mic->device_list_new(ctx);
      mic_st->devices_list_driver = mic;
   }
}

bool microphone_driver_deinit(bool is_reset)
{
   microphone_driver_state_t *mic_st = &mic_driver_st;
   const microphone_driver_t *mic    = mic_st->driver;

   microphone_driver_free_devices_list();
   microphone_driver_close_mic_internal(&mic_st->microphone, is_reset);
   /* Lost, and the driver with it: there was no context to close it by. */
   if (!is_reset && !mic_st->driver_context && mic_st->reopen_tries)
      memset(&mic_st->microphone, 0, sizeof(mic_st->microphone));
   mic_st->reopen_tries = 0;

   if (mic && mic->free)
   {
      if (mic_st->driver_context)
         mic->free(mic_st->driver_context);

      mic_st->driver_context = NULL;
   }

   /* Only the shared arena owns storage. */
   mic_st->dual_mono_frames_int16        = NULL;
   mic_st->dual_mono_frames_int16_length = 0;
   mic_st->resampled_frames_int16        = NULL;
   mic_st->resampled_frames_int16_length = 0;

   if (mic_st->arena_float)
      memalign_free(mic_st->arena_float);
   mic_st->arena_float                   = NULL;
   mic_st->input_frames                  = NULL;
   mic_st->input_frames_length           = 0;
   mic_st->dual_mono_frames              = NULL;
   mic_st->dual_mono_frames_length       = 0;
   mic_st->resampled_frames              = NULL;
   mic_st->resampled_frames_length       = 0;

   mic_st->resampler_quality  = RESAMPLER_QUALITY_DONTCARE;
   mic_st->flags             &= ~MICROPHONE_DRIVER_FLAG_ACTIVE;
   memset(mic_st->resampler_ident, '\0', sizeof(mic_st->resampler_ident));

   return true;
}

const char *microphone_driver_step_device(const char *current, bool next)
{
   return audio_device_step(mic_driver_st.devices_list, current, next);
}

bool microphone_driver_get_devices_list(void **data)
{
   struct audio_device_list**ptr     = (struct audio_device_list**)data;
   if (!ptr)
      return false;
   *ptr = mic_driver_st.devices_list;
   return true;
}
#endif

/* Keep optional startup work out of the common initialization body. */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static bool audio_driver_transport_configure(const settings_t *settings)
{
#ifdef HAVE_THREADS
   uint32_t tempo;
#endif
   uint32_t rate_bits;
   audio_driver_state_t *audio_st = &audio_driver_st;
   audio_st->transport_lpf_only   = !settings->bools.audio_time_stretch
      && settings->bools.audio_time_stretch_lowpass;
   if (!settings->bools.audio_time_stretch && !audio_st->transport_lpf_only)
      return true;
   memcpy(&rate_bits, &audio_st->input, sizeof(rate_bits));
   if (rate_bits >= UINT32_C(0x7f800000)
         || audio_st->input < 8000.0f || audio_st->input > 192000.0f)
      return false;
   if (!audio_st->pipe_threaded)
      return (audio_st->core_multi || audio_st->core_layout == AUDIO_LAYOUT_STEREO)
         && audio_driver_inline_prepare(audio_st, audio_st->core_float,
               audio_st->core_multi ? AUDIO_PIPE_CANON_CHANNELS : 2);
#ifdef HAVE_THREADS
   /* The front pair drives one shared search for every native channel. */
   if (audio_driver_transport_runloop_tempo(&tempo))
      return audio_driver_pipeline_transport_start_runloop(
            (unsigned)audio_st->input, 3, settings->bools.audio_time_stretch_lowpass);
   if (audio_driver_pipeline_transport_prepare((unsigned)audio_st->input, 3))
   {
      audio_st->pipe_transport_follow = AUDIO_TRANSPORT_FOLLOW | AUDIO_TRANSPORT_UPDATE
         | (settings->bools.audio_time_stretch_lowpass ? AUDIO_TRANSPORT_LOWPASS : 0);
      return audio_driver_transport_recover(false, 65536);
   }
#endif
   return false;
}
