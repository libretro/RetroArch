/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2023 Jesse Talavera-Greenberg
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

#ifndef RETROARCH_MICROPHONE_DRIVER_H
#define RETROARCH_MICROPHONE_DRIVER_H

#include <boolean.h>
#include "device_list.h"
#include <retro_common_api.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include <retro_atomic.h>
#endif
#include <libretro.h>
#include <audio/audio_resampler.h>
#include <audio/sinc_resampler_int16.h>
#include <retro_spsc.h>

/**
 * Flags that indicate the current state of the microphone driver.
 */
enum microphone_driver_state_flags
{
   /**
    * Indicates that the driver was successfully created
    * and is currently valid.
    * You may open microphones and query them for samples at any time.
    *
    * This flag does \em not mean that the core will receive audio;
    * the driver might be suspended.
    */
   MICROPHONE_DRIVER_FLAG_ACTIVE  = (1 << 0)
};

/**
 * Flags that indicate the current state of a particular microphone.
 */
enum microphone_state_flags
{
   /**
    * Indicates that the microphone was successfully created
    * and is currently valid.
    * You may query it for samples at any time.
    *
    * This flag does \em not mean that the core will receive anything,
    * as there are several situations where a mic will return silence.
    *
    * If this flag is not set, then the others are meaningless.
    * In that case, reads from this microphone will return an error.
    */
   MICROPHONE_FLAG_ACTIVE = (1 << 0),

   /**
    * Indicates that the core considers this microphone "on"
    * and ready to retrieve audio.
    *
    * Even if a microphone is opened, the user might not want it running constantly;
    * they might prefer to hold a button to use it.
    *
    * If this flag is not set, the microphone will not process input.
    * Reads from it will return an error.
    */
   MICROPHONE_FLAG_ENABLED = (1 << 1),

   /**
    * Indicates that this microphone was requested
    * before the microphone driver was initialized,
    * so the driver will need to create this microphone
    * when it's ready.
    *
    * This flag is also used to reinitialize microphones
    * that were closed as part of a driver reinit.
    *
    * If this flag is set, reads from this microphone return silence
    * of the requested length.
    */
   MICROPHONE_FLAG_PENDING = (1 << 2),

   /**
    * Indicates that the microphone provides floating-point samples,
    * as opposed to integer samples.
    *
    * All audio is sent through the resampler,
    * which operates on floating-point samples.
    *
    * If this flag is set, then the resampled output doesn't need
    * to be converted back to \c int16_t format.
    *
    * This won't significantly affect the audio that the core receives;
    * either way, it's supposed to receive \c int16_t samples.
    *
    * This flag won't be set if the selected microphone driver
    * doesn't support (or is configured to not use) \c float samples.
    *
    * @see microphone_driver_t::mic_use_float
    */
   MICROPHONE_FLAG_USE_FLOAT = (1 << 3),

   /**
    * Indicates that the microphone driver is not currently retrieving samples,
    * although it's valid and can be resumed.
    *
    * Usually set when RetroArch needs to simulate audio input
    * without actually rendering samples (e.g. runahead),
    * or when reinitializing the driver.
    *
    * If this flag is set, reads from this microphone return silence
    * of the requested length.
    *
    * This is different from \c MICROPHONE_FLAG_ACTIVE and \c MICROPHONE_FLAG_ENABLED;
    * \c MICROPHONE_FLAG_ACTIVE indicates that the microphone is valid,
    * and \c MICROPHONE_FLAG_ENABLED indicates that the core has the microphone turned on.
    */
   MICROPHONE_FLAG_SUSPENDED = (1 << 4)
};

/**
 * Driver object that tracks a microphone's state.
 * Pointers to this object are provided to cores
 * for use as opaque handles by \c retro_microphone_interface_t.
 */
struct retro_microphone
{
   /**
    * Pointer to the context object created by the underlying driver.
    * It will contain data that's specific to each driver,
    * such as device IDs or sample queues.
    */
   void *microphone_context;

   /**
    * Bit flags that describe the state of this microphone.
    *
    * @see microphone_state_flags
    */
   int flags;

   /**
    * Samples that will be sent to the core.  One producer (the capture
    * worker, or the core's own read on the frame-synchronous path) and
    * one consumer (retro_microphone_read), so a lock-free retro_spsc
    * ring; with the worker, capture_park covers only the waits, never
    * the flush - the read, up-channel and resample of a slice - which
    * the core's read used to queue behind.  retro_spsc rounds capacity
    * up to a power of two; outgoing_size is the size asked for and the
    * producer never fills past it.
    */
   retro_spsc_t outgoing_samples;
   size_t       outgoing_size;

