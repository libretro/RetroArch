/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (audio_resampler.h).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef __LIBRETRO_SDK_AUDIO_RESAMPLER_DRIVER_H
#define __LIBRETRO_SDK_AUDIO_RESAMPLER_DRIVER_H

#include <stdint.h>
#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include <audio/sinc_resampler_int16.h>

RETRO_BEGIN_DECLS

#define RESAMPLER_SIMD_SSE      (1 << 0)
#define RESAMPLER_SIMD_SSE2     (1 << 1)
#define RESAMPLER_SIMD_VMX      (1 << 2)
#define RESAMPLER_SIMD_VMX128   (1 << 3)
#define RESAMPLER_SIMD_AVX      (1 << 4)
#define RESAMPLER_SIMD_NEON     (1 << 5)
#define RESAMPLER_SIMD_SSE3     (1 << 6)
#define RESAMPLER_SIMD_SSSE3    (1 << 7)
#define RESAMPLER_SIMD_MMX      (1 << 8)
#define RESAMPLER_SIMD_MMXEXT   (1 << 9)
#define RESAMPLER_SIMD_SSE4     (1 << 10)
#define RESAMPLER_SIMD_SSE42    (1 << 11)
#define RESAMPLER_SIMD_AVX2     (1 << 12)
#define RESAMPLER_SIMD_VFPU     (1 << 13)
#define RESAMPLER_SIMD_PS       (1 << 14)
#define RESAMPLER_SIMD_AVX512   (1 << 22)

enum resampler_quality
{
   RESAMPLER_QUALITY_DONTCARE = 0,
   RESAMPLER_QUALITY_LOWEST,
   RESAMPLER_QUALITY_LOWER,
   RESAMPLER_QUALITY_NORMAL,
   RESAMPLER_QUALITY_HIGHER,
   RESAMPLER_QUALITY_HIGHEST
};

/* A bit-mask of all supported SIMD instruction sets.
 * Allows an implementation to pick different
 * resampler_implementation structs.
 */
typedef unsigned resampler_simd_mask_t;

#define RESAMPLER_API_VERSION 1

/**
 * A struct that groups the input and output of a resampler.
 */
struct resampler_data
{
   /**
    * The buffer containing the data to be resampled.
    */
   const float *data_in;

   /**
    * The buffer that will be used to store resampled output.
    * Must be allocated in advance, and must not be the same as data_in.
    */
   float *data_out;

   /**
    * The size of ::data_in, in frames (\em not bytes or samples).
    * For example, 32-bit stereo frames would consist of 8 bytes
    * (two 4-byte floats per frame).
    */
   size_t input_frames;

   /**
    * The number of frames (\em not bytes or samples) that the resampler produced.
    * This value is set by the resampler.
    * The resampler may not provide the same number of frames with each use,
    * so be sure to check this value.
    */
   size_t output_frames;

   /**
    * The desired ratio of output_frames to input_frames.
    * This value is used to determine the number of frames written to \c data_out.
    * If this value is (almost) equal to 1,
    * then resampling may be skipped.
    */
   double ratio;
};

/* Returns true if config key was found. Otherwise,
 * returns false, and sets value to default value.
 */
typedef int (*resampler_config_get_float_t)(void *userdata,
      const char *key, float *value, float default_value);

typedef int (*resampler_config_get_int_t)(void *userdata,
      const char *key, int *value, int default_value);

/* Allocates an array with values. free() with resampler_config_free_t. */
typedef int (*resampler_config_get_float_array_t)(void *userdata,
      const char *key, float **values, unsigned *out_num_values,
      const float *default_values, unsigned num_default_values);

typedef int (*resampler_config_get_int_array_t)(void *userdata,
      const char *key, int **values, unsigned *out_num_values,
      const int *default_values, unsigned num_default_values);

typedef int (*resampler_config_get_string_t)(void *userdata,
      const char *key, char **output, const char *default_output);

/* Calls free() in host runtime. Sometimes needed on Windows.
 * free() on NULL is fine. */
typedef void (*resampler_config_free_t)(void *ptr);

struct resampler_config
{
   resampler_config_get_float_t get_float;
   resampler_config_get_int_t get_int;