   /* The frame-synchronous read gave up on the device; until it has
    * something again the core is answered without waiting on it. */
   bool stalled;
   bool         outgoing_init;

   /**
    * The requested microphone parameters,
    * taken from the core's open_mic call.
    */
   retro_microphone_params_t requested_params;

   /**
    * The parameters of the microphone as it was provided.
    */
   retro_microphone_params_t actual_params;

   /**
    * The parameters of the microphone after any resampling
    * or other changes.
    */
   retro_microphone_params_t effective_params;

   /**
    * Pointer to the configured resampler for microphones.
    * May be different than the audio driver's resampler.
    */
   const retro_resampler_t *resampler;

   /**
    * Pointer to the resampler-specific context.
    * Not shared with the audio driver's resampler.
    */
   void *resampler_data;

   /**
    * Deterministic integer counterpart of \c resampler_data, created only
    * when the device delivers int16. The libretro microphone interface is
    * int16-only, so when the device is int16 as well the whole flush can
    * stay in the integer domain and skip the s16->float->s16 round-trip.
    * NULL when the device delivers float, or when the selected resampler
    * has no integer implementation; the float path runs in that case.
    */
   void *resampler_data_int16;

   /** Process/free for \c resampler_data_int16. NULL when it is NULL. */
   void (*resampler_int16_process)(void *re,
         struct resampler_data_int16 *data);
   void (*resampler_int16_free)(void *re);

   /**
    * The ratio of the core-requested sample rate to the device's opened sample rate.
    * If this is (almost) equal to 1, then resampling will be skipped.
    */
   double orig_ratio;

#ifdef HAVE_THREADS
   /* Threaded capture. When the driver offers wait_readable() and the
    * Threaded Pipeline setting is on, a worker owns the blocking read,
    * the dual-mono up-channel and the resampler, and the core's
    * retro_microphone_read() becomes a ring read that never touches the
    * device. Without it, all three happen inside the core's call, on the
    * frame - which is what the threaded pipeline removed from the
    * playback path for the same reasons.
    *
    * There is exactly one microphone per driver state
    * (microphone_driver_state_t::microphone is a value, not a list), so
    * this is one worker, and the scratch buffers in that state which
    * microphone_driver_flush() uses belong to it while it runs. */
   sthread_t *capture_thread;
   /* Only for the two bounded waits: the worker's, when the ring is
    * full, and the core's, when it is short.  Neither the ring nor the
    * flush is under it (see outgoing_samples above), so there is no
    * lock here any more - the ring carries the data and this carries
    * only the parking.
    *
    * One object for both directions, though a notify releases every
    * waiter rather than one.  The two park conditions cannot hold at
    * once: the ring is AUDIO_CHUNK_SIZE_NONBLOCKING * AUDIO_MAX_RATIO
    * samples, the worker parks with room for less than one slice of
    * it, and the core parks holding less than the frame it was asked
    * for, which is at most a slice.  Both would need the ring nearly
    * full and nearly empty together.  samples/audio/mic_handshake
    * measures it rather than leaving it to the sum. */
   retro_eventcount_t capture_park;
   /* Read by the worker on every pass, cleared by the thread that tears
    * the microphone down. An atomic rather than a volatile bool: volatile
    * orders nothing between threads, which ThreadSanitizer reported here
    * as a race on exactly this field. */
   retro_atomic_int_t capture_running;
   /* Set while the device is started. The worker parks on capture_park
    * without it: a stopped driver's wait_readable() may return at once. */
   retro_atomic_int_t capture_enabled;
   /* The device's sample size, settled at open and never changed after.
    * The worker reads it instead of deriving it from ::flags every
    * pass: flags is a single word the main thread also writes - the
    * ENABLED bit through microphone_driver_set_mic_state(), the PENDING
    * bit at the end of open - and ThreadSanitizer reported the worker
    * reading it against those writes. Nothing here needs the live value,
    * only the format, which cannot change while the microphone is open. */
   unsigned worker_sample_size;
#endif
};

/**
 * Defines the implementation of a microphone driver.
 * All functions are mandatory unless otherwise noted.
 */
typedef struct microphone_driver
{
   /**
    * Initializes the microphone driver.
    * This function should not open any actual microphones;
    * instead, it should set up any prerequisites necessary
    * to create a microphone.
    *
    * After this function is called,
    * microphones can be opened with \c open_mic.
    *
    * @returns A handle to the microphone driver context,
    * or \c NULL if there was an error.
    *
    * @see microphone_driver_init_internal
    **/
   void *(*init)(void);


   /**
    * Frees the driver context.
    * There is no need to close the microphones in this function,
    * the microphone system will do that before calling this.
    * Does nothing if \c driver_context is \c NULL.
    *
    * @param driver_context Pointer to the microphone driver context.
    * Provide the pointer that was returned by \c ::init(),
    * \em not one of the handles returned by \c ::mic_open().
    *
    * @see microphone_driver_deinit
    */
   void (*free)(void *driver_context);

   /**
    * Read samples from the microphone into the provided buffer.
    *
    * Samples are provided in mono.
    * Since samples are in mono, a "frame" and a "sample" mean the same thing
    * in the context of microphone input.
    *
    * If \c ::mic_use_float returns \c true,
    * samples will be in 32-bit \c float format with a range of [-1.0, 1.0].
    * Otherwise, samples will be in signed 16-bit integer format.
    * Data will be in native byte order either way.
    *
    * All reads should block until all requested frames are provided.
    *
    * @param[in] driver_context Pointer to the driver context.
    * Will be the value that was returned by \c ::init().
    * @param[in] mic_context Pointer to the microphone context.
    * Will be a value that was returned by \c ::open_mic().
    * @param[out] buffer Pointer to the buffer in which the read samples should be stored.
    * @param buffer_size The available length of \c buffer in bytes,
    * \em not samples or frames.
    * @return The number of bytes that were successfully read,
    * or \c -1 if there was an error.
    *
    * @note Do not apply resampling or up-channeling;
    * the microphone frontend will do so.
    * @note Do not return silence if unable to read samples;
    * instead, return an error.
    * The frontend will provide silence to the core in
    * non-erroneous situations where microphone input is unsupported
    * (such as in fast-forward or rewind).
    *
    * @see microphone_driver_read
    */
   int (*read)(void *driver_context, void *mic_context, void *buffer, size_t buffer_size);

   /**
    * A human-readable name for this driver.
    * Shown to the user in the driver selection menu.
    */
   const char *ident;

   /**
    * Returns a list of all microphones (aka "capture devices")
    * that are currently available.
    * The user can select from these devices on the options menu.
    *
    * Optional, but must be implemented if \c device_list_free is implemented.
    * The list returned by this function must be freed with \c device_list_free.
    *
    * @param[in] driver_context Pointer to the driver context.
    * Will be the value that was returned by \c ::init().
    * @return Pointer to a list of available capture devices,
    * an empty list if no capture devices are available,
    * or \c NULL if there was an error.
    **/
   struct audio_device_list *(*device_list_new)(const void *driver_context);

   /**
    * Frees the microphone list that was returned by \c device_list_new.
    * Optional, but must be provided if \c device_list_new is implemented.
    * Will do nothing if any parameter is \c NULL.
    *
    * @param[in] driver_context Pointer to the driver context.
    * Will be the value that was returned by \c ::init.
    * @param[in] devices Pointer to the device list
    * that was returned by \c device_list_new.
    */
   void (*device_list_free)(const void *driver_context, struct audio_device_list *devices);

   /**
    * Initializes a microphone.
    * Cores that use microphone functionality will call this via
    * \c retro_microphone_interface_t::open_mic.
    *
    * The core may request a microphone before the driver is fully initialized,
    * but driver implementations do not need to concern themselves with that;
    * when the driver is ready, it will call this function.
    *
    * Opened microphones must \em not be activated,
    * i.e. \c mic_alive on a newly-opened microphone should return \c false.
    *
    * @param data Handle to the driver context
    * that was originally returned by \c init.
    * @param device A specific device name (or other options)
    * to create the microphone with.
    * Each microphone driver interprets this differently,
    * and some may ignore it.
    * @param rate The requested sampling rate of the new microphone in Hz.
    * @param latency The desired latency of the new microphone, in milliseconds.
    * @param new_rate Pointer to the actual sample frequency,
    * if the microphone couldn't be initialized with the value given by rate.
    * If NULL, then the value will not be reported to the caller;
    * this is not an error.
    * @return An opaque handle to the newly-initialized microphone
    * if it was successfully created,
    * or \c NULL if there was an error.
    * May be \c NULL if no microphone is available,
    * or if the maximum number of microphones has been created.
    * The returned handle should be provided to the \c microphone_context
    * parameter of all other microphone functions.
    *
    * @note Your driver should keep track of the mic context
    */
   void *(*open_mic)(void *driver_context, const char *device, unsigned rate,
                            unsigned latency, unsigned *new_rate);

   /**
    * Releases the resources used by a particular microphone
    * and stops its activity.
    * Will do nothing if either \p driver_context or \p microphone_context is \c NULL.
    *
    * @param driver_context Opaque handle to the audio driver context
    * that was used to create the provided microphone.
    * Implementations may use this to help in cleaning up the microphone,
    * but the driver context itself must \em not be released.
    * @param microphone_context Opaque handle to the microphone that will be freed.
    * Implementations should stop any recording activity before freeing resources.
    *
    * @post \p driver_context will still be valid,
    * while \p microphone_context will not.
    */
   void (*close_mic)(void *driver_context, void *microphone_context);

   /**
    * Returns the active state of the provided microphone.
    * This is the state of the device itself,
    * not the user's desired on/off state.
    *
    * @param[in] driver_context Pointer to the driver context.
    * Will be the value that was returned by \c ::init().
    * @param[in] mic_context Pointer to a particular microphone's context.
    * Will be a value that was returned by \c ::open_mic().
    * @return \c true if the provided microphone is active,
    * \c false if not or if there was an error.
    */
   bool (*mic_alive)(const void *driver_context, const void *mic_context);

   /**
    * Begins capture activity on the provided microphone, if necessary.
    *
    * @param[in] driver_context Pointer to the driver context.
    * Will be the value that was returned by \c ::init().
    * @param[in] mic_context Pointer to a particular microphone's context.
    * Will be a value that was returned by \c ::open_mic().
    * @return \c true if the microphone was successfully started
    * or if it was already running. \c false if there was an error.
    */
   bool (*start_mic)(void *driver_context, void *microphone_context);

   /**
    * Pauses capture activity on the provided microphone, if necessary.
    * This function must not deallocate the microphone.
    *
    * @param[in] driver_context Pointer to the driver context.
    * Will be the value that was returned by \c ::init().
    * @param[in] mic_context Pointer to a particular microphone's context.
    * Will be a value that was returned by \c ::open_mic().
    * @return \c true if the microphone was successfully paused
    * or if it was already stopped. \c false if there was an error.
    */
   bool (*stop_mic)(void *driver_context, void *microphone_context);

   /**
    * Queries whether this microphone captures floating-point samples,
    * as opposed to 16-bit integer samples.
    *
    * Optional; if not provided, then \c int16_t samples are assumed.
    *
    * @param[in] driver_context Pointer to the driver context.
    * Will be the value that was returned by \c ::init().
    * @param[in] mic_context Pointer to a particular microphone's context.
    * Will be a value that was returned by \c ::open_mic().
    * @return \c true if this microphone provides floating-point samples.
    */
   bool (*mic_use_float)(const void *driver_context, const void *microphone_context);

   /**
    * Optional. Sleeps until the microphone has at least \c len bytes to
    * give, then returns how many it has, as a read() of that size would
    * find. The counterpart of the playback driver's wait_writable().
    *
    * The sleep must be bounded: 0 means no samples are coming from this
    * call - the device is gone, the stream has failed, or nothing
    * arrived within the driver's bounded wait - and the caller skips the
    * pass and retries on a later wake, so a stalled microphone costs a
    * dropped slice rather than a parked worker thread.
    *
    * The threaded capture path calls this before each read, so the read
    * itself does not block and the frame never waits on the device.
    * Drivers without it cannot host the threaded capture and keep the
    * frame-synchronous path, where read() blocks the core's
    * retro_microphone_read() instead.
    *
    * @param driver_context The microphone driver's context.
    * @param mic_context The microphone's context.
    * @param len Bytes the caller intends to read. 0 asks what there is
    * without waiting for more.
    * @return Bytes available now, or 0 if none are coming from this call.
    */
   size_t (*wait_readable)(void *driver_context, void *mic_context, size_t len);

   /* Optional pair for the sole capture reader. Lend exactly len bytes
    * of naturally aligned, contiguous mono samples, or return NULL without
    * consuming anything. The samples must stay valid through conversion
    * or resampling until release_read consumes len bytes. No other read
    * or wait occurs during a loan. */
   const void *(*borrow_read)(void *mic_context, size_t len);
   void (*release_read)(void *mic_context, size_t len);
   /* read() queries the device or waits for a bounded interval and
    * accepts a short transfer directly into the caller's buffer. */
   bool bounded_device_read;
   /* Same lifetime as borrow_read. A successful loan may shorten *len
    * to the contiguous whole samples available in this device block. */
   const void *(*borrow_read_some)(void *mic_context, size_t *len);
   /* Optional, for a driver with neither borrow_read_some nor
    * wait_readable(0) to ask: discard what is queued, without waiting.
    * Called on the reading thread. */
   void (*drop_queued)(void *driver_context, void *mic_context);
} microphone_driver_t;