   resampler_config_get_float_array_t get_float_array;
   resampler_config_get_int_array_t get_int_array;

   resampler_config_get_string_t get_string;
   /* Avoid problems where resampler plug and host are
    * linked against different C runtimes. */
   resampler_config_free_t free;
};

/* Bandwidth factor. Will be < 1.0 for downsampling, > 1.0 for upsampling.
 * Corresponds to expected resampling ratio. */
typedef void *(*resampler_init_t)(const struct resampler_config *config,
      double bandwidth_mod, enum resampler_quality quality,
      resampler_simd_mask_t mask);

/* Frees the handle. */
typedef void (*resampler_free_t)(void *data);

/* Processes input data. */
typedef void (*resampler_process_t)(void *_data, struct resampler_data *data);

/* Forgets the stream's history - the sample rings, the phase, the
 * fractional position - leaving the configuration: tables, taps,
 * quality. What a fresh init() would hold before its first process(),
 * without the allocation, so a stream can be resumed after a gap
 * on the thread that resamples. */
typedef void (*resampler_reset_t)(void *data);

/* A new instance over data's tables with a fresh stream of its own,
 * freed like any other. */
typedef void *(*resampler_sibling_t)(void *data);

/* The most input frames, at most @max_input, whose process() at @ratio
 * is sure to produce no more than @max_output frames - exact for this
 * stream's state, where the backend can tell, so a caller producing into
 * a buffer of @max_output frames fills it to within the frames one
 * input frame makes. 0 where it cannot tell (the caller then sizes from
 * a bound), or where no input fits. The stream is not changed. */
typedef size_t (*resampler_fit_t)(void *data, double ratio,
      size_t max_output, size_t max_input);

/* The stream's state as bytes, for a savestate: everything reset()
 * forgets, nothing of the configuration. With @buf NULL, the size.
 * Otherwise copies the state out to @buf (@write 0) or in from it
 * (@write 1) and returns the bytes moved, or 0 when @len is not the
 * size, which leaves the stream as it was: a state from an instance of
 * another configuration is refused, and the caller resets instead. The
 * instance read into has the configuration the state came from. */
typedef size_t (*resampler_state_t)(void *data, void *buf, size_t len,
      int write);

/* What a backend reads of the settings the frontend exposes. One that
 * reads neither leaves this zero, and the frontend has no control to
 * offer for it. */
#define RESAMPLER_CAP_QUALITY       (1 << 0)
#define RESAMPLER_CAP_HQ_OVERSAMPLE (1 << 1)

typedef struct retro_resampler
{
   resampler_init_t     init;
   resampler_process_t  process;
   resampler_free_t     free;

   /* Must be RESAMPLER_API_VERSION */
   unsigned api_version;

   /* Human readable identifier of implementation. */
   const char *ident;

   /* Computer-friendly short version of ident.
    * Lower case, no spaces and special characters, etc. */
   const char *short_ident;

   /* Optional; last, so an implementation that does not set it is
    * NULL here, and the caller re-creates the state instead. */
   resampler_reset_t    reset;

   /* RESAMPLER_CAP_*, zero for a backend that reads neither. */
   unsigned caps;

   /* Optional: NULL where the backend has no tables worth sharing, and
    * the caller makes a fresh instance instead. */
   resampler_sibling_t  sibling;

   /* Optional; last, so a backend that does not set it is NULL here, and
    * the caller sizes its output from a bound instead. */
   resampler_fit_t      fit;

   /* Optional; NULL where the stream cannot be saved, and the caller
    * resets it on restore. */
   resampler_state_t    state;
} retro_resampler_t;

typedef struct audio_frame_float
{
   float l;
   float r;
} audio_frame_float_t;

extern retro_resampler_t sinc_resampler;

/* Fixed-rate capture. If has_mono reports true use only the bounded mono
 * processor, otherwise use the normal stereo processor. Free with the
 * sinc_resampler vtable in either case. */
void *sinc_resampler_init_capture(double ratio, enum resampler_quality quality,
      resampler_simd_mask_t mask);
bool sinc_resampler_has_mono(const void *state);

/* Only for fresh fixed-rate sinc capture states reporting mono support.
 * Resume until *input is NULL, even when *frames is zero. NULL dst drops
 * all remaining output while retaining the input history. */