typedef struct microphone_driver_state
{
   /**
    * Shared staging storage allocated when needed and freed at deinit.
    * Integer and float views are mutually exclusive. Device input shares
    * the resampler output region, as described in mic_driver_allocate_frames().
    */
   float   *arena_float;

   /**
    * The buffer that receives samples from the microphone backend,
    * before they're processed.
    */
   void *input_frames;

   /**
    * The length of \c input_frames in bytes.
    */
   size_t input_frames_length;

   /**
    * The buffer that stores microphone samples
    * after they've been converted to floating-point format
    * and up-channeled to dual-mono.
    */
   float *dual_mono_frames;

   /**
    * Interleaved-stereo int16 counterparts of \c dual_mono_frames and
    * \c resampled_frames, used by the integer flush path. The int16
    * resamplers take interleaved stereo, so mono mic input is duplicated
    * into both channels and the left one is taken back out afterwards --
    * exactly what the float path does, without leaving the integer domain.
    */
   int16_t *dual_mono_frames_int16;
   size_t   dual_mono_frames_int16_length;
   int16_t *resampled_frames_int16;
   size_t   resampled_frames_int16_length;

   /**
    * The length of \c dual_mono_frames in bytes.
    */
   size_t dual_mono_frames_length;

   /**
    * The buffer that stores microphone samples
    * after they've been converted to float,
    * up-channeled to dual-mono,
    * and resampled.
    */
   float *resampled_frames;

   /**
    * The length of \c resampled_frames in bytes.
    */
   size_t resampled_frames_length;

   /**
    * The current microphone driver.
    * Will be a pointer to one of the elements of \c microphone_drivers.
    */
   const microphone_driver_t *driver;

   struct audio_device_list *devices_list;
   /* The driver whose device_list_new built devices_list, so its
    * device_list_free releases it, whatever driver is configured or
    * running when the list is next rebuilt. */
   const microphone_driver_t *devices_list_driver;

   /**
    * Opaque handle to the driver-specific context.
    */
   void *driver_context;

   /**
    * The handle to the created microphone, if any.
    * The libretro API is designed to expose multiple microphones,
    * but RetroArch only supports one at a time for now.
    * PRs welcome!
    */
   retro_microphone_t microphone;

   int flags;

   enum resampler_quality resampler_quality;

   char resampler_ident[64];

   /* Main thread: the microphone was stopped by audio_driver_set_away()
    * and is started again when the application comes back. */
   bool away_stopped;

   /* Main thread: a microphone the core has on and whose device is lost,
    * or would not open, is opened again at reopen_at. Tries that did not
    * last push the next one further away. */
   retro_time_t reopen_at;
   /* Any thread: the default capture device is another one now. */
   retro_atomic_int_t reopen_request;
   unsigned     reopen_tries;
} microphone_driver_state_t;

/**
 * Starts all enabled microphones,
 * and opens all pending microphones.
 * It is not an error to call this function
 * if the mic driver is already running.
 *
 * @return \c true if the configured driver was started
 * and pending microphones opened,
 * \c false if there was an error.
 */
bool microphone_driver_start(void);

/**
 * Stops all enabled microphones.
 * It is not an error to call this function
 * if the mic driver is already stopped,
 * or if there are no open microphones.
 *
 * Microphones will not receive any input
 * until \c microphone_driver_start is called again.
 *
 * @return \c true if the driver was stopped,
 * \c false if there was an error.
 */
bool microphone_driver_stop(void);

/**
 * Driver function for opening a microphone.
 * Provided to retro_microphone_interface::init_microphone().
 * @param[in] params Parameters for the newly-opened microphone
 * that the core requested.
 * May be \c NULL, in which case defaults will be selected.
 * @return Pointer to the newly-opened microphone,
 * or \c NULL if there was an error.
 */
retro_microphone_t *microphone_driver_open_mic(const retro_microphone_params_t *params);

/**
 * Driver function for closing an open microphone.
 * Does nothing if the provided microphone is \c NULL.
 * @param microphone Pointer to the microphone to close.
 * Will be a value that was returned by \c microphone_driver_open_mic.
 */