size_t sinc_resampler_float_mono_s16(void *state, const float **input,
      size_t *frames, double ratio, int16_t *dst, size_t capacity);
#ifdef HAVE_CC_RESAMPLER
extern retro_resampler_t CC_resampler;
#ifndef _MIPS_ARCH_ALLEGREX
bool cc_resampler_has_mono(const void *state);
/* For fresh mono-capable states at their nominal rate. Resume each batch
 * with the returned cursor until *input is NULL. NULL dst drops the rest. */
size_t cc_resampler_float_mono_s16(void *state, const float **input,
      size_t *frames, double rate, int16_t *dst, size_t capacity);
#endif
#endif
extern retro_resampler_t nearest_resampler;

/* Resume at *input if capacity runs out during a repeated sample.
 * A NULL destination advances through all remaining input without stores. */
size_t nearest_resampler_float_mono_s16(void *state, const float **input,
      size_t *frames, double ratio, int16_t *dst, size_t capacity);

/* The deterministic integer counterpart of a float backend. Zeroed
 * where the named backend has no int16 implementation, which is the
 * caller's signal to keep the float path. */
typedef struct retro_resampler_int16
{
   void  *data;
   void (*process)(void *, struct resampler_data_int16 *);
   void (*reset)(void *);
   void (*free)(void *);
   void *(*sibling)(void *);
} retro_resampler_int16_t;

/* Builds the int16 counterpart of @short_ident - the short_ident of a
 * backend, not a user-facing name. @hq_oversampling is a request; a
 * backend that does not read it ignores it, as it ignores @quality.
 * Returns whether an instance was made; the struct is zeroed if not,
 * and its free() is the one that must release data. */
bool retro_resampler_int16_new(retro_resampler_int16_t *out,
      const char *short_ident, enum resampler_quality quality,
      double bw_ratio, bool hq_oversampling);

/* Fixed-rate microphone capture with an already resolved backend.
 * For sinc, process identifies the driver but only its mono entry is valid. */
bool retro_resampler_int16_new_capture(retro_resampler_int16_t *out,
      const retro_resampler_t *backend, enum resampler_quality quality,
      double ratio);

/* The backend the named one resolves to, by the lookup
 * retro_resampler_realloc() uses: NULL or an unknown name gives the
 * fallback. */
const retro_resampler_t *audio_resampler_driver_find(const char *ident);

/* The RESAMPLER_CAP_* of the named backend, by the same lookup
 * retro_resampler_realloc() uses, so an unknown name reports the
 * fallback's. Zero where the name is NULL or nothing is registered. */
unsigned audio_resampler_driver_caps(const char *ident);

/**
 * audio_resampler_driver_find_handle:
 * @index              : index of driver to get handle to.
 *
 * Returns: handle to audio resampler driver at index. Can be NULL
 * if nothing found.
 **/
const void *audio_resampler_driver_find_handle(int index);

/**
 * audio_resampler_driver_find_ident:
 * @index              : index of driver to get handle to.
 *
 * Returns: Human-readable identifier of audio resampler driver at index.
 * Can be NULL if nothing found.
 **/
const char *audio_resampler_driver_find_ident(int index);

/**
 * retro_resampler_realloc:
 * @re                         : Resampler handle
 * @backend                    : Resampler backend that is about to be set.
 * @ident                      : Identifier name for resampler we want.
 * @bw_ratio                   : Bandwidth ratio.
 *
 * Reallocates resampler. Will free previous handle before
 * allocating a new one. If ident is NULL, first resampler will be used.
 *
 * Returns: true (1) if successful, otherwise false (0).
 **/
bool retro_resampler_realloc(void **re, const retro_resampler_t **backend,
      const char *ident, enum resampler_quality quality, double bw_ratio);

/* Same lifetime/lookup semantics as realloc. HQ affects only sinc at nominal
 * ratios >= 2; other backends ignore it. Call only with processing stopped. */
bool retro_resampler_realloc_hq(void **re, const retro_resampler_t **backend,
      const char *ident, enum resampler_quality quality, double bw_ratio,
      bool hq_oversampling);

RETRO_END_DECLS

#endif