void microphone_driver_close_mic(retro_microphone_t *microphone);

/**
 * Enables or disables the microphone.
 *
 * @returns \c true if the microphone's active state was set,
 * \c false if there was an error.
 */
bool microphone_driver_set_mic_state(retro_microphone_t *microphone, bool state);

/**
 * Queries the active state of the microphone.
 * Inactive microphones return no audio,
 * and it is an error to read from them.
 *
 * @param microphone The microphone to query.
 * @return The active state of \c microphone.
 * \c true if the microphone is ready to accept input,
 * \c false if not.
 */
bool microphone_driver_get_mic_state(const retro_microphone_t *microphone);

/**
 * The microphone interface's version 2 \c get_mic_status: the state of
 * \c microphone, or with \c NULL of microphone support.
 *
 * @see retro_microphone_interface::get_mic_status
 */
enum retro_capture_status microphone_driver_get_mic_status(
      const retro_microphone_t *microphone);

/**
 * Reads a particular number of samples from a microphone
 * and stores it in a buffer.
 * This should be called by the core each frame if there's an active microphone.
 * Will block until the buffer is filled,
 * so don't ask for more than you'll use in a single frame.
 *
 * @param microphone The microphone from which samples will be read.
 * @param samples The buffer in which incoming samples will be stored.
 * @param num_samples The available size of the provided buffer,
 * in samples (\em not bytes).
 * @return The number of samples that were read, or -1 if there was an error.
 */
int microphone_driver_read(retro_microphone_t *microphone, int16_t* samples, size_t num_samples);

bool microphone_driver_get_effective_params(const retro_microphone_t *microphone, retro_microphone_params_t *params);

/**
 * A trivial backend with no functions and an identifier of "null".
 * Effectively disables mic support or serves as a stand-in
 * on platforms that lack mic backends.
 */
extern microphone_driver_t microphone_null;

/**
 * The ALSA-backed microphone driver.
 */
extern microphone_driver_t microphone_alsa;
extern microphone_driver_t microphone_pulse;
extern microphone_driver_t microphone_jack;
extern microphone_driver_t microphone_openal;
extern microphone_driver_t microphone_tinyalsa;
extern microphone_driver_t microphone_wavein;
extern microphone_driver_t microphone_oss;
extern microphone_driver_t microphone_audioio;
extern microphone_driver_t microphone_asio;
extern microphone_driver_t microphone_vita;
extern microphone_driver_t microphone_switch;
extern microphone_driver_t microphone_web;
extern microphone_driver_t microphone_opensl;
extern microphone_driver_t microphone_aaudio;

/**
 * The multithreaded ALSA-backed microphone driver.
 */

/**
 * The SDL-backed microphone driver.
 */
extern microphone_driver_t microphone_sdl;

/**
 * The SDL3-backed microphone driver.
 */
extern microphone_driver_t microphone_sdl3;

/**
 * The WASAPI-backed microphone driver.
 */
extern microphone_driver_t microphone_wasapi;

/**
 * The WDM-KS-backed microphone driver.
 */
extern microphone_driver_t microphone_wdmks;

/**
 * The PipeWire-backed microphone driver.
 */
extern microphone_driver_t microphone_pipewire;

/**
 * The CoreAudio-backed microphone driver.
 */
extern microphone_driver_t microphone_coreaudio;

/**
 * @return Pointer to the global microphone driver state.
 */
microphone_driver_state_t *microphone_state_get_ptr(void);

/**
 * All microphone drivers available for use in this build.
 * The contents of this array depend on the build configuration
 * and target platform.
 */
extern microphone_driver_t *microphone_drivers[];

bool microphone_driver_init_internal(void *settings_data);

bool microphone_driver_deinit(bool is_reset);

bool microphone_driver_find_driver(
      void *settings_data,
      const char *prefix,
      bool verbosity_enabled);

const char *microphone_driver_step_device(const char *current, bool next);
bool microphone_driver_get_devices_list(void **ptr);

/* Rebuilds the microphone device list from the configured driver:
 * through the running instance when that is the driver configured,
 * from the configured driver with no context otherwise - a driver the
 * user has picked in the menu, or one that failed to open. Called
 * after init whether or not it succeeded, and each time the Device
 * screen opens. */
void microphone_driver_refresh_devices_list(void);

#endif /* RETROARCH_MICROPHONE_DRIVER_H */
