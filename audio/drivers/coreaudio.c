/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2014 - Chris Moeller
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

/* One implementation for every Apple toolchain back to Xcode 3.1 on
 * Tiger and Leopard, PowerPC included, with nothing gated on the SDK.
 * The ring between the writer and the render callback is lock-free
 * on retro_atomic, which has a backend for each of those (C11,
 * clang/GCC builtins, or OSAtomic on the oldest); the resampler is an
 * AudioConverter, in AudioToolbox, which every one of those SDKs ships
 * and the Makefile links. The writer waits
 * between callbacks on a Mach semaphore, in the kernel since 10.0:
 * signal is lock-free and safe from the real-time render thread, and
 * the wait is timed. dispatch_semaphore, which needed a 10.7 SDK and
 * a second copy of the driver for the toolchains without it, is a
 * userspace counter over exactly this primitive; at one signal per
 * callback the counter saves nothing worth a gate. */
#include <AvailabilityMacros.h>
/* TargetConditionals defines every TARGET_OS_* macro to 0 or 1, so the
 * platform split is always #if TARGET_OS_IPHONE / #if !TARGET_OS_IPHONE
 * and never #ifdef, which on a macOS SDK sees the macro defined as 0
 * and takes the iOS branch. */
#include <TargetConditionals.h>
#include "../device_list.h"

#include <limits.h>
#include <stdlib.h>
#include <math.h>

#include <boolean.h>
#include <retro_inline.h>
#include <retro_atomic.h>

#if TARGET_OS_IPHONE
#include <AudioToolbox/AudioToolbox.h>
#else
#include <CoreAudio/CoreAudio.h>
#endif
#include <CoreAudio/CoreAudioTypes.h>
#include <AudioUnit/AudioUnit.h>
#include <AudioUnit/AUComponent.h>

#include <retro_endianness.h>
#include <string/stdstring.h>

#include "../audio_driver.h"
#include "../../verbosity.h"

#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/semaphore.h>
#include <mach/task.h>
#include <dlfcn.h>

/* RTLD_DEFAULT is not always visible here. Apple's dlfcn.h defines it
 * only when the full BSD namespace is - __DARWIN_C_FULL - and this
 * file is compiled through griffin as C, where the iOS and tvOS
 * targets do not get that, while every other dlsym(RTLD_DEFAULT, ...)
 * in the tree is in an Objective-C file that does. The value is
 * Apple's own, and this file builds nowhere else. */
#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void*)-2)
#endif

/* --- Runtime resolution of the component API ------------------------
 *
 * The output unit is opened through AudioComponentFindNext /
 * AudioComponentInstanceNew / AudioComponentInstanceDispose on 10.6
 * and later, and through the Component Manager's FindNextComponent /
 * OpenAComponent / CloseComponent before that. Which one a binary
 * uses was a compile-time choice on the build SDK, which baked the
 * build machine into what the binary could do. Both triples are
 * resolved once at runtime instead: the modern one if the process
 * has it, the old one otherwise, and no header from either side is
 * needed since the description structs share a layout of five 32-bit
 * words and every handle is a pointer. dlsym is in 10.4. */
typedef struct
{
   UInt32 type, subtype, manufacturer, flags, mask;
} ca_component_desc_t;

typedef void *(*ca_find_next_t)(void *after, const ca_component_desc_t *desc);
typedef OSStatus (*ca_open_t)(void *component, AudioUnit *unit);
typedef OSStatus (*ca_close_t)(AudioUnit unit);

static struct
{
   ca_find_next_t find_next;
   ca_open_t      open;
   ca_close_t     close;
   bool           resolved;
   bool           modern;
} ca_cm;

static bool ca_cm_resolve(void)
{
   if (ca_cm.resolved)
      return ca_cm.find_next != NULL;
   ca_cm.resolved  = true;
   ca_cm.find_next = (ca_find_next_t)dlsym(RTLD_DEFAULT, "AudioComponentFindNext");
   ca_cm.open      = (ca_open_t)dlsym(RTLD_DEFAULT, "AudioComponentInstanceNew");
   ca_cm.close     = (ca_close_t)dlsym(RTLD_DEFAULT, "AudioComponentInstanceDispose");
   ca_cm.modern    = ca_cm.find_next && ca_cm.open && ca_cm.close;
   if (!ca_cm.modern)
   {
      ca_cm.find_next = (ca_find_next_t)dlsym(RTLD_DEFAULT, "FindNextComponent");
      ca_cm.open      = (ca_open_t)dlsym(RTLD_DEFAULT, "OpenAComponent");
      ca_cm.close     = (ca_close_t)dlsym(RTLD_DEFAULT, "CloseComponent");
   }
   if (!(ca_cm.find_next && ca_cm.open && ca_cm.close))
   {
      ca_cm.find_next = NULL;
      return false;
   }
   return true;
}

#if !TARGET_OS_IPHONE
/* macOS only: the HAL's device and stream objects, the property
 * scopes and the hardware error code belong to the desktop CoreAudio
 * the phone platforms do not carry. iOS and tvOS drive the unit
 * directly and never ask an AudioObject for anything. */
/* Property reads, resolved the same way and for the same reason as
 * the Component Manager calls above.
 *
 * AudioObjectGetPropertyData() and its neighbours arrived in 10.5.
 * Before that the HAL had a call per kind of object -
 * AudioHardwareGetProperty() for the system, AudioDeviceGetProperty()
 * for a device, AudioStreamGetProperty() for a stream - which are
 * still there, deprecated, in every SDK since. So both sets exist in
 * the one binary and which is used is decided when the process
 * starts, not when it is built: a build on a current SDK still runs
 * on 10.4, and a build on a 10.4 SDK still uses the newer calls when
 * it finds them.
 *
 * The old calls take an element and an is-input flag where the new
 * ones take an address, so the scope becomes that flag; every read
 * here is on an output or a global scope but the microphone half
 * asks for input, and that is the only thing the mapping has to get
 * right.
 *
 * The names are looked up as strings, so neither set needs to be
 * declared by the SDK in hand - which is what lets a 10.4 SDK, where
 * AudioObjectGetPropertyData is not declared at all, still resolve it
 * at runtime on a newer system. */
typedef UInt32 ca_obj_id_t;

typedef struct
{
   UInt32 mSelector;
   UInt32 mScope;
   UInt32 mElement;
} ca_addr_t;

typedef OSStatus (*ca_obj_get_t)(ca_obj_id_t, const ca_addr_t*,
      UInt32, const void*, UInt32*, void*);
typedef OSStatus (*ca_obj_size_t)(ca_obj_id_t, const ca_addr_t*,
      UInt32, const void*, UInt32*);
typedef Boolean  (*ca_obj_has_t)(ca_obj_id_t, const ca_addr_t*);
/* The pre-10.5 calls, by object kind. */
typedef OSStatus (*ca_hw_get_t)(UInt32, UInt32*, void*);
typedef OSStatus (*ca_hw_info_t)(UInt32, UInt32*, Boolean*);
typedef OSStatus (*ca_dev_get_t)(ca_obj_id_t, UInt32, Boolean, UInt32, UInt32*, void*);
typedef OSStatus (*ca_dev_info_t)(ca_obj_id_t, UInt32, Boolean, UInt32, UInt32*, Boolean*);
typedef OSStatus (*ca_str_get_t)(ca_obj_id_t, UInt32, UInt32, UInt32*, void*);
typedef OSStatus (*ca_str_info_t)(ca_obj_id_t, UInt32, UInt32, UInt32*, Boolean*);
/* Property listeners, which also come in the two shapes: the newer
 * one is handed the object and the addresses that changed, the older
 * one only the selector. */
typedef OSStatus (*ca_obj_listener_t)(ca_obj_id_t, UInt32, const ca_addr_t*, void*);
typedef OSStatus (*ca_hw_listener_t)(UInt32, void*);
typedef OSStatus (*ca_obj_addlis_t)(ca_obj_id_t, const ca_addr_t*, ca_obj_listener_t, void*);
typedef OSStatus (*ca_obj_remlis_t)(ca_obj_id_t, const ca_addr_t*, ca_obj_listener_t, void*);
typedef OSStatus (*ca_hw_addlis_t)(UInt32, ca_hw_listener_t, void*);
typedef OSStatus (*ca_hw_remlis_t)(UInt32, ca_hw_listener_t);

static struct
{
   bool          resolved;
   ca_obj_get_t  obj_get;
   ca_obj_size_t obj_size;
   ca_obj_has_t  obj_has;
   ca_hw_get_t   hw_get;
   ca_hw_info_t  hw_info;
   ca_dev_get_t  dev_get;
   ca_dev_info_t dev_info;
   ca_str_get_t  str_get;
   ca_str_info_t str_info;
   ca_obj_addlis_t obj_addlis;
   ca_obj_remlis_t obj_remlis;
   ca_hw_addlis_t  hw_addlis;
   ca_hw_remlis_t  hw_remlis;
} ca_prop;

#define CA_SYSTEM_OBJECT 1u   /* kAudioObjectSystemObject */

static void ca_prop_resolve(void)
{
   if (ca_prop.resolved)
      return;
   ca_prop.resolved = true;
   ca_prop.obj_get  = (ca_obj_get_t) dlsym(RTLD_DEFAULT, "AudioObjectGetPropertyData");
   ca_prop.obj_size = (ca_obj_size_t)dlsym(RTLD_DEFAULT, "AudioObjectGetPropertyDataSize");
   ca_prop.obj_has  = (ca_obj_has_t) dlsym(RTLD_DEFAULT, "AudioObjectHasProperty");
   ca_prop.hw_get   = (ca_hw_get_t)  dlsym(RTLD_DEFAULT, "AudioHardwareGetProperty");
   ca_prop.hw_info  = (ca_hw_info_t) dlsym(RTLD_DEFAULT, "AudioHardwareGetPropertyInfo");
   ca_prop.dev_get  = (ca_dev_get_t) dlsym(RTLD_DEFAULT, "AudioDeviceGetProperty");
   ca_prop.dev_info = (ca_dev_info_t)dlsym(RTLD_DEFAULT, "AudioDeviceGetPropertyInfo");
   ca_prop.str_get  = (ca_str_get_t) dlsym(RTLD_DEFAULT, "AudioStreamGetProperty");
   ca_prop.str_info = (ca_str_info_t)dlsym(RTLD_DEFAULT, "AudioStreamGetPropertyInfo");
   ca_prop.obj_addlis = (ca_obj_addlis_t)dlsym(RTLD_DEFAULT, "AudioObjectAddPropertyListener");
   ca_prop.obj_remlis = (ca_obj_remlis_t)dlsym(RTLD_DEFAULT, "AudioObjectRemovePropertyListener");
   ca_prop.hw_addlis  = (ca_hw_addlis_t) dlsym(RTLD_DEFAULT, "AudioHardwareAddPropertyListener");
   ca_prop.hw_remlis  = (ca_hw_remlis_t) dlsym(RTLD_DEFAULT, "AudioHardwareRemovePropertyListener");
}

/* An input scope means the is-input flag the old calls take. */
static Boolean ca_scope_is_input(UInt32 scope)
{
   return scope == kAudioDevicePropertyScopeInput;
}

static OSStatus ca_prop_get(ca_obj_id_t id, const ca_addr_t *addr,
      UInt32 *size, void *data, bool is_stream)
{
   ca_prop_resolve();
   if (ca_prop.obj_get)
      return ca_prop.obj_get(id, addr, 0, NULL, size, data);
   if (id == CA_SYSTEM_OBJECT)
      return ca_prop.hw_get ? ca_prop.hw_get(addr->mSelector, size, data)
            : kAudioHardwareUnspecifiedError;
   if (is_stream)
      return ca_prop.str_get ? ca_prop.str_get(id, addr->mElement,
            addr->mSelector, size, data) : kAudioHardwareUnspecifiedError;
   return ca_prop.dev_get ? ca_prop.dev_get(id, addr->mElement,
         ca_scope_is_input(addr->mScope), addr->mSelector, size, data)
         : kAudioHardwareUnspecifiedError;
}

static OSStatus ca_prop_size(ca_obj_id_t id, const ca_addr_t *addr,
      UInt32 *size, bool is_stream)
{
   ca_prop_resolve();
   if (ca_prop.obj_size)
      return ca_prop.obj_size(id, addr, 0, NULL, size);
   if (id == CA_SYSTEM_OBJECT)
      return ca_prop.hw_info ? ca_prop.hw_info(addr->mSelector, size, NULL)
            : kAudioHardwareUnspecifiedError;
   if (is_stream)
      return ca_prop.str_info ? ca_prop.str_info(id, addr->mElement,
            addr->mSelector, size, NULL) : kAudioHardwareUnspecifiedError;
   return ca_prop.dev_info ? ca_prop.dev_info(id, addr->mElement,
         ca_scope_is_input(addr->mScope), addr->mSelector, size, NULL)
         : kAudioHardwareUnspecifiedError;
}

/* Whether the object carries the property at all. The old calls have
 * no such question, so asking for its size is the question. */
static bool ca_prop_has(ca_obj_id_t id, const ca_addr_t *addr, bool is_stream)
{
   UInt32 size = 0;
   ca_prop_resolve();
   if (ca_prop.obj_has)
      return ca_prop.obj_has(id, addr) != 0;
   return ca_prop_size(id, addr, &size, is_stream) == noErr && size > 0;
}

#endif /* !TARGET_OS_IPHONE */

/* The constants the AudioObject era brought with it, spelled here
 * rather than taken from the SDK. A 10.4 SDK declares none of them,
 * and they are enumerators rather than macros, so there is nothing to
 * test with #ifndef - the only way to name them on every SDK is to
 * name them ourselves. Their values are fixed by the ABI the HAL
 * speaks, which is what both sets of calls see. */
#define CA_OBJECT_UNKNOWN 0u                  /* kAudioObjectUnknown */
#define CA_SCOPE_GLOBAL   0x676C6F62u         /* 'glob', kAudioObjectPropertyScopeGlobal */
/* kAudioDevicePropertyUsesVariableBufferFrameSizes. Where a device
 * carries it, its value is the largest buffer the IOProc may be passed
 * and kAudioDevicePropertyBufferFrameSize is only the smallest. */
#define CA_PROP_VARIABLE_BUFFER_FRAMES 0x76626673u /* 'vbfs' */

/* kAudioObjectPropertyElementMaster was renamed ElementMain in 12.0;
 * both are 0, and the number is what the HAL sees. */
#define CA_ELEMENT_MAIN 0

/* AudioConverter lives in AudioToolbox, which the common includes above
 * pull in only on iOS; on macOS they pull in CoreAudio, which does not
 * declare it. */
#include <AudioToolbox/AudioToolbox.h>


#if !TARGET_OS_IPHONE && (defined(HAVE_RAC3) || defined(HAVE_COREAUDIO_AC3)) && MAC_OS_X_VERSION_MIN_REQUIRED >= 1050
#define CORE_AUDIO_HAS_DIGITAL 1
#include <unistd.h>
#include <formats/rac3.h>
#include <formats/iec61937.h>
typedef struct
{
   AudioStreamID stream;
   AudioDeviceIOProcID proc;
   AudioStreamBasicDescription original;
   UInt32 index;
   unsigned rate;
   bool hog, restore, mixing, listening;
   retro_atomic_int_t invalid;
   rac3_encoder_t *encoder;
   size_t frame_capacity;
   uint8_t *bursts;
   size_t capacity, partial, offset;
   uint8_t pause[IEC61937_PAUSE_BURST_BYTES];
   unsigned pause_offset;
   bool rendered_audio; /* Callback-owned. Initial carrier priming is expected. */
} coreaudio_digital_t;
#endif

typedef struct coreaudio
{
   /* What the writer waits on between render callbacks; see
    * coreaudio_signal() and coreaudio_wait(). */
#ifdef CORE_AUDIO_HAS_DIGITAL
   coreaudio_digital_t digital;
#endif
   semaphore_t sema;
   bool        sema_alive;
   /* Writers currently inside coreaudio_wait(); the callback signals
    * only while this is non-zero. */
   retro_atomic_int_t waiters;

   /* Lock-free ring buffer */
   float *buffer;
   size_t usable;             /* Allocated samples, in complete frames */
   size_t write_ptr;          /* Only touched by main thread */
   size_t read_ptr;           /* Only touched by audio callback */
   retro_atomic_size_t filled; /* Samples currently in buffer */
   /* Frames the device has asked the render callback for, since the
    * unit started. Written only by the callback, read by the frontend
    * through coreaudio_frames_consumed(). */
   retro_atomic_size_t consumed;
   /* Pulls the callback could not fill from the ring: one atomic add
    * on that path, read by the frontend's overlay, and by it once at
    * teardown for the log. Never logged from here. */
   retro_atomic_size_t underruns;
   /* The frontend's reinit latch, taken on the main thread at init:
    * the default-device listeners run on HAL threads, where reaching
    * for a frontend singleton is the thing the worker-read audit
    * exists to catch. wasapi captures the same pointer at
    * sthread_create. */
   retro_atomic_int_t *reinit_request;

   /* The largest number_frames the callback may be handed, as the
    * device and the unit describe themselves, and the largest it was
    * actually handed. The two are separate on purpose: the first is
    * what the ring is sized against before a note has played, the
    * second is what says at teardown whether that was right. A pull
    * larger than the ring can hold is a callback that plays what is
    * there and pads the rest with silence, every time - which is a
    * buzz at the pull rate over a signal that is mostly gaps. */
   size_t              max_pull_frames;
   /* The pull the unit is expected to make, on every platform: what the
    * ring needs before starting is worth. Zero until known, which makes
    * coreaudio_run() start on the first frame written. */
   size_t              period_pull;
   retro_atomic_size_t max_pull_observed;
   retro_atomic_size_t oversized_pulls;
   /* Render callbacks handed invalid output buffers. */
   retro_atomic_size_t format_errors;

   /* The worst a callback came up short by and how full the ring was
    * that time, in frames: the shortfall in the high 16 bits, the ring
    * in the low 16, each saturating at 0xFFFF. One word, so the two
    * always come from the same callback. Written by the render thread
    * and read once at teardown - never logged from there. A buzz is a
    * callback finding less than a period and padding the rest with
    * silence, so these two numbers say whether that is what is
    * happening and by how much, which "it buzzes" cannot. Out here rather than beside period_frames, which is the
    * HAL's and macOS-only: the callback and the teardown log read
    * these on every Apple platform, so declaring them under
    * !TARGET_OS_IPHONE left the iOS and tvOS builds referring to
    * members that were not there. */
   retro_atomic_int_t worst_short;

   /* The output unit: ComponentInstance or AudioComponentInstance,
    * both of which are this type on every SDK. */
   AudioUnit dev;

   /* AudioConverter for system sample-rate conversion */
#if !TARGET_OS_IPHONE
   /* Frames the HAL asks the render callback for at a time, as the
    * device actually settled it - or zero, where neither the unit nor
    * the device object would say. Never the value that was asked for:
    * that is the question, not the answer. */
   size_t            period_frames;
   /* Whether this output follows the system's default, which is only
    * so when the user named no device: a named one is not disturbed
    * by the default moving. */
   bool              follows_default;
   bool              listening_default;
   /* The device the unit is bound to, and where its clock stood when
    * the stream started. The HAL will give the device's own sample
    * position on request, which is what frames_consumed() is
    * specified to return - the callback counter beside it is a good
    * approximation, since a render callback is device-paced, but it
    * is still callbacks counted rather than the device asked. */
   AudioDeviceID     device_id;
   double            clock_base;      /* mSampleTime at the first read */
   bool              clock_based;
#endif
   /* The device clock, fitted from the timestamp the render callback
    * is handed. Every platform, not only the desktop: the timestamp
    * arrives on iOS and tvOS the same way, and mach_timebase_info is
    * there too - this is the one piece of clock work that does not
    * belong behind the HAL guard above.
    *
    * The callback already carries both halves of the answer and was
    * throwing them away. mSampleTime is where the device is; mHostTime
    * is when, in mach units; the slope of one against the other is the
    * rate the hardware is really running at. It costs a handful of
    * flops per period and no call of any kind.
    *
    * A fit over every callback, not two points: whatever noise sits on
    * the anchor is divided by the window and reads as drift, so half a
    * millisecond on it is fifty parts per million at ten seconds -
    * which is larger than what is being looked for. The sums are in
    * seconds and frames relative to the anchor, because a fit on raw
    * mach ticks loses its answer to cancellation.
    *
    * Touched only by the callback thread; the result is published as
    * one int, in ppm, which is a single aligned word and what the
    * overlay already speaks. Nothing here feeds rate control. */
   double            ct_ns_per_tick;
   double            ct_anchor_sample;
   uint64_t          ct_anchor_host;
   int               ct_have_anchor;
   double            ct_sx, ct_sy, ct_sxx, ct_sxy, ct_n;
   retro_atomic_int_t ct_ppm;        /* AUDIO_CLOCK_PPM_NONE until known */
   /* What the HAL says itself, where it fills it in: mRateScalar is
    * the device clock against nominal, already computed by someone
    * with better information than this fit has. Kept beside it rather
    * than instead of it, so the two can be compared on hardware. */
   retro_atomic_int_t ct_scalar_ppm; /* AUDIO_CLOCK_PPM_NONE until known */
   unsigned output_rate;  /* Hardware output rate */
   /* Starts the unit refused, and times it was found stopped by the
    * system while wanted. Writer thread only; logged at teardown. */
   unsigned start_failures;
   unsigned unit_revivals;
   /* The layout the output unit's input bus was set to, as the
    * frontend's mask, and its channel count: the unit routes each
    * position to the hardware's speaker of that position, or mixes
    * where it lacks one. The ring holds frames of this many floats. */
   uint32_t layout;
   unsigned channels;

   bool dev_alive;
   bool is_paused;
   bool nonblock;
   /* The output unit is not started when it is asked for, it is started
    * when there is something for it to play; see coreaudio_run(). want
    * is what start() and stop() set, running is what the unit is
    * actually doing. */
   bool want_running;
   bool unit_running;
} coreaudio_t;

static bool coreaudio_wait_init(coreaudio_t *dev)
{
   if (semaphore_create(mach_task_self(), &dev->sema,
            SYNC_POLICY_FIFO, 0) != KERN_SUCCESS)
      return false;
   dev->sema_alive = true;
   retro_atomic_int_init(&dev->waiters, 0);
   return true;
}

static void coreaudio_wait_free(coreaudio_t *dev)
{
   if (dev->sema_alive)
      semaphore_destroy(mach_task_self(), dev->sema);
}

/* Lock-free ring buffer operations */

static INLINE size_t rb_advance(size_t cursor, size_t count, size_t capacity)
{
   size_t next = cursor + count;
   return next >= capacity ? next - capacity : next;
}

static INLINE size_t rb_write_avail(coreaudio_t *dev)
{
   size_t filled = retro_atomic_load_acquire_size(&dev->filled);
   return (filled < dev->usable) ? dev->usable - filled : 0;
}

static void rb_write(coreaudio_t *dev, const float *data, size_t count)
{
   size_t first = dev->usable - dev->write_ptr;
   if (first > count)
      first = count;

   memcpy(dev->buffer + dev->write_ptr, data, first * sizeof(float));
   if (count > first)
      memcpy(dev->buffer, data + first, (count - first) * sizeof(float));

   dev->write_ptr = rb_advance(dev->write_ptr, count, dev->usable);
   retro_atomic_fetch_add_size(&dev->filled, count);
}

static void rb_read(coreaudio_t *dev, float *data, size_t count)
{
   size_t first = dev->usable - dev->read_ptr;
   if (first > count)
      first = count;

   memcpy(data, dev->buffer + dev->read_ptr, first * sizeof(float));
   if (count > first)
      memcpy(data + first, dev->buffer, (count - first) * sizeof(float));

   dev->read_ptr = rb_advance(dev->read_ptr, count, dev->usable);
   retro_atomic_fetch_sub_size(&dev->filled, count);
}

/* The wait between callbacks, on a Mach semaphore: semaphore_signal
 * takes no lock and is safe from the real-time render thread, and
 * semaphore_timedwait is the wait. The timeout is a ceiling for a
 * unit that has stopped rendering and will never signal; in play the
 * writer wakes when the callback frees space, after the kernel's wake
 * latency, which is the floor on Darwin - pthread_cond, dispatch and
 * os_unfair_lock's waiters all bottom out on this same wait.
 *
 * The waiter count is what dispatch_semaphore keeps in userspace and
 * what a bare Mach semaphore lacks: without it every callback signals
 * whether anyone waits or not, and the signals accumulate while the
 * writer is non-blocking - by one per callback, without bound - so
 * that the next real wait returns at once, again and again, until the
 * lap cap trips and the frontend drops audio it could have delivered.
 * The writer raises the count, then rechecks the ring: a callback that
 * ran before the raise saw no waiter and did not signal, and the
 * recheck sees the space it freed instead. A callback that ran after
 * the raise signals, and if the writer had already left, at most one
 * stale count remains, which the loop around this absorbs. Both sides
 * pair an acq_rel read-modify-write with an acquire load, which no
 * backend reorders. */
static void coreaudio_signal(coreaudio_t *dev)
{
   if (retro_atomic_load_acquire_int(&dev->waiters))
      semaphore_signal(dev->sema);
}

static void coreaudio_wait(coreaudio_t *dev, size_t want_samples, unsigned ms)
{
   retro_atomic_fetch_add_int(&dev->waiters, 1);
   if (rb_write_avail(dev) < want_samples)
   {
      mach_timespec_t ts;
      ts.tv_sec  = ms / 1000;
      ts.tv_nsec = (ms % 1000) * 1000000;
      semaphore_timedwait(dev->sema, ts);
   }
   retro_atomic_fetch_sub_int(&dev->waiters, 1);
}

/* The int16 fast path is gone. What it did - hand the core's int16
 * straight to an AudioConverter and let the system resample, saving
 * the frontend's resampler every frame - is still worth having, so
 * what was wrong with it is recorded here rather than lost with the
 * code.
 *
 * The driver is handed a rate adjustment on every write and has to
 * apply it. That path rebuilt the converter only when the adjustment
 * moved by more than half a percent, and the frontend's rate control
 * range is half a percent, so in ordinary use every correction fell
 * inside the dead zone and none was applied; the one that eventually
 * did not arrived as a step, converter destroyed and remade, filter
 * history lost. Lowering the threshold trades the dead zone for a
 * rebuild whenever the buffer moves, which is worse.
 *
 * What a second attempt needs first: a converter whose ratio can be
 * changed in place and keep its state, or a way for a driver to say it
 * cannot follow a rate adjustment so the frontend keeps its own
 * resampler - and then output compared against the sinc resampler's
 * sample for sample rather than assumed equivalent.
 *
 * One thing it should not do, since it reads plausibly and has been
 * suggested: set kAudioConverterPrimeMethod to
 * kConverterPrimeMethod_None to save latency. It does the opposite.
 * Normal, the default, primes with trailing input only and generates
 * no latency at the output; None assumes silence at both ends and puts
 * trailingFrames of through latency at the start of the output. None
 * exists for a source that cannot be read ahead of. A queue of the
 * core's audio is exactly a source that can be, so Normal is right
 * here for the reason it is the default. What is worth doing instead
 * is asking: kAudioConverterPrimeInfo reports leadingFrames and
 * trailingFrames for the converter as configured, so the read-ahead
 * can be measured rather than guessed at in either direction. */

#if !TARGET_OS_IPHONE
/* Defined with the other listeners, below the microphone half. */
static void coreaudio_listen_default_output(coreaudio_t *dev, bool on);
#endif

#ifdef CORE_AUDIO_HAS_DIGITAL
/* Exclusive AC-3 output through the macOS HAL. */
static bool ca_digital_get(AudioObjectID id, AudioObjectPropertySelector key,
      AudioObjectPropertyScope scope, void *value, UInt32 bytes)
{
   AudioObjectPropertyAddress addr = {key, scope, 0};
   UInt32 size = bytes;
   return AudioObjectGetPropertyData(id, &addr, 0, NULL, &size, value) == noErr
         && size == bytes;
}

static bool ca_digital_set(AudioObjectID id, AudioObjectPropertySelector key,
      const void *value, UInt32 bytes)
{
   AudioObjectPropertyAddress addr = {key, kAudioObjectPropertyScopeGlobal, 0};
   return AudioObjectSetPropertyData(id, &addr, 0, NULL, bytes, value) == noErr;
}

static void *ca_digital_array(AudioObjectID id, AudioObjectPropertySelector key,
      AudioObjectPropertyScope scope, UInt32 stride, UInt32 *count)
{
   AudioObjectPropertyAddress addr = {key, scope, 0};
   UInt32 size, actual;
   void *array;
   *count = 0;
   if (AudioObjectGetPropertyDataSize(id, &addr, 0, NULL, &size) || !size)
      return NULL;
   array = malloc(size);
   actual = size;
   if (!array || AudioObjectGetPropertyData(id, &addr, 0, NULL, &actual, array)
         || actual > size || actual % stride)
   {
      free(array);
      return NULL;
   }
   *count = actual / stride;
   return array;
}

static bool ca_digital_carrier(const AudioStreamBasicDescription *f, unsigned rate)
{
   return (f->mFormatID == kAudioFormat60958AC3 || f->mFormatID == 0x49414333u /* IAC3 */)
         && f->mChannelsPerFrame == 2 && f->mSampleRate == rate && !(f->mFormatFlags & kAudioFormatFlagIsBigEndian)
         && f->mFramesPerPacket && (uint64_t)f->mFramesPerPacket * 4 == f->mBytesPerPacket;
}

static bool ca_digital_select(coreaudio_t *dev, unsigned rate,
      AudioStreamBasicDescription *carrier)
{
   UInt32 streams, i;
   AudioStreamID *ids = ca_digital_array(dev->device_id, kAudioDevicePropertyStreams,
         kAudioDevicePropertyScopeOutput, sizeof(*ids), &streams);
   const unsigned rates[] = { rate, 48000, 44100, 32000 };
   unsigned best = (sizeof(rates) / sizeof(rates[0]));
   for (i = 0; i < streams; ++i)
   {
      UInt32 n, j;
      AudioStreamRangedDescription *formats = ca_digital_array(ids[i],
            kAudioStreamPropertyAvailablePhysicalFormats, kAudioObjectPropertyScopeGlobal,
            sizeof(*formats), &n);
      for (j = 0; j < n; ++j)
      {
         unsigned r;
         AudioStreamBasicDescription f = formats[j].mFormat;
         if (f.mFormatID == kAudioFormatLinearPCM && f.mChannelsPerFrame >= dev->channels)
         {
            free(formats);
            free(ids);
            return false;
         }
         for (r = 0; r < best; r++)
         {
            if (formats[j].mSampleRateRange.mMinimum > rates[r] ||
                  formats[j].mSampleRateRange.mMaximum < rates[r])
               continue;
            f.mSampleRate = rates[r];
            if (ca_digital_carrier(&f, rates[r]))
            {
               *carrier = f;
               dev->digital.stream = ids[i];
               dev->digital.index = i;
               best = r;
               break;
            }
         }
      }
      free(formats);
   }
   free(ids);
   return best < (sizeof(rates) / sizeof(rates[0]));
}

static OSStatus ca_digital_changed(AudioObjectID id, UInt32 count,
      const AudioObjectPropertyAddress *addresses, void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   AudioStreamBasicDescription current;
   (void)count; (void)addresses;
   if (ca_digital_get(id, kAudioStreamPropertyVirtualFormat,
            kAudioObjectPropertyScopeGlobal, &current, sizeof(current))
         && ca_digital_carrier(&current, dev->digital.rate))
      return noErr;
   retro_atomic_store_release_int(&dev->digital.invalid, 1);
   if (dev->reinit_request)
      retro_atomic_store_release_int(dev->reinit_request, 1);
   return noErr;
}

static OSStatus ca_digital_render(AudioDeviceID id, const AudioTimeStamp *now,
      const AudioBufferList *in, const AudioTimeStamp *input_time,
      AudioBufferList *out, const AudioTimeStamp *output_time, void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   size_t block = 1536 * dev->channels;
   size_t room, at = 0;
   bool underrun = false;
   uint8_t *dst;
   (void)id; (void)now; (void)in; (void)input_time; (void)output_time;
   if (!out || dev->digital.index >= out->mNumberBuffers)
   {
      retro_atomic_fetch_add_size(&dev->format_errors, 1);
      return noErr;
   }
   dst = (uint8_t*)out->mBuffers[dev->digital.index].mData;
   room = out->mBuffers[dev->digital.index].mDataByteSize;
   if (!room)
      return noErr;
   if (!dst || room % 4)
   {
      /* A carrier frame is four bytes. Silence the supplied storage and
       * leave the queued burst at its current frame boundary. */
      if (dst)
         memset(dst, 0, room);
      retro_atomic_fetch_add_size(&dev->format_errors, 1);
      return noErr;
   }
   if (retro_atomic_load_acquire_int(&dev->digital.invalid))
   {
      memset(dst, 0, room);
      return noErr;
   }
   while (at < room)
   {
      size_t filled = retro_atomic_load_acquire_size(&dev->filled);
      size_t contiguous = dev->digital.capacity - dev->read_ptr;
      size_t take, completed;
      if (filled < block || dev->digital.pause_offset)
      {
         /* Complete a split pause burst before starting queued audio. */
         take = IEC61937_PAUSE_BURST_BYTES - dev->digital.pause_offset;
         if (take > room - at)
            take = room - at;
         memcpy(dst + at, dev->digital.pause + dev->digital.pause_offset, take);
         dev->digital.pause_offset = (unsigned)((dev->digital.pause_offset + take)
               % IEC61937_PAUSE_BURST_BYTES);
         at += take;
         if (filled < block)
         {
            underrun = dev->digital.rendered_audio;
            continue;
         }
         if (at == room)
            break;
         /* Only this callback consumes queued audio. The complete blocks
          * observed before finishing the pause are still available. */
      }
      /* Adjacent published bursts share one span up to the ring wrap.
       * Keep the partially consumed slot reserved until its last byte. */
      take = (filled / block) * IEC61937_AC3_BURST_BYTES;
      if (take > contiguous)
         take = contiguous;
      take -= dev->digital.offset;
      if (take > room - at)
         take = room - at;
      memcpy(dst + at, dev->digital.bursts + dev->read_ptr + dev->digital.offset, take);
      at += take;
      dev->digital.rendered_audio = true;
      dev->digital.offset += take;
      completed = dev->digital.offset / IEC61937_AC3_BURST_BYTES;
      if (completed)
      {
         size_t released = completed * IEC61937_AC3_BURST_BYTES;
         dev->digital.offset -= released;
         dev->read_ptr = rb_advance(dev->read_ptr, released, dev->digital.capacity);
         retro_atomic_fetch_sub_size(&dev->filled, completed * block);
         coreaudio_signal(dev);
      }
   }
   if (underrun)
      retro_atomic_fetch_add_size(&dev->underruns, 1);
   retro_atomic_fetch_add_size(&dev->consumed, room / 4);
   return noErr;
}

static bool ca_digital_wait_format(AudioStreamID stream, const AudioStreamBasicDescription *want)
{
   unsigned i;
   for (i = 0; i < 50; i++)
   {
      AudioStreamBasicDescription got;
      if (ca_digital_get(stream, kAudioStreamPropertyPhysicalFormat,
               kAudioObjectPropertyScopeGlobal, &got, sizeof(got))
            && got.mFormatID == want->mFormatID && got.mSampleRate == want->mSampleRate
            && got.mChannelsPerFrame == want->mChannelsPerFrame
            && got.mFormatFlags == want->mFormatFlags
            && got.mBytesPerPacket == want->mBytesPerPacket
            && got.mFramesPerPacket == want->mFramesPerPacket
            && got.mBytesPerFrame == want->mBytesPerFrame
            && got.mBitsPerChannel == want->mBitsPerChannel)
         return true;
      usleep(10000);
   }
   return false;
}

static void ca_digital_close(coreaudio_t *dev)
{
   pid_t owner = -1;
   if (dev->digital.proc)
   {
      AudioDeviceStop(dev->device_id, dev->digital.proc);
      AudioDeviceDestroyIOProcID(dev->device_id, dev->digital.proc);
   }
   if (dev->digital.listening)
   {
      AudioObjectPropertyAddress addr = { kAudioStreamPropertyVirtualFormat,
            kAudioObjectPropertyScopeGlobal, 0 };
      AudioObjectRemovePropertyListener(dev->digital.stream, &addr, ca_digital_changed, dev);
   }
   if (dev->digital.restore &&
         (!ca_digital_set(dev->digital.stream, kAudioStreamPropertyPhysicalFormat,
               &dev->digital.original, sizeof(dev->digital.original)) ||
          !ca_digital_wait_format(dev->digital.stream, &dev->digital.original)))
      RARCH_WARN("[CoreAudio] Could not restore the output stream format.\n");
   if (dev->digital.mixing)
   {
      UInt32 enabled = 1;
      ca_digital_set(dev->device_id, kAudioDevicePropertySupportsMixing, &enabled, sizeof(enabled));
   }
   if (dev->digital.hog)
      ca_digital_set(dev->device_id, kAudioDevicePropertyHogMode, &owner, sizeof(owner));
   rac3_encoder_free(dev->digital.encoder);
   memset(&dev->digital, 0, sizeof(dev->digital));
}

static bool ca_digital_open(coreaudio_t *dev, unsigned rate, unsigned latency)
{
   AudioStreamBasicDescription carrier, client;
   pid_t owner, self = getpid();
   UInt32 size = sizeof(dev->device_id);
   uint32_t layout = dev->channels > 6 ? AUDIO_LAYOUT_5POINT1 : dev->layout;
   /* RAC3 names its only surround pair SL/SR. The back-pair frontend
    * layouts carry those samples in the same two interleaved slots. */
   uint32_t enc_layout = layout;
   unsigned channels = audio_layout_channels(layout);
   size_t pcm_bytes;
   uint64_t slots;
   if (layout == AUDIO_LAYOUT_5POINT1 || layout == AUDIO_LAYOUT_QUAD)
      enc_layout = (layout & ~(AUDIO_SPEAKER_BACK_LEFT | AUDIO_SPEAKER_BACK_RIGHT))
            | AUDIO_SPEAKER_SIDE_LEFT | AUDIO_SPEAKER_SIDE_RIGHT;
   if (dev->channels <= 2 || !channels
         || AudioUnitGetProperty(dev->dev, kAudioOutputUnitProperty_CurrentDevice,
               kAudioUnitScope_Global, 0, &dev->device_id, &size)
         || !ca_digital_select(dev, rate, &carrier))
      return false;
   dev->digital.rate = rate = (unsigned)carrier.mSampleRate;
   slots = ((uint64_t)latency * rate + 1535999) / 1536000;
   if (slots < 2)
      slots = 2;
   if (slots > SIZE_MAX / (1536 * channels * sizeof(float)))
      return false;
   if (!ca_digital_get(dev->device_id, kAudioDevicePropertyHogMode,
            kAudioObjectPropertyScopeGlobal, &owner, sizeof(owner)) || owner != -1
         || !ca_digital_set(dev->device_id, kAudioDevicePropertyHogMode, &self, sizeof(self)))
      return false;
   dev->digital.hog = true;
   if (!ca_digital_get(dev->device_id, kAudioDevicePropertyHogMode,
            kAudioObjectPropertyScopeGlobal, &owner, sizeof(owner)))
      goto error;
   if (owner != self)
   {
      dev->digital.hog = false;
      goto error;
   }
   {
      UInt32 mixing, disabled = 0;
      if (ca_digital_get(dev->device_id, kAudioDevicePropertySupportsMixing,
               kAudioObjectPropertyScopeGlobal, &mixing, sizeof(mixing)) && mixing)
      {
         if (!ca_digital_set(dev->device_id, kAudioDevicePropertySupportsMixing,
                  &disabled, sizeof(disabled)))
            goto error;
         dev->digital.mixing = true;
      }
   }
   if (!ca_digital_get(dev->digital.stream, kAudioStreamPropertyPhysicalFormat,
            kAudioObjectPropertyScopeGlobal, &dev->digital.original, sizeof(carrier)))
      goto error;
   if (!ca_digital_carrier(&dev->digital.original, rate))
   {
      if (!ca_digital_set(dev->digital.stream, kAudioStreamPropertyPhysicalFormat,
               &carrier, sizeof(carrier)))
         goto error;
      /* An accepted set can take effect even if its readback times out. */
      dev->digital.restore = true;
      if (!ca_digital_wait_format(dev->digital.stream, &carrier))
         goto error;
   }
   {
      AudioObjectPropertyAddress addr = { kAudioStreamPropertyVirtualFormat,
            kAudioObjectPropertyScopeGlobal, 0 };
      retro_atomic_int_init(&dev->digital.invalid, 0);
      if (AudioObjectAddPropertyListener(dev->digital.stream, &addr, ca_digital_changed, dev))
         goto error;
      dev->digital.listening = true;
   }
   if (!ca_digital_get(dev->digital.stream, kAudioStreamPropertyVirtualFormat,
               kAudioObjectPropertyScopeGlobal, &client, sizeof(client))
         || !ca_digital_carrier(&client, rate))
      goto error;
   iec61937_pause_burst(IEC61937_PAUSE_BURST_BYTES / 4, dev->digital.pause,
         sizeof(dev->digital.pause));
   dev->digital.capacity = (size_t)slots * IEC61937_AC3_BURST_BYTES;
   dev->digital.encoder = rac3_encoder_new(rate, enc_layout, channels >= 5 ? 640 : 448);
   if (!dev->digital.encoder)
      goto error;
   dev->digital.frame_capacity = rac3_encoder_frame_bytes(dev->digital.encoder);
   pcm_bytes = 1536 * channels * sizeof(float);
   /* One allocation owns the PCM staging block, queued bursts and encoder
    * output, in that order. The wrapper swaps words into the queue. */
   if (dev->digital.capacity > SIZE_MAX - pcm_bytes - dev->digital.frame_capacity)
      goto error;
   dev->buffer = (float*)malloc(pcm_bytes + dev->digital.capacity + dev->digital.frame_capacity);
   if (!dev->buffer)
      goto error;
   dev->digital.bursts = (uint8_t*)dev->buffer + pcm_bytes;
   if (AudioDeviceCreateIOProcID(dev->device_id, ca_digital_render, dev, &dev->digital.proc))
      goto error;
   dev->channels = channels;
   dev->layout = layout;
   dev->usable = (size_t)slots * 1536 * channels;
   dev->period_pull = 1536;
   return true;
error:
   ca_digital_close(dev);
   free(dev->buffer);
   dev->buffer = NULL;
   return false;
}

/* Source and queue accounting are in frontend float samples. Only complete
 * bursts become readable; the callback releases a slot after its final byte. */
static bool ca_digital_commit(coreaudio_t *dev, const float *src, size_t count)
{
   size_t block = 1536 * dev->channels;
   size_t used = dev->digital.partial;
   if (used || count != block || (uintptr_t)src % sizeof(float))
   {
      if (src != dev->buffer + used)
         memcpy(dev->buffer + used, src, count * sizeof(float));
      src = dev->buffer;
   }
   if (used + count == block)
   {
      uint8_t *frame = dev->digital.bursts + dev->digital.capacity;
      size_t bytes = rac3_encode_frame(dev->digital.encoder, src, frame,
            dev->digital.frame_capacity);
      if (!bytes || !iec61937_wrap_ac3(frame, bytes, 0,
               dev->digital.bursts + dev->write_ptr, IEC61937_AC3_BURST_BYTES))
         return false;
      dev->write_ptr = rb_advance(dev->write_ptr, IEC61937_AC3_BURST_BYTES,
            dev->digital.capacity);
      dev->digital.partial = 0;
   }
   else
      dev->digital.partial += count;
   retro_atomic_fetch_add_size(&dev->filled, count);
   return true;
}
#endif

static void coreaudio_free(void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   size_t       n;
   int          clk_ppm;
   unsigned     worst;

   if (!dev)
      return;

   /* How the callback fared, said once, here. The frontend already
    * reports the underrun count; what this adds is the size of the
    * shortfall against the ring and the period, which is what says
    * whether a buzz is the ring being too small for the device's
    * period rather than the source being late. */
   worst = (unsigned)retro_atomic_load_acquire_int(&dev->worst_short);
   if ((n = retro_atomic_load_acquire_size(&dev->underruns)))
      RARCH_LOG("[CoreAudio] The callback came up short %u time%s; at worst it wanted %u samples more than the %u it found, against a %u-sample ring and a %u-frame device period.\n",
            (unsigned)n, n == 1 ? "" : "s",
            (worst >> 16) * dev->channels,
            (worst & 0xFFFFu) * dev->channels,
            (unsigned)dev->usable,
#if !TARGET_OS_IPHONE
            (unsigned)dev->period_frames
#else
            0u
#endif
            );

   /* The device clock, as the render callback's own timestamps had it,
    * against the rate this driver asked for - and beside it what the
    * HAL said itself, where it filled mRateScalar in. Logged, not
    * acted on: until these have been read off real hardware they are
    * measurements, and a clock estimate that is wrong is worse than
    * one that is absent. Where both appear they should agree, and a
    * disagreement is the interesting result. */
   clk_ppm = retro_atomic_load_acquire_int(&dev->ct_ppm);
   if (clk_ppm != AUDIO_CLOCK_PPM_NONE)
      RARCH_LOG("[CoreAudio] Device clock, fitted from the callback's"
            " timestamps: %+d ppm against %u Hz.\n",
            clk_ppm, dev->output_rate);
   else
      RARCH_LOG("[CoreAudio] Device clock: not enough usable timestamps"
            " to fit one.\n");
   clk_ppm = retro_atomic_load_acquire_int(&dev->ct_scalar_ppm);
   if (clk_ppm != AUDIO_CLOCK_PPM_NONE)
      RARCH_LOG("[CoreAudio] Device clock, as the HAL reports it"
            " (mRateScalar): %+d ppm.\n", clk_ppm);

   /* What the device was said to be able to ask for, and what it did
    * ask for. Said whether or not anything went wrong, because the
    * case worth catching is the one where they disagree and the ring
    * happened to be large enough anyway. */
   RARCH_LOG("[CoreAudio] Pulls: %u frames the largest the device declared, %u the largest it made, %u over the declared maximum.\n",
         (unsigned)dev->max_pull_frames,
         (unsigned)retro_atomic_load_acquire_size(&dev->max_pull_observed),
         (unsigned)retro_atomic_load_acquire_size(&dev->oversized_pulls));

   if ((n = retro_atomic_load_acquire_size(&dev->format_errors)))
      RARCH_WARN("[CoreAudio] %u render callback%s had invalid output buffers.\n",
            (unsigned)n, n == 1 ? "" : "s");
   if (dev->start_failures || dev->unit_revivals)
      RARCH_WARN("[CoreAudio] The output unit refused %u start%s and was found stopped by the system %u time%s.\n",
            dev->start_failures, dev->start_failures == 1 ? "" : "s",
            dev->unit_revivals, dev->unit_revivals == 1 ? "" : "s");

#if !TARGET_OS_IPHONE
   /* Before anything else: the HAL calls the listener on a thread of
    * its own, and it is handed this pointer. */
   coreaudio_listen_default_output(dev, false);
#endif

#ifdef CORE_AUDIO_HAS_DIGITAL
   if (dev->digital.encoder)
      ca_digital_close(dev);
#endif
   if (dev->dev_alive)
   {
      AudioOutputUnitStop(dev->dev);
      ca_cm.close(dev->dev);
   }


   if (dev->buffer)
      free(dev->buffer);

   coreaudio_wait_free(dev);

   free(dev);
}

static OSStatus coreaudio_audio_write_cb(void *userdata,
      AudioUnitRenderActionFlags *action_flags,
      const AudioTimeStamp *time_stamp, UInt32 bus_number,
      UInt32 number_frames, AudioBufferList *io_data)
{
   size_t avail;
   float *outbuf;
   uint64_t requested_samples;
   size_t output_frames = number_frames;
   size_t samples_needed;
   size_t have_bytes;
   coreaudio_t *dev = (coreaudio_t*)userdata;

   (void)bus_number;

   /* The device clock, before the period is filled, so the reading is
    * not charged for the work below it. Measured and logged only -
    * see the note on the fields. */
   if (dev && time_stamp)
   {
      UInt32 f = time_stamp->mFlags;

      if (     (f & kAudioTimeStampRateScalarValid)
            && time_stamp->mRateScalar > 0.9
            && time_stamp->mRateScalar < 1.1)
      {
         retro_atomic_store_release_int(&dev->ct_scalar_ppm,
               (int)((time_stamp->mRateScalar - 1.0) * 1000000.0));
      }

      if (     (f & kAudioTimeStampSampleTimeValid)
            && (f & kAudioTimeStampHostTimeValid)
            && dev->ct_ns_per_tick > 0.0)
      {
         double   sample = time_stamp->mSampleTime;
         uint64_t host   = time_stamp->mHostTime;

         if (!dev->ct_have_anchor)
         {
            dev->ct_anchor_sample = sample;
            dev->ct_anchor_host   = host;
            dev->ct_have_anchor   = 1;
            dev->ct_sx = dev->ct_sy = dev->ct_sxx = dev->ct_sxy = 0.0;
            dev->ct_n  = 0.0;
         }
         /* Both forward, or the fit starts again: a device that is
          * restarted resets its sample time, and a window across that
          * is not a measurement of anything. */
         else if (host > dev->ct_anchor_host && sample >= dev->ct_anchor_sample)
         {
            double x = (double)(host - dev->ct_anchor_host)
               * dev->ct_ns_per_tick / 1000000000.0;
            double y = sample - dev->ct_anchor_sample;
            double d;

            dev->ct_sx  += x;
            dev->ct_sy  += y;
            dev->ct_sxx += x * x;
            dev->ct_sxy += x * y;
            dev->ct_n   += 1.0;

            d = dev->ct_n * dev->ct_sxx - dev->ct_sx * dev->ct_sx;
            if (x >= 1.0 && d > 0.0 && dev->output_rate)
            {
               double measured = (dev->ct_n * dev->ct_sxy
                     - dev->ct_sx * dev->ct_sy) / d;
               double ppm      = (measured / (double)dev->output_rate - 1.0)
                  * 1000000.0;

               if (ppm > -100000.0 && ppm < 100000.0)
               {
                  retro_atomic_store_release_int(&dev->ct_ppm, (int)ppm);
               }
            }
         }
         else
         {
            dev->ct_anchor_sample = sample;
            dev->ct_anchor_host   = host;
            dev->ct_sx = dev->ct_sy = dev->ct_sxx = dev->ct_sxy = 0.0;
            dev->ct_n  = 0.0;
         }
      }
   }

   /* A render period elapses even when the supplied buffers are short
    * or the ring underruns. Track device time in native frame units. */
   retro_atomic_fetch_add_size(&dev->consumed, number_frames);

   if (!io_data || io_data->mNumberBuffers < 1)
      return noErr;

   /* What the device actually asks for, recorded whatever happens
    * below: two atomic operations on the render thread, and the only
    * measurement that can contradict what init() worked out the
    * largest pull would be. Nothing is logged from here. */
   if ((size_t)number_frames
         > retro_atomic_load_acquire_size(&dev->max_pull_observed))
      retro_atomic_store_release_size(&dev->max_pull_observed,
            (size_t)number_frames);
   if (     dev->max_pull_frames
         && (size_t)number_frames > dev->max_pull_frames)
      retro_atomic_fetch_add_size(&dev->oversized_pulls, 1);

   /* Not the interleaved storage the stream format asked for.
    * Returning noErr with the buffers untouched hands the device
    * whatever happened to be in them; silence all of them and count
    * it, so a topology this driver does not handle is audibly and
    * countably nothing rather than undefined. */
   if (io_data->mNumberBuffers != 1 || !io_data->mBuffers[0].mData)
   {
      UInt32 b;
      for (b = 0; b < io_data->mNumberBuffers; b++)
         if (io_data->mBuffers[b].mData)
            memset(io_data->mBuffers[b].mData, 0,
                  io_data->mBuffers[b].mDataByteSize);
      if (action_flags)
         *action_flags |= kAudioUnitRenderAction_OutputIsSilence;
      retro_atomic_fetch_add_size(&dev->format_errors, 1);
      return noErr;
   }

   outbuf        = (float *)io_data->mBuffers[0].mData;
   /* What the unit asked for, which is what number_frames is: frames
    * of every channel. The byte capacity of the buffer was being used
    * to infer it, which happens to agree for the interleaved format
    * this driver sets up and is a different question - a buffer is
    * allowed to be larger than the request. */
   requested_samples = (uint64_t)number_frames * dev->channels;
   have_bytes        = io_data->mBuffers[0].mDataByteSize;
   if (requested_samples > have_bytes / sizeof(float))
   {
      output_frames = have_bytes / sizeof(float) / dev->channels;
      samples_needed = output_frames * dev->channels;
      /* Never consume a partial frame or leave its bytes uninitialized. */
      memset((uint8_t*)outbuf + samples_needed * sizeof(float), 0,
            have_bytes - samples_needed * sizeof(float));
      if (!samples_needed && action_flags)
         *action_flags |= kAudioUnitRenderAction_OutputIsSilence;
      retro_atomic_fetch_add_size(&dev->format_errors, 1);
   }
   else
      samples_needed = (size_t)requested_samples;
   if (!samples_needed)
      return noErr;

   avail = retro_atomic_load_acquire_size(&dev->filled);

   if (avail < samples_needed)
   {
      size_t have = avail / dev->channels;
      size_t shortfall = output_frames - have;

      /* Consume complete frames and silence the missing tail. Mark the
       * entire buffer silent only if it contains no queued audio. */
      avail = have * dev->channels;
      memset(outbuf + avail, 0, (samples_needed - avail) * sizeof(float));
      if (!avail && action_flags)
         *action_flags |= kAudioUnitRenderAction_OutputIsSilence;
      retro_atomic_fetch_add_size(&dev->underruns, 1);
      if (shortfall > 0xFFFF)
         shortfall = 0xFFFF;
      if (have > 0xFFFF)
         have = 0xFFFF;
      if (shortfall > ((unsigned)retro_atomic_load_acquire_int(
                  &dev->worst_short) >> 16))
         retro_atomic_store_release_int(&dev->worst_short,
               (int)((shortfall << 16) | have));
   }
   else
      avail = samples_needed;

   if (avail)
   {
      rb_read(dev, outbuf, avail);
      coreaudio_signal(dev);
   }

   return noErr;
}

#if !TARGET_OS_IPHONE
/* The HAL's output devices. kAudioHardwarePropertyDevices answers on
 * the output scope from 10.6 and only on the global scope before;
 * asked at runtime rather than decided by the build SDK. Returns a
 * malloc'd array the caller frees, or NULL. */
static AudioDeviceID *coreaudio_hal_devices(UInt32 *count)
{
   ca_addr_t propaddr;
   AudioDeviceID *devices = NULL;
   UInt32 size            = 0;

   propaddr.mSelector = kAudioHardwarePropertyDevices;
   propaddr.mScope    = kAudioDevicePropertyScopeOutput;
   propaddr.mElement  = CA_ELEMENT_MAIN;
   if (!ca_prop_has(CA_SYSTEM_OBJECT, &propaddr, false))
      propaddr.mScope = CA_SCOPE_GLOBAL;

   if (ca_prop_size(CA_SYSTEM_OBJECT, &propaddr, &size, false) != noErr || !size)
      return NULL;
   if (!(devices = (AudioDeviceID*)malloc(size)))
      return NULL;
   if (ca_prop_get(CA_SYSTEM_OBJECT, &propaddr, &size, devices, false) != noErr)
   {
      free(devices);
      return NULL;
   }
   *count = size / sizeof(AudioDeviceID);
   return devices;
}

static bool coreaudio_hal_device_name(AudioDeviceID id, char *s, size_t len)
{
   ca_addr_t propaddr;
   UInt32 size        = (UInt32)len;
   propaddr.mSelector = kAudioDevicePropertyDeviceName;
   propaddr.mScope    = kAudioDevicePropertyScopeOutput;
   propaddr.mElement  = CA_ELEMENT_MAIN;
   s[0]               = 0;
   return ca_prop_get(id, &propaddr, &size, s, false) == noErr
         && s[0];
}

/* A CFString property of a device, as UTF-8. The microphone half has
 * the same reader, behind HAVE_MICROPHONE, so this one stands on its
 * own rather than reaching across that guard. */
static bool coreaudio_hal_device_string(AudioDeviceID id,
      UInt32 selector, char *s, size_t len)
{
   ca_addr_t prop;
   CFStringRef cf = NULL;
   UInt32 size    = sizeof(cf);
   bool ok;
   prop.mSelector = selector;
   prop.mScope    = CA_SCOPE_GLOBAL;
   prop.mElement  = CA_ELEMENT_MAIN;
   s[0]           = 0;
   if (ca_prop_get(id, &prop, &size, &cf, false) != noErr || !cf)
      return false;
   ok = CFStringGetCString(cf, s, (CFIndex)len, kCFStringEncodingUTF8) && s[0];
   CFRelease(cf);
   return ok;
}

/* The saved setting is matched against the device's UID first and its
 * name second, which is what the microphone half already does.
 *
 * A name is what a user reads and what two devices can share - plug
 * in a second "USB Audio Device" and which one a saved setting means
 * is whichever the HAL happens to enumerate first - and it changes
 * when the device is renamed. The UID does neither. A setting saved
 * before this carries a name, which is why the name is still tried;
 * one saved after carries the UID. */
static bool coreaudio_choose_output_device(coreaudio_t *dev, const char* device)
{
   UInt32 i, device_count = 0, pass;
   AudioDeviceID *devices;

   if (string_is_empty(device))
      return false;
   if (!(devices = coreaudio_hal_devices(&device_count)))
      return false;

   for (pass = 0; pass < 3; pass++)
   {
      for (i = 0; i < device_count; i++)
      {
         char s[1024];
         bool got;

         if (pass == 0)
            got = coreaudio_hal_device_string(devices[i],
                  kAudioDevicePropertyDeviceUID, s, sizeof(s));
         else if (pass == 1)
            got = coreaudio_hal_device_string(devices[i],
                  kAudioDevicePropertyDeviceNameCFString, s, sizeof(s));
         else
            got = coreaudio_hal_device_name(devices[i], s, sizeof(s));

         if (got && string_is_equal(s, device))
         {
            OSStatus status = AudioUnitSetProperty(dev->dev,
                  kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global,
                  0, &devices[i], sizeof(AudioDeviceID));
            free(devices);
            if (status != noErr)
            {
               RARCH_WARN("[CoreAudio] Could not select output device \"%s\"; using the default.\n",
                     device);
               return false;
            }
            RARCH_LOG("[CoreAudio] Output device \"%s\" matched by %s.\n",
                  device, pass == 0 ? "UID" : "name");
            return true;
         }
      }
   }

   RARCH_WARN("[CoreAudio] No output device matches \"%s\"; using the default.\n",
         device);
   free(devices);
   return false;
}
#endif

/* The frontend stores sample rates as nonzero unsigned integers. */
static bool coreaudio_rate_valid(double rate)
{
   return rate >= 1.0 && rate <= UINT_MAX;
}

/* Query the actual hardware sample rate */
static unsigned coreaudio_get_hardware_sample_rate(AudioUnit dev)
{
   AudioStreamBasicDescription hw_desc;
   UInt32 size = sizeof(hw_desc);

#if TARGET_OS_IPHONE
   /* On iOS, query the output scope of RemoteIO to get hardware rate */
   if (AudioUnitGetProperty(dev, kAudioUnitProperty_StreamFormat,
            kAudioUnitScope_Output, 0, &hw_desc, &size) == noErr)
   {
      if (size == sizeof(hw_desc) && coreaudio_rate_valid(hw_desc.mSampleRate))
         return (unsigned)hw_desc.mSampleRate;
   }
#else
   /* On macOS, query the current output device's nominal sample rate */
   {
      AudioDeviceID device_id = 0;
      UInt32 device_size = sizeof(device_id);
      ca_addr_t prop;
      Float64 nominal_rate = 0;

      /* Get the current device from the AudioUnit */
      if (AudioUnitGetProperty(dev, kAudioOutputUnitProperty_CurrentDevice,
               kAudioUnitScope_Global, 0, &device_id, &device_size) == noErr
            && device_id != 0)
      {
         prop.mSelector = kAudioDevicePropertyNominalSampleRate;
         prop.mScope    = CA_SCOPE_GLOBAL;
         prop.mElement  = CA_ELEMENT_MAIN;
         size = sizeof(nominal_rate);

         if (ca_prop_get(device_id, &prop, &size, &nominal_rate, false) == noErr &&
               size == sizeof(nominal_rate) && coreaudio_rate_valid(nominal_rate))
            return (unsigned)nominal_rate;
      }
   }
#endif

   return 0; /* Failed to determine, caller should use fallback */
}

static UInt32 coreaudio_max_frames_per_slice(AudioUnit unit)
{
   UInt32 frames = 0;
   UInt32 size = sizeof(frames);
   if (AudioUnitGetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice,
            kAudioUnitScope_Global, 0, &frames, &size) != noErr ||
         size != sizeof(frames))
      return 0;
   return frames;
}

static uint64_t coreaudio_latency_frames(unsigned latency_ms, unsigned rate)
{
   if (latency_ms < 8)
      latency_ms = 8;
   return (uint64_t)latency_ms * rate / 1000;
}

/* The frontend can adopt the negotiated rate. The render callback needs
 * the requested packed, interleaved float representation at every width. */
static bool coreaudio_pcm_matches(const AudioStreamBasicDescription *got,
      const AudioStreamBasicDescription *want)
{
   return coreaudio_rate_valid(got->mSampleRate) && got->mFormatID == want->mFormatID
         && got->mFormatFlags == want->mFormatFlags
         && got->mBitsPerChannel == want->mBitsPerChannel
         && got->mChannelsPerFrame == want->mChannelsPerFrame
         && got->mBytesPerFrame == want->mBytesPerFrame
         && got->mFramesPerPacket == want->mFramesPerPacket
         && got->mBytesPerPacket == want->mBytesPerPacket;
}

static void *coreaudio_init(const char *device,
      unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   uint64_t buffer_frames;
   size_t buffer_samples;
   UInt32 i_size;
   AudioStreamBasicDescription real_desc;
#if !TARGET_OS_IPHONE
   AudioChannelLayout layout               = {0};
#endif
   AURenderCallbackStruct cb               = {0};
   AudioStreamBasicDescription stream_desc = {0};
   ca_component_desc_t desc                = {0};
   void *comp;
   coreaudio_t *dev;

   if (!ca_cm_resolve())
   {
      RARCH_ERR("[CoreAudio] Neither the AudioComponent API nor the Component Manager is available.\n");
      return NULL;
   }
   RARCH_DBG("[CoreAudio] Output unit through %s.\n",
         ca_cm.modern ? "AudioComponent" : "the Component Manager");

   if (!(dev = (coreaudio_t*)calloc(1, sizeof(*dev))))
      return NULL;

   /* The layout the frontend asked for; the unit routes its positions
    * to the hardware's speakers, mixing where it lacks one, so what
    * is asked is carried - unless the unit will not take the stream
    * format at that width, in which case stereo. */
   dev->layout   = audio_driver_requested_layout();
   dev->channels = audio_layout_channels(dev->layout);

   if (!coreaudio_wait_init(dev))
      goto error;

   /* Open the output unit */
   desc.type         = kAudioUnitType_Output;
#if TARGET_OS_IPHONE
   desc.subtype      = kAudioUnitSubType_RemoteIO;
#else
   desc.subtype      = kAudioUnitSubType_HALOutput;
#endif
   desc.manufacturer = kAudioUnitManufacturer_Apple;

   if (!(comp = ca_cm.find_next(NULL, &desc)))
      goto error;
   if (ca_cm.open(comp, &dev->dev) != noErr)
      goto error;

#if !TARGET_OS_IPHONE
   dev->follows_default = !coreaudio_choose_output_device(dev, device);
   coreaudio_listen_default_output(dev, dev->follows_default);
#endif

   dev->dev_alive                = true;

#ifdef CORE_AUDIO_HAS_DIGITAL
   {
      unsigned enc_rate = rate == 32000 || rate == 44100 ? rate : 48000;
      unsigned pcm_channels = dev->channels;
      uint32_t pcm_layout = dev->layout;
      dev->reinit_request = &audio_state_get_ptr()->reinit_request;
      if (ca_digital_open(dev, enc_rate, latency))
      {
         retro_atomic_size_init(&dev->filled, 0);
         retro_atomic_size_init(&dev->consumed, 0);
         retro_atomic_size_init(&dev->underruns, 0);
         retro_atomic_size_init(&dev->format_errors, 0);
         retro_atomic_int_init(&dev->ct_ppm, AUDIO_CLOCK_PPM_NONE);
         retro_atomic_int_init(&dev->ct_scalar_ppm, AUDIO_CLOCK_PPM_NONE);
         if (AudioDeviceStart(dev->device_id, dev->digital.proc) == noErr)
         {
            dev->unit_running = dev->want_running = true;
            dev->output_rate = *new_rate = dev->digital.rate;
            RARCH_LOG("[CoreAudio] AC-3 over IEC 61937: %u channels, %u Hz.\n",
                  dev->channels, *new_rate);
            return dev;
         }
         ca_digital_close(dev);
         free(dev->buffer);
         dev->buffer = NULL;
         dev->channels = pcm_channels;
         dev->layout = pcm_layout;
      }
   }
#endif

   /* Query actual hardware sample rate to avoid double resampling */
   {
      unsigned hw_rate = coreaudio_get_hardware_sample_rate(dev->dev);
      if (hw_rate > 0 && hw_rate != rate)
      {
         RARCH_LOG("[CoreAudio] Hardware sample rate is %u Hz (requested %u Hz), using hardware rate.\n",
               hw_rate, rate);
         rate = hw_rate;
      }
   }

   /* Set audio format */
   stream_desc.mSampleRate       = rate;
   stream_desc.mBitsPerChannel   = sizeof(float) * CHAR_BIT;
   stream_desc.mChannelsPerFrame = dev->channels;
   stream_desc.mBytesPerPacket   = dev->channels * sizeof(float);
   stream_desc.mBytesPerFrame    = dev->channels * sizeof(float);
   stream_desc.mFramesPerPacket  = 1;
   stream_desc.mFormatID         = kAudioFormatLinearPCM;
   stream_desc.mFormatFlags      = kAudioFormatFlagIsFloat
                                 | kAudioFormatFlagIsPacked;

   if (!is_little_endian())
      stream_desc.mFormatFlags  |= kAudioFormatFlagIsBigEndian;

   /* RemoteIO may accept the requested format on a second attempt.
    * A rejected multichannel set and a mismatched readback both
    * require renegotiating the client stream as stereo. */
   for (;;)
   {
      OSStatus status = AudioUnitSetProperty(dev->dev, kAudioUnitProperty_StreamFormat,
            kAudioUnitScope_Input, 0, &stream_desc, sizeof(stream_desc));
      if (status != noErr)
         status = AudioUnitSetProperty(dev->dev, kAudioUnitProperty_StreamFormat,
               kAudioUnitScope_Input, 0, &stream_desc, sizeof(stream_desc));
      if (status == noErr)
      {
         i_size = sizeof(real_desc);
         if (AudioUnitGetProperty(dev->dev, kAudioUnitProperty_StreamFormat,
                  kAudioUnitScope_Input, 0, &real_desc, &i_size) != noErr ||
               i_size != sizeof(real_desc))
            goto error;
         if (coreaudio_pcm_matches(&real_desc, &stream_desc))
            break;
      }
      if (dev->channels <= 2)
         goto error;

      RARCH_WARN("[CoreAudio] The output unit would not take a %u-channel stream (layout 0x%03x); opening stereo.\n",
            dev->channels, dev->layout);
      dev->layout   = AUDIO_LAYOUT_STEREO;
      dev->channels = 2;
      stream_desc.mChannelsPerFrame = 2;
      stream_desc.mBytesPerPacket   = 2 * sizeof(float);
      stream_desc.mBytesPerFrame    = 2 * sizeof(float);
   }


   RARCH_LOG("[CoreAudio] Using output sample rate of %.1f Hz.\n",
         (float)real_desc.mSampleRate);
   *new_rate = real_desc.mSampleRate;
   dev->output_rate = *new_rate;


   /* Tell the HAL unit the two channels are a stereo pair. RemoteIO
    * refuses the property, hence macOS only; and it is advisory - the
    * stream format above already fixed two channels - so a HAL that
    * refuses it too is logged and not treated as a failed open. This
    * had been under #ifndef, which a macOS SDK defining the macro as
    * 0 turned into "never", so the layout was not being set at all. */
#if !TARGET_OS_IPHONE
   /* The bus's speaker positions. Core Audio's channel bitmap uses the
    * same bits as the frontend's mask - Left 1, Right 2, Center 4, LFE
    * 8, LeftSurround 0x10 (the back pair), ..., LeftSurroundDirect
    * 0x200 (the side pair) - in the same ascending order, so a wider
    * layout goes across as itself and the two 5.1s stay apart. Stereo
    * keeps its named tag. The field is a UInt32 in every SDK; the
    * AudioChannelBitmap name for it came later than the 10.4 SDK the
    * PPC build uses. */
   if (dev->channels > 2)
   {
      layout.mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelBitmap;
      layout.mChannelBitmap    = (UInt32)dev->layout;
   }
   else
      layout.mChannelLayoutTag = kAudioChannelLayoutTag_Stereo;
   if (AudioUnitSetProperty(dev->dev, kAudioUnitProperty_AudioChannelLayout,
         kAudioUnitScope_Input, 0, &layout, sizeof(layout)) != noErr)
      RARCH_WARN("[CoreAudio] The output unit declined the channel layout (0x%03x); continuing with the %u-channel stream format.\n",
            dev->layout, dev->channels);
#endif

   /* Set callbacks and finish up. */
   cb.inputProc       = coreaudio_audio_write_cb;
   cb.inputProcRefCon = dev;

   if (AudioUnitSetProperty(dev->dev, kAudioUnitProperty_SetRenderCallback,
         kAudioUnitScope_Input, 0, &cb, sizeof(cb)) != noErr)
      goto error;

   buffer_frames = coreaudio_latency_frames(latency, *new_rate);

#if !TARGET_OS_IPHONE
   /* The HAL's IO buffer: how much the render callback is asked for at
    * a time, and a stage of the device latency in its own right - the
    * HAL holds a whole pull before it feeds any of it on. A quarter of
    * the ring, so the stage stays small against the setting and room
    * comes back to the writer in small pieces.
    *
    * What that is clamped to is the device's own range, asked for
    * rather than guessed. It used to be held between 64 and 512,
    * which is wrong in both directions: a device that will do 32
    * frames was kept at 64 and lost half the latency it was offering,
    * and a device whose minimum is 128 was asked for 64 and simply
    * refused, leaving whatever it had. The property is advisory
    * either way, so what was actually taken is read back and logged
    * rather than assumed. */
   {
      UInt32 period    = buffer_frames / 4 > UINT32_MAX
            ? UINT32_MAX : (UInt32)(buffer_frames / 4);
      UInt32 wanted    = period;
      UInt32 got       = 0;
      UInt32 size      = sizeof(got);
      AudioDeviceID id = 0;
      UInt32 id_size   = sizeof(id);
      AudioValueRange range;

      range.mMinimum = 0.0;
      range.mMaximum = 0.0;
      if (AudioUnitGetProperty(dev->dev, kAudioOutputUnitProperty_CurrentDevice,
               kAudioUnitScope_Global, 0, &id, &id_size) == noErr && id != 0)
      {
         ca_addr_t prop;
         UInt32 rsize   = sizeof(range);
         prop.mSelector = kAudioDevicePropertyBufferFrameSizeRange;
         prop.mScope    = kAudioDevicePropertyScopeOutput;
         prop.mElement  = CA_ELEMENT_MAIN;
         if (ca_prop_get(id, &prop, &rsize, &range, false) != noErr)
            range.mMinimum = range.mMaximum = 0.0;
      }

      if (range.mMinimum > 0.0 && range.mMaximum >= range.mMinimum)
      {
         if ((double)period < range.mMinimum)
            period = (UInt32)range.mMinimum;
         else if ((double)period > range.mMaximum)
            period = (UInt32)range.mMaximum;
      }
      else if (period < 64)   /* no range to go on: the old bounds */
         period = 64;
      else if (period > 512)
         period = 512;

      AudioUnitSetProperty(dev->dev, kAudioDevicePropertyBufferFrameSize,
            kAudioUnitScope_Global, 0, &period, sizeof(period));
      if (AudioUnitGetProperty(dev->dev, kAudioDevicePropertyBufferFrameSize,
               kAudioUnitScope_Global, 0, &got, &size) != noErr)
         got = 0;
      /* What the device actually took, for the ring below to be sized
       * against. It is not necessarily what was asked for: a device
       * whose minimum is above the quarter-ring target is clamped up
       * to that minimum, and then the ring has to hold enough periods
       * of it or every callback is a partial fill.
       *
       * The unit's readback is the AUHAL's view of the device; the
       * device object is the HAL's own, and answers when the unit will
       * not. If neither does, this stays zero - unknown. It used to
       * take the requested value in that case, which is the one number
       * that cannot be the answer, since the whole point of reading
       * back is that the request is advisory. */
      if (!got && id != 0)
      {
         ca_addr_t prop;
         UInt32 fsize   = sizeof(got);
         prop.mSelector = kAudioDevicePropertyBufferFrameSize;
         prop.mScope    = kAudioDevicePropertyScopeOutput;
         prop.mElement  = CA_ELEMENT_MAIN;
         if (ca_prop_get(id, &prop, &fsize, &got, false) != noErr)
            got = 0;
      }
      dev->period_frames   = (size_t)got;

      /* And the largest pull, which is a different question. The
       * period is what the device asks for normally; a device that
       * carries kAudioDevicePropertyUsesVariableBufferFrameSizes says
       * with it the largest it may ask for, and the period is then only
       * the smallest. Where the device says nothing either way, the
       * unit's MaximumFramesPerSlice is the ceiling it has been
       * prepared for - taken only as the fallback, since it is a
       * capability and not a pull, and sizing the ring against it
       * unasked would throw away the latency setting on every machine
       * that has one. */
      dev->max_pull_frames = dev->period_frames;
      if (id != 0)
      {
         ca_addr_t prop;
         UInt32 variable = 0;
         UInt32 vsize    = sizeof(variable);
         prop.mSelector  = CA_PROP_VARIABLE_BUFFER_FRAMES;
         prop.mScope     = kAudioDevicePropertyScopeOutput;
         prop.mElement   = CA_ELEMENT_MAIN;
         if (     ca_prop_has(id, &prop, false)
               && ca_prop_get(id, &prop, &vsize, &variable, false) == noErr
               && (size_t)variable > dev->max_pull_frames)
         {
            dev->max_pull_frames = (size_t)variable;
            RARCH_LOG("[CoreAudio] The device varies its buffer: up to %u frames a pull, against a %u-frame nominal.\n",
                  (unsigned)variable, (unsigned)dev->period_frames);
         }
      }
      if (!dev->max_pull_frames)
      {
         UInt32 slice = coreaudio_max_frames_per_slice(dev->dev);
         if (slice)
            dev->max_pull_frames = (size_t)slice;
         RARCH_WARN("[CoreAudio] Neither the unit nor the device would say what buffer size it settled on; sizing the ring against the unit's %u-frame slice ceiling.\n",
               (unsigned)dev->max_pull_frames);
      }

      if (range.mMinimum > 0.0)
         RARCH_LOG("[CoreAudio] IO buffer: asked %u, device takes %u to %u, got %u frames (%.2f ms).\n",
               (unsigned)wanted, (unsigned)range.mMinimum,
               (unsigned)range.mMaximum, (unsigned)got,
               got ? (double)got * 1000.0 / (double)(*new_rate) : 0.0);
      else
         RARCH_LOG("[CoreAudio] IO buffer: asked %u, got %u frames (%.2f ms); the device names no range.\n",
               (unsigned)wanted, (unsigned)got,
               got ? (double)got * 1000.0 / (double)(*new_rate) : 0.0);
   }
#endif

   if (AudioUnitInitialize(dev->dev) != noErr)
      goto error;

#if !TARGET_OS_IPHONE
   /* Never fewer than four of the device's periods. The latency
    * setting alone was enough while the period was held at 512 or
    * below, because the setting is always several times that - but
    * the period is now whatever the device says it takes, and a
    * device whose minimum is large (some aggregate and HDMI devices
    * ask for thousands of frames) gets clamped up to it. A ring
    * holding one or two such periods cannot fill a callback: rate
    * control keeps it about half full, so every callback takes what
    * is there and pads the rest with silence, which is heard as a
    * buzz at the period rate and a signal that is mostly gaps. */
   /* Two floors, and the ring takes the higher. Four of the nominal
    * period, so the writer has somewhere to be between callbacks - and
    * twice the largest pull, which is the harder requirement: rate
    * control holds the ring around half full, so a ring under twice the
    * largest pull hands the callback less than it asked for at the
    * setpoint, every time, and the callback pads the difference with
    * silence. Four periods was the only floor here, and on a device
    * whose largest pull is bigger than its period it is the wrong
    * multiple of the wrong number. */
   {
      uint64_t floor_frames = (uint64_t)dev->period_frames * 4;
      if ((uint64_t)dev->max_pull_frames * 2 > floor_frames)
         floor_frames = (uint64_t)dev->max_pull_frames * 2;
      if (buffer_frames < floor_frames)
      {
         RARCH_LOG("[CoreAudio] A %u-frame period and pulls of up to %u need a larger buffer than the %u ms setting gives; using %llu frames.\n",
               (unsigned)dev->period_frames, (unsigned)dev->max_pull_frames,
               latency, (unsigned long long)floor_frames);
         buffer_frames = floor_frames;
      }
   }
#endif

   if (!dev->channels || buffer_frames > SIZE_MAX / sizeof(float) / dev->channels)
      goto error;
   buffer_samples = (size_t)buffer_frames * dev->channels;

   /* End the ring on a frame boundary so every writable frame can be
    * lent, including the final frame before the cursor wraps. */
   dev->usable = buffer_samples;
   /* Only published samples are read. The callback supplies underrun silence. */
   dev->buffer = (float *)malloc((buffer_samples ? buffer_samples : 1) * sizeof(float));
   if (!dev->buffer)
      goto error;

   retro_atomic_size_init(&dev->filled, 0);
   retro_atomic_size_init(&dev->consumed, 0);

   /* mach_timebase_info converts mHostTime's ticks to nanoseconds: one
    * to one on Intel, 125 to 3 on Apple silicon, and asked for rather
    * than assumed either way. Without it the fit has no time axis, and
    * the callback checks for that. */
   {
      mach_timebase_info_data_t tb;
      if (mach_timebase_info(&tb) == KERN_SUCCESS && tb.denom)
         dev->ct_ns_per_tick = (double)tb.numer / (double)tb.denom;
      else
         dev->ct_ns_per_tick = 0.0;
   }
   dev->ct_have_anchor = 0;
   dev->ct_n           = 0.0;
   retro_atomic_int_init(&dev->ct_ppm, AUDIO_CLOCK_PPM_NONE);
   retro_atomic_int_init(&dev->ct_scalar_ppm, AUDIO_CLOCK_PPM_NONE);
   retro_atomic_size_init(&dev->underruns, 0);
   /* Taken here, on the main thread, for the HAL's listeners. */
   dev->reinit_request = &audio_state_get_ptr()->reinit_request;
   /* What coreaudio_run() waits for before starting; the HAL's pull on
    * macOS, and on iOS the ring's own quarter, which is what the unit
    * was asked to use. */
#if !TARGET_OS_IPHONE
   dev->period_pull = dev->period_frames;
#endif
   if (!dev->period_pull)
      dev->period_pull = (dev->usable / dev->channels) / 4;
   retro_atomic_size_init(&dev->max_pull_observed, 0);
   retro_atomic_size_init(&dev->oversized_pulls, 0);
   retro_atomic_size_init(&dev->format_errors, 0);
   retro_atomic_int_init(&dev->worst_short, 0);
   dev->write_ptr = 0;
   dev->read_ptr  = 0;

   RARCH_LOG("[CoreAudio] Buffer: %u samples (%u bytes, %.1f ms).\n",
         (unsigned)dev->usable,
         (unsigned)(dev->usable * sizeof(float)),
         (float)dev->usable * 1000.0f / (*new_rate) / (float)dev->channels);

#if !TARGET_OS_IPHONE
   /* The device's own stage behind the ring, for the statistics
    * overlay: the HAL's IO buffer, which the render callback fills a
    * whole one of at a time, the device's latency and safety offset,
    * and the output stream's latency - the sum a HAL client is told to
    * expect between a render and the jack. Each is a property the
    * device or stream may lack; whichever it has are summed. */
   {
      AudioDeviceID device_id = 0;
      UInt32 device_size      = sizeof(device_id);
      if (AudioUnitGetProperty(dev->dev, kAudioOutputUnitProperty_CurrentDevice,
               kAudioUnitScope_Global, 0, &device_id, &device_size) == noErr
            && device_id != 0)
      {
         static const AudioObjectPropertySelector dev_sel[3] = {
            kAudioDevicePropertyBufferFrameSize,
            kAudioDevicePropertyLatency,
            kAudioDevicePropertySafetyOffset
         };
         ca_addr_t prop;
         AudioStreamID stream_id = 0;
         UInt32 total = 0, size, i;
         /* Kept for the clock, which is asked of the device rather
          * than of this driver's own counting. */
         dev->device_id = device_id;
         prop.mScope   = kAudioDevicePropertyScopeOutput;
         prop.mElement = CA_ELEMENT_MAIN;
         for (i = 0; i < 3; i++)
         {
            UInt32 value   = 0;
            size           = sizeof(value);
            prop.mSelector = dev_sel[i];
            if (     ca_prop_has(device_id, &prop, false)
                  && ca_prop_get(device_id, &prop, &size, &value, false) == noErr)
               total += value;
         }
         /* The first output stream's latency; the property lives on
          * the stream object, not the device. */
         prop.mSelector = kAudioDevicePropertyStreams;
         size           = sizeof(stream_id);
         if (     ca_prop_has(device_id, &prop, false)
               && ca_prop_get(device_id, &prop, &size, &stream_id, false) == noErr
               && stream_id != 0)
         {
            UInt32 value   = 0;
            size           = sizeof(value);
            /* The stream's latency selector is the same four
             * characters as the device's - 'ltnc' - and the HAL reads
             * the number, not the spelling. kAudioDevicePropertyLatency
             * is the spelling every SDK back to 10.0 declares, where
             * kAudioStreamPropertyLatency is not; asking through the
             * one that is always there costs nothing and removes a
             * name a 10.4 SDK may not have. */
            prop.mSelector = kAudioDevicePropertyLatency;
            prop.mScope    = CA_SCOPE_GLOBAL;
            if (     ca_prop_has(stream_id, &prop, true)
                  && ca_prop_get(stream_id, &prop, &size, &value, true) == noErr)
               total += value;
         }
         audio_driver_set_device_latency((size_t)total);
      }
   }
#endif

   /* Not started here. The unit is started by coreaudio_run() once the
    * ring has a period in it; starting it against an empty ring is a
    * burst of underruns for the whole of the frontend's priming. */
   dev->want_running = true;

   return dev;

error:
   RARCH_ERR("[CoreAudio] Failed to initialize driver.\n");
   coreaudio_free(dev);
   return NULL;
}

/* Start the unit, once there is a period in the ring for it to take.
 *
 * It used to start at the end of init() and in start(), with the ring
 * empty either time. The device begins pulling immediately, the
 * frontend has not written yet - and on the threaded pipeline it will
 * not for a while, since the consumer's first pass deliberately waits
 * for the pipe's target and the device's buffer before it runs - so
 * every pull in that window is a full underrun. Measured against a
 * clocked device (samples/audio/pipeline_clocked) it is 32 to 80 ms of
 * unbroken silence on every init, whatever the latency setting, and an
 * init happens on every audio latency change, every vsync toggle and
 * every device change. That is the burst of noise heard on each of
 * them.
 *
 * Waiting for a whole period rather than a single frame so the first
 * pull is a full one; the ring being full counts too, for a period
 * larger than the ring can be asked to hold. A caller that is waiting
 * for room has to start it regardless - room only comes from the
 * device - which is why wait_writable() calls this before it sleeps
 * rather than after. */
static void coreaudio_run(coreaudio_t *dev, bool force)
{
   if (!dev->want_running || dev->unit_running || dev->is_paused)
      return;
   if (!force)
   {
      size_t filled = retro_atomic_load_acquire_size(&dev->filled);
      if (filled < dev->usable && filled < dev->period_pull * dev->channels)
         return;
   }
#ifdef CORE_AUDIO_HAS_DIGITAL
   if (dev->digital.proc)
   {
      dev->unit_running = AudioDeviceStart(dev->device_id, dev->digital.proc) == noErr;
      return;
   }
#endif
   if (AudioOutputUnitStart(dev->dev) == noErr)
      dev->unit_running = true;
   else
      dev->start_failures++;
}

/* Whether the unit is rendering, for the writer's bail-out. A unit that
 * has not been started yet is not a stopped unit: the caller must not
 * treat it as one and give up, it is about to be started. */
static bool coreaudio_unit_stalled(coreaudio_t *dev)
{
   UInt32 running = 0;
   UInt32 size    = sizeof(running);
#ifdef CORE_AUDIO_HAS_DIGITAL
   if (dev->digital.proc)
      return !dev->unit_running;
#endif
   if (!dev->unit_running)
      return false;
   if (     AudioUnitGetProperty(dev->dev,
            kAudioOutputUnitProperty_IsRunning,
            kAudioUnitScope_Global, 0, &running, &size) != noErr
         || running)
      return false;
   /* Stopped by the system, not by stop(): an iOS session that was
    * reconfigured or interrupted under a running unit. The flag follows
    * the unit, so the next coreaudio_run() starts it again; this caller
    * still gives up, and waits for nothing. */
   dev->unit_running = false;
   dev->unit_revivals++;
   return true;
}

static ssize_t coreaudio_write(void *data, const void *buf_, size_t len)
{
   coreaudio_t *dev   = (coreaudio_t*)data;
   const float *buf   = (const float *)buf_;
   size_t samples     = len / sizeof(float);
   size_t written     = 0;
   bool waited        = false;
   /* Bound consecutive waits without progress. */
   int laps           = 8;

   /* Available space and published transfers are whole frames. Drop a
    * trailing fragment before deciding whether more room is needed. */
   samples -= samples % dev->channels;
   while (!dev->is_paused && samples > 0)
   {
      size_t avail    = rb_write_avail(dev);
      size_t to_write = (avail < samples) ? avail : samples;

      if (to_write > 0)
      {
#ifdef CORE_AUDIO_HAS_DIGITAL
         if (dev->digital.encoder)
         {
            size_t span = 1536 * dev->channels - dev->digital.partial;
            if (to_write > span)
               to_write = span;
            if (!ca_digital_commit(dev, buf, to_write))
               return written ? (ssize_t)(written * sizeof(float)) : -1;
         }
         else
#endif
            rb_write(dev, buf, to_write);
         buf     += to_write;
         written += to_write;
         samples -= to_write;
         laps     = 8;
      }

#ifdef CORE_AUDIO_HAS_DIGITAL
      /* A commit stops at a burst boundary. Let the next iteration
       * sample queue space once before deciding whether to wait. */
      if (dev->digital.encoder && to_write && samples)
         continue;
#endif
      if (!samples || dev->nonblock)
      {
         coreaudio_run(dev, false);
         break;
      }

      /* Only a running unit can make space for the remaining frames. */
      coreaudio_run(dev, true);
      /* After the first wait, a successful write means the render
       * callback freed space. Check the unit only if progress stalls. */
      if ((!waited || !to_write) && coreaudio_unit_stalled(dev))
         break;
      if (--laps < 0)
         break;
      coreaudio_wait(dev, dev->channels, 100);
      waited = true;
   }

   return written * sizeof(float);
}


static void coreaudio_set_nonblock_state(void *data, bool state)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   if (dev)
      dev->nonblock = state;
}

static bool coreaudio_alive(void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   if (!dev)
      return false;
   return !dev->is_paused;
}

static bool coreaudio_stop(void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   if (dev)
   {
      dev->want_running = false;
      if (!dev->unit_running)
      {
         dev->is_paused = true;
         return true;
      }
#ifdef CORE_AUDIO_HAS_DIGITAL
      if (dev->digital.proc)
         dev->is_paused = AudioDeviceStop(dev->device_id, dev->digital.proc) == noErr;
      else
#endif
         dev->is_paused = (AudioOutputUnitStop(dev->dev) == noErr) ? true : false;
      if (dev->is_paused)
      {
         dev->unit_running = false;
         return true;
      }
   }
   return false;
}

/* Also the far end of an audio session interruption on iOS and tvOS:
 * the Cocoa side observes AVAudioSessionInterruptionNotification and
 * calls audio_driver_stop() at Began and audio_driver_start() at Ended,
 * which arrive here. The converter reset that used to happen here -
 * for a converter left stuck at end-of-stream when the system stopped
 * the unit, the tvOS 13/14 symptom - went with the fast path it
 * belonged to, and belongs with any second attempt at it. */
static bool coreaudio_start(void *data, bool is_shutdown)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   if (dev)
   {
      /* Asked for, not done: coreaudio_run() starts the unit when the
       * ring has something in it. A start that put the unit straight
       * back to pulling an empty ring is the burst of noise on every
       * unpause and every device change. */
      dev->want_running = true;
      dev->is_paused    = false;
      /* A unit the system stopped is started again by the same rule. */
      coreaudio_unit_stalled(dev);
      return true;
   }
   return false;
}

static bool coreaudio_use_float(void *data) { return true; }

static uint32_t coreaudio_layout(void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   return dev ? dev->layout : AUDIO_LAYOUT_STEREO;
}

static size_t coreaudio_underruns(void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   return dev ? retro_atomic_load_acquire_size(&dev->underruns) : 0;
}

static size_t coreaudio_write_avail(void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   return rb_write_avail(dev) * sizeof(float);
}

static size_t coreaudio_buffer_size(void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   return dev->usable * sizeof(float);
}

/* Wait on what the render callback signals after every pull until at
 * least len bytes fit in the ring. Returns the free space then, or 0
 * once the unit has stopped (paused, or interrupted, which the running
 * check catches as coreaudio_write() does).
 *
 * It waited for half the ring instead, whenever len was more than that.
 * The caller's question is whether len can be accepted, and it acts on
 * the answer by taking that much out of its own queue and writing it -
 * so a yes that meant half of it left the write to block inside itself,
 * or, non-blocking, to drop the tail. len was over half routinely, not
 * rarely: the frontend capped its pass at half the buffer and then
 * asked for the resampler's bound on it, which is that plus a margin.
 * The cap is the inverse of the bound now, so the two agree; the clamp
 * that was papering over the gap is gone with it. */
static size_t coreaudio_wait_writable(void *data, size_t len)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   size_t want      = len / sizeof(float) + (len % sizeof(float) != 0);
   size_t previous_avail = SIZE_MAX;
   int    laps      = 8;

   if (!dev || !dev->channels)
      return 0;
   /* Whole frames: the writer only ever moves whole ones into the ring,
    * so room for part of one is not room the write can use. */
   if (want % dev->channels)
      want += dev->channels - want % dev->channels;
   /* The ring empty is the most that can ever be accepted at once.
    * Above that there is no wait that could end in a yes, so the
    * ceiling is the ring rather than half of it, and the free space
    * returned says what was really there. */
#ifdef CORE_AUDIO_HAS_DIGITAL
   /* Only the producer can complete a partial AC-3 block. Waiting for
    * its space as well would stall both sides of an empty burst queue. */
   if (dev->digital.encoder && want > dev->usable - dev->digital.partial)
      want = dev->usable - dev->digital.partial;
#endif
   if (want > dev->usable)
      want = dev->usable;

   for (;;)
   {
      size_t avail;

      if (dev->is_paused)
         break;
      avail = rb_write_avail(dev);
      if (avail >= want)
         return avail * sizeof(float);
      /* About to sleep on room that only the device can make, so it has
       * to be running by now whatever the ring holds. */
      coreaudio_run(dev, true);
      /* A larger free span means the callback drained the FIFO.
       * Query the unit on entry or when a wait makes no progress. */
      if (avail > previous_avail)
         laps = 8;
      else if (coreaudio_unit_stalled(dev))
         break;
      previous_avail = avail;
      if (--laps < 0)
         break;
      coreaudio_wait(dev, want, 100);
   }
   return 0;
}

/* Enumerates output devices from the HAL. Needs no driver instance:
 * kAudioObjectSystemObject is always there. Same query as
 * coreaudio_choose_output_device() above, collected instead of
 * matched. iOS has no HAL device enumeration for output; NULL there. */
static void *coreaudio_device_list_new(void *data)
{
#if TARGET_OS_IPHONE
   (void)data;
   return NULL;
#else
   UInt32 i, device_count = 0;
   AudioDeviceID *devices;
   struct audio_device_list *sl = audio_device_list_new();

   (void)data;
   if (!sl)
      return NULL;

   if (!(devices = coreaudio_hal_devices(&device_count)))
   {
      audio_device_list_free(sl);
      return NULL;
   }

   for (i = 0; i < device_count; i++)
   {
      char device_name[1024];
      if (coreaudio_hal_device_name(devices[i], device_name, sizeof(device_name)))
         audio_device_list_append(sl, device_name, 0);
   }

   free(devices);
   return sl;
#endif
}

static void coreaudio_device_list_free(void *data, void *array_list_data)
{
   struct audio_device_list *sl = (struct audio_device_list*)array_list_data;
   (void)data;
   if (sl)
      audio_device_list_free(sl);
}

/* Frames the device has taken since the unit started.
 *
 * The render callback is the device asking for exactly one period, so
 * counting what it asks for counts device time - the same way the
 * WASAPI pump and the ASIO callback do it, and unlike ALSA, which has a
 * queue to subtract. Silence during an underrun counts: the period
 * elapsed whether or not there was audio for it, and this measures
 * elapsed device time rather than delivered audio. */
/* The device clock, for the statistics overlay. What the HAL reports
 * itself where it does, since it is computed by something with better
 * information than this fit has; the fit otherwise. */
static bool coreaudio_device_clock_ppm(void *data, double *ppm)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   int v;
   if (!dev)
      return false;
   v = retro_atomic_load_acquire_int(&dev->ct_scalar_ppm);
   if (v == AUDIO_CLOCK_PPM_NONE)
      v = retro_atomic_load_acquire_int(&dev->ct_ppm);
   if (v == AUDIO_CLOCK_PPM_NONE)
      return false;
   *ppm = (double)v;
   return true;
}

static size_t coreaudio_frames_consumed(void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   if (!dev)
      return 0;

#if !TARGET_OS_IPHONE
   /* AudioDeviceGetCurrentTime() is one of the original HAL calls -
    * available since 10.0 and not among the ones deprecated in 10.5
    * or 10.6, which are the property accessors and the IOProc
    * registration. So this adds nothing to what the file already
    * needs; see the note on the macOS floor at the top.
    *
    * The device's own sample position, where the HAL will give it.
    * That is what this call is specified to return, and it is the
    * device that is asked rather than this driver's count of the
    * callbacks it was handed - which is close, a render callback
    * being device-paced, but is still an inference.
    *
    * It fails while the device is not running, which is every call
    * before the first render, so the counter answers until it
    * succeeds and the position is taken relative to where the clock
    * stood at that first success. */
   if (dev->device_id)
   {
      AudioTimeStamp ts;
      memset(&ts, 0, sizeof(ts));
      if (AudioDeviceGetCurrentTime(dev->device_id, &ts) == noErr
            && (ts.mFlags & kAudioTimeStampSampleTimeValid))
      {
         if (!dev->clock_based)
         {
            dev->clock_base  = ts.mSampleTime;
            dev->clock_based = true;
         }
         if (ts.mSampleTime >= dev->clock_base)
            return (size_t)(ts.mSampleTime - dev->clock_base);
      }
   }
#endif

   return retro_atomic_load_acquire_size(&dev->consumed);
}

/* What this driver counted for itself: the frames each render
 * callback asked for, summed. Reported so the two can be compared -
 * a render callback is device-paced and this should track the
 * device's own clock closely, and where it does not the difference
 * is worth seeing. Never acted on. */
static size_t coreaudio_frames_consumed_fallback(void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   if (!dev)
      return 0;
   return retro_atomic_load_acquire_size(&dev->consumed);
}

/* The lend pair: the ring the render callback drains, handed out to
 * its wrap, in whole frames. A paused unit refuses; write() is what
 * a stopped unit sees. */
static size_t coreaudio_write_begin(void *data, size_t len, void **region)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   size_t span, room;
   *region = NULL;
   if (!dev || dev->is_paused || !dev->channels)
      return 0;
#ifdef CORE_AUDIO_HAS_DIGITAL
   if (dev->digital.encoder)
      span = 1536 * dev->channels - dev->digital.partial;
   else
#endif
      span = dev->usable - dev->write_ptr;
   room = rb_write_avail(dev);
   /* A full queue can survive stop/start. With no span to commit, the
    * nonblocking lend path must restart the device here to make room. */
   if (!room)
   {
      coreaudio_run(dev, false);
      return 0;
   }
   if (span > room)
      span = room;
   /* Both FIFO limits end on frame boundaries. Only a shorter caller
    * request can leave the lend ending partway through a frame. */
   if (span > len / sizeof(float))
   {
      span = len / sizeof(float);
      span -= span % dev->channels;
   }
   if (!span)
      return 0;
#ifdef CORE_AUDIO_HAS_DIGITAL
   if (dev->digital.encoder)
      *region = dev->buffer + dev->digital.partial;
   else
#endif
      *region = dev->buffer + dev->write_ptr;
   return span * sizeof(float);
}

static ssize_t coreaudio_write_end(void *data, size_t len)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   size_t samples   = len / sizeof(float);
   if (samples < dev->channels)
      return 0;
   samples -= samples % dev->channels;
#ifdef CORE_AUDIO_HAS_DIGITAL
   if (dev->digital.encoder)
   {
      if (samples > 1536 * dev->channels - dev->digital.partial ||
            samples > rb_write_avail(dev) ||
            !ca_digital_commit(dev, dev->buffer + dev->digital.partial, samples))
         return -1;
   }
   else
#endif
   {
      dev->write_ptr = rb_advance(dev->write_ptr, samples, dev->usable);
      retro_atomic_fetch_add_size(&dev->filled, samples);
   }
   coreaudio_run(dev, false);
   return (ssize_t)(samples * sizeof(float));
}

audio_driver_t audio_coreaudio = {
   coreaudio_init,
   coreaudio_write,
   coreaudio_stop,
   coreaudio_start,
   coreaudio_alive,
   coreaudio_set_nonblock_state,
   coreaudio_free,
   coreaudio_use_float,
   "coreaudio",
   coreaudio_device_list_new,
   coreaudio_device_list_free,
   coreaudio_write_avail,
   coreaudio_buffer_size,
   NULL, /* write_raw: see the note on the int16 fast path above */
   coreaudio_wait_writable,
   coreaudio_frames_consumed,
   coreaudio_underruns,
   coreaudio_layout,
   coreaudio_frames_consumed_fallback,
   coreaudio_device_clock_ppm,
   NULL, /* thread_grant */
   coreaudio_write_begin,
   coreaudio_write_end,
   NULL, /* presentation_position */
   NULL, /* set_pass_bytes */
   true  /* lend_complete */
};


#if !TARGET_OS_IPHONE
/* The default output moving, in the two listener shapes. The unit
 * cannot be rebound from a HAL thread with the render callback live,
 * and rebinding at all means renegotiating the rate, the period, the
 * layout and the latency - so what happens here is what the WASAPI
 * device-change path does: the frontend is asked to reinitialise
 * audio, on its own thread, in its own time, and this driver is
 * built again against whatever the default now is. */
static void coreaudio_output_default_moved(coreaudio_t *dev)
{
   if (dev && dev->follows_default && dev->reinit_request)
      retro_atomic_store_release_int(dev->reinit_request, 1);
}

static OSStatus coreaudio_output_default_listener(ca_obj_id_t obj,
      UInt32 n, const ca_addr_t *addrs, void *data)
{
   (void)obj;
   (void)n;
   (void)addrs;
   coreaudio_output_default_moved((coreaudio_t*)data);
   return noErr;
}

static OSStatus coreaudio_output_default_listener_old(UInt32 selector, void *data)
{
   (void)selector;
   coreaudio_output_default_moved((coreaudio_t*)data);
   return noErr;
}

static void coreaudio_set_default_listener(UInt32 selector, bool on, bool *listening,
      ca_obj_listener_t listener, ca_hw_listener_t legacy_listener, void *data)
{
   ca_addr_t prop;
   OSStatus status;
   if (on == *listening)
      return;
   ca_prop_resolve();
   prop.mSelector = selector;
   prop.mScope    = CA_SCOPE_GLOBAL;
   prop.mElement  = CA_ELEMENT_MAIN;
   if (ca_prop.obj_addlis && ca_prop.obj_remlis)
      status = on ? ca_prop.obj_addlis(CA_SYSTEM_OBJECT, &prop, listener, data)
                  : ca_prop.obj_remlis(CA_SYSTEM_OBJECT, &prop, listener, data);
   else if (ca_prop.hw_addlis && ca_prop.hw_remlis)
      status = on ? ca_prop.hw_addlis(selector, legacy_listener, data)
                  : ca_prop.hw_remlis(selector, legacy_listener);
   else
      return;
   if (status == noErr)
      *listening = on;
}

static void coreaudio_listen_default_output(coreaudio_t *dev, bool on)
{
   if (dev)
      coreaudio_set_default_listener(kAudioHardwarePropertyDefaultOutputDevice, on,
            &dev->listening_default, coreaudio_output_default_listener,
            coreaudio_output_default_listener_old, dev);
}
#endif /* !TARGET_OS_IPHONE */

#ifdef HAVE_MICROPHONE
/* =====================================================================
 * Microphone. One driver for macOS, iOS and tvOS, C like the rest of
 * the file: an input-enabled output unit - HALOutput or RemoteIO - whose
 * input callback pulls each slice with AudioUnitRender into a fifo the
 * frontend reads. macOS adds device selection by UID or name, an input
 * device list, and following the default input device when none was
 * named; iOS and tvOS add nothing but the session category, which is
 * Objective-C and lives in the Cocoa layer behind
 * cocoa_audio_session_begin_record().
 *
 * The capture queue is a lock-free SPSC ring (retro_spsc): the
 * real-time thread never waits and never drops a slice for contention.
 * The reader blocks on the condition the callback signals, timed, in
 * blocking mode.
 * ===================================================================== */
#include <pthread.h>
#include <retro_spsc.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include <string.h>
#include "../microphone_driver.h"
#if TARGET_OS_IPHONE
#include "../../ui/drivers/cocoa/cocoa_audio_session.h"
#endif

typedef struct coreaudio_mic
{
   AudioUnit unit;
   /* Captured samples.  Single producer (the audio unit's IO thread in
    * coreaudio_mic_input_cb), single consumer (the core thread in
    * coreaudio_mic_read): a lock-free retro_spsc ring.  The callback
    * used to slock_try_lock() a mutex around a fifo and drop the whole
    * slice whenever the reader held it; with the ring it never waits
    * and never drops for contention.  lock/cond remain only for the
    * reader's timed wait.  retro_spsc rounds capacity up to a power of
    * two; ring_size is the latency-derived size asked for and the
    * producer never fills past it. */
   retro_spsc_t ring;
   size_t ring_size;
   size_t cached_room; /* Producer-only lower bound on logical free bytes. */
   /* Where capture stood when it was stopped or started: the reader
    * drops what came before it, as only the reader moves the tail. */
   retro_atomic_size_t discard_until;
   retro_atomic_int_t discard_pending;
   bool ring_init;
   /* The reader's park, notified by the capture callback after each
    * slice it publishes. An eventcount,
    * as in sdl2_audio's mic: the callback's notify is an atomic bump
    * and a load with no reader parked - no lock ever on the capture
    * thread - and the reader's timed waits re-check the ring inside
    * the prepare/commit window, so a slice landing between the check
    * and the park costs nothing rather than one timeout. */
   retro_eventcount_t park;
   pthread_mutex_t control_lock;
   bool capture_requested;
   AudioStreamBasicDescription format;
   retro_atomic_int_t running;
   retro_atomic_int_t initialized;
   void *cb_buf;
   UInt32 max_frames_per_slice;
   unsigned sample_rate;
   bool use_float;
#if !TARGET_OS_IPHONE
   AudioDeviceID device;
   bool follow_default;
   bool listening_default;
   retro_atomic_int_t device_changed;
#endif
} coreaudio_mic_t;

/* Driver-wide context: created by init(), destroyed by free(). The
 * frontend holds it for as long as the driver is selected, longer than
 * any microphone opened through it, so it is never the same allocation
 * as one. It tracks the one microphone open through it. */
typedef struct coreaudio_mic_driver
{
   coreaudio_mic_t *mic;
} coreaudio_mic_driver_t;

static void coreaudio_mic_close(void *driver_context, void *mic_context);
static bool coreaudio_mic_stop(void *driver_context, void *mic_context);

static void coreaudio_mic_set_format(coreaudio_mic_t *mic, bool use_float)
{
   AudioStreamBasicDescription *f = &mic->format;
   mic->use_float      = use_float;
   f->mSampleRate       = mic->sample_rate;
   f->mFormatID         = kAudioFormatLinearPCM;
   f->mFormatFlags      = use_float
      ? (kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked)
      : (kLinearPCMFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked);
   if (!is_little_endian())
      f->mFormatFlags |= kAudioFormatFlagIsBigEndian;
   f->mFramesPerPacket  = 1;
   f->mChannelsPerFrame = 1; /* mono */
   f->mBitsPerChannel   = use_float ? 32 : 16;
   f->mBytesPerFrame    = f->mChannelsPerFrame * f->mBitsPerChannel / 8;
   f->mBytesPerPacket   = f->mBytesPerFrame * f->mFramesPerPacket;
   f->mReserved         = 0;
}

/* The input callback, on the real-time thread. */
/* Capture uses packed mono int16 or float, so a frame is 2 or 4 bytes. */
static INLINE size_t coreaudio_mic_whole_bytes(const coreaudio_mic_t *mic, size_t bytes)
{
   return bytes & ~((size_t)mic->format.mBytesPerFrame - 1);
}

static OSStatus coreaudio_mic_input_cb(void *ref,
      AudioUnitRenderActionFlags *flags, const AudioTimeStamp *ts,
      UInt32 bus, UInt32 frames, AudioBufferList *io_data)
{
   coreaudio_mic_t *mic = (coreaudio_mic_t*)ref;
   AudioBufferList list;
   size_t bytes, got = 0;
   void *span = NULL;

   (void)bus;
   (void)io_data;

   if (!mic || !retro_atomic_load_acquire_int(&mic->running))
      return noErr;

   if (!frames)
      return noErr;
   /* A replacement input can request a larger slice than at open.
    * Only the FIFO can supply storage for it. */
   if (frames > mic->max_frames_per_slice &&
         (uint64_t)frames * mic->format.mBytesPerFrame > UINT32_MAX)
      return noErr;
   bytes = (size_t)frames * mic->format.mBytesPerFrame;

   /* The entire render must fit in free storage. Only the prefix
    * published below counts toward the configured latency limit. */
   retro_spsc_write_reserve(&mic->ring, &span, bytes);
   if (!span && frames > mic->max_frames_per_slice)
      return noErr;

   list.mNumberBuffers              = 1;
   list.mBuffers[0].mNumberChannels = mic->format.mChannelsPerFrame;
   list.mBuffers[0].mDataByteSize   = (UInt32)bytes;
   list.mBuffers[0].mData           = span ? span : mic->cb_buf;

   if (AudioUnitRender(mic->unit, flags, ts, 1, frames, &list) == noErr
         && list.mBuffers[0].mData && list.mBuffers[0].mDataByteSize)
   {
      void *offered = span ? span : mic->cb_buf;
      if (list.mBuffers[0].mData != offered)
      {
         /* A returned subspan can hold only the bytes after its offset,
          * even if the unit leaves the original byte count in the list. */
         uintptr_t offset = (uintptr_t)list.mBuffers[0].mData - (uintptr_t)offered;
         if (offset < bytes)
            bytes -= offset;
      }
      got = list.mBuffers[0].mDataByteSize;
      if (got > bytes)
         got = bytes;
      got = coreaudio_mic_whole_bytes(mic, got);
      if (mic->ring.capacity != mic->ring_size)
      {
         if (mic->cached_room < got)
         {
            size_t room   = retro_spsc_write_avail(&mic->ring);
            size_t excess = mic->ring.capacity - mic->ring_size;
            mic->cached_room = room > excess ? room - excess : 0;
         }
         if (got > mic->cached_room)
            got = mic->cached_room;
         mic->cached_room -= got;
      }
   }

   if (span)
   {
      /* The unit may return a different data pointer. The reservation
       * still covers the accepted prefix, so publish it directly. */
      if (got && list.mBuffers[0].mData != span)
         memmove(span, list.mBuffers[0].mData, got);
      retro_spsc_write_end(&mic->ring, got);
   }
   else if (got)
      /* Both cursors and the physical capacity are frame aligned, so
       * even a short FIFO write accepts only complete samples. */
      got = retro_spsc_write(&mic->ring, list.mBuffers[0].mData, got);
   if (got)
      retro_eventcount_notify(&mic->park);
   /* Always noErr: an error return can stop the callbacks for good. */
   return noErr;
}

#if !TARGET_OS_IPHONE
/* --- macOS: HAL input devices ------------------------------------- */

static bool coreaudio_mic_device_has_input(AudioDeviceID id)
{
   ca_addr_t prop;
   UInt32 size        = 0;
   prop.mSelector     = kAudioDevicePropertyStreams;
   prop.mScope        = kAudioDevicePropertyScopeInput;
   prop.mElement      = CA_ELEMENT_MAIN;
   return ca_prop_size(id, &prop, &size, false) == noErr
         && size > 0;
}

/* A CFString property of a device as UTF-8; false if absent. */
static bool coreaudio_mic_device_string(AudioDeviceID id,
      UInt32 selector, char *s, size_t len)
{
   ca_addr_t prop;
   CFStringRef cf = NULL;
   UInt32 size    = sizeof(cf);
   bool ok;
   prop.mSelector = selector;
   prop.mScope    = CA_SCOPE_GLOBAL;
   prop.mElement  = CA_ELEMENT_MAIN;
   s[0]           = 0;
   if (ca_prop_get(id, &prop, &size, &cf, false) != noErr || !cf)
      return false;
   ok = CFStringGetCString(cf, s, (CFIndex)len, kCFStringEncodingUTF8) && s[0];
   CFRelease(cf);
   return ok;
}

static AudioDeviceID coreaudio_mic_default_device(void)
{
   ca_addr_t prop;
   AudioDeviceID id = CA_OBJECT_UNKNOWN;
   UInt32 size      = sizeof(id);
   prop.mSelector   = kAudioHardwarePropertyDefaultInputDevice;
   prop.mScope      = CA_SCOPE_GLOBAL;
   prop.mElement    = CA_ELEMENT_MAIN;
   if (ca_prop_get(CA_SYSTEM_OBJECT, &prop, &size, &id, false) != noErr)
      return CA_OBJECT_UNKNOWN;
   return id;
}

/* The device list stores the UID beside each name so a chosen entry
 * survives renaming; a saved setting may carry either, so the lookup
 * tries the UID first and the name second. */
static AudioDeviceID coreaudio_mic_find_device(const char *uid_or_name)
{
   UInt32 i, count = 0, inputs = 0;
   AudioDeviceID found = CA_OBJECT_UNKNOWN;
   AudioDeviceID *devices;
   char value[256];

   if (string_is_empty(uid_or_name) || string_is_equal(uid_or_name, "default"))
      return CA_OBJECT_UNKNOWN;
   if (!(devices = coreaudio_hal_devices(&count)))
      return CA_OBJECT_UNKNOWN;

   for (i = 0; i < count; i++)
   {
      AudioDeviceID id = devices[i];
      if (!coreaudio_mic_device_has_input(id))
         continue;
      if (coreaudio_mic_device_string(id, kAudioDevicePropertyDeviceUID,
               value, sizeof(value)) && string_is_equal(value, uid_or_name))
      {
         found = id;
         break;
      }
      /* Reuse the list for the name fallback; input capability was
       * already checked while looking up UIDs. */
      devices[inputs++] = id;
   }
   if (found == CA_OBJECT_UNKNOWN)
      for (i = 0; i < inputs; i++)
         if (coreaudio_mic_device_string(devices[i], kAudioDevicePropertyDeviceNameCFString,
                  value, sizeof(value)) && string_is_equal(value, uid_or_name))
         {
            found = devices[i];
            break;
         }

   free(devices);
   if (found == CA_OBJECT_UNKNOWN)
      RARCH_WARN("[CoreAudio] Input device \"%s\" not found; using the default.\n",
            uid_or_name);
   return found;
}


/* Called by the HAL on a thread of its own when the default input
 * device changes; the reconnect happens on the reader's thread. One
 * for each shape of listener the HAL has had - the newer is handed
 * the object and what changed on it, the older only the selector -
 * and both do the same thing with it. */
static OSStatus coreaudio_mic_default_listener(ca_obj_id_t obj,
      UInt32 n, const ca_addr_t *addrs, void *data)
{
   coreaudio_mic_t *mic = (coreaudio_mic_t*)data;
   (void)obj;
   (void)n;
   (void)addrs;
   if (mic)
      retro_atomic_store_release_int(&mic->device_changed, 1);
   return noErr;
}

static OSStatus coreaudio_mic_default_listener_old(UInt32 selector, void *data)
{
   coreaudio_mic_t *mic = (coreaudio_mic_t*)data;
   (void)selector;
   if (mic)
      retro_atomic_store_release_int(&mic->device_changed, 1);
   return noErr;
}

static void coreaudio_mic_listen_default(coreaudio_mic_t *mic, bool on)
{
   coreaudio_set_default_listener(kAudioHardwarePropertyDefaultInputDevice, on,
         &mic->listening_default, coreaudio_mic_default_listener,
         coreaudio_mic_default_listener_old, mic);
}

/* Move a mic that follows the default onto the new default, keeping
 * the format - and so the rate reported to the core - it opened with;
 * the unit's own converter covers any difference to the new hardware. */
static void coreaudio_mic_reconnect(coreaudio_mic_t *mic)
{
   AudioDeviceID dev;
   dev = coreaudio_mic_default_device();
   if (dev == CA_OBJECT_UNKNOWN || (dev == mic->device &&
         retro_atomic_load_acquire_int(&mic->initialized) &&
         (!mic->capture_requested || retro_atomic_load_acquire_int(&mic->running))))
      return;
   RARCH_LOG("[CoreAudio] Default input device changed; reconnecting.\n");

   if (retro_atomic_load_acquire_int(&mic->running))
      AudioOutputUnitStop(mic->unit);
   retro_atomic_store_release_int(&mic->running, 0);
   if (retro_atomic_load_acquire_int(&mic->initialized))
   {
      AudioUnitUninitialize(mic->unit);
      retro_atomic_store_release_int(&mic->initialized, 0);
   }

   /* Old input is obsolete even if configuring the new device fails.
    * This is the reader's thread; an in-flight render's unpublished
    * reservation stays valid. */
   if (mic->ring_init)
      retro_spsc_skip(&mic->ring, mic->ring.capacity);
   if (AudioUnitSetProperty(mic->unit, kAudioOutputUnitProperty_CurrentDevice,
            kAudioUnitScope_Global, 0, &dev, sizeof(dev)) != noErr)
      return;
   if (AudioUnitSetProperty(mic->unit, kAudioUnitProperty_StreamFormat,
            kAudioUnitScope_Output, 1, &mic->format, sizeof(mic->format)) != noErr)
      return;
   if (AudioUnitInitialize(mic->unit) != noErr)
      return;
   mic->device = dev;
   retro_atomic_store_release_int(&mic->initialized, 1);

   if (mic->capture_requested && AudioOutputUnitStart(mic->unit) == noErr)
      retro_atomic_store_release_int(&mic->running, 1);
}

static void coreaudio_mic_reconnect_if_changed(coreaudio_mic_t *mic)
{
   if (!retro_atomic_load_acquire_int(&mic->device_changed))
      return;
   pthread_mutex_lock(&mic->control_lock);
   retro_atomic_store_release_int(&mic->device_changed, 0);
   coreaudio_mic_reconnect(mic);
   pthread_mutex_unlock(&mic->control_lock);
}
#endif /* !TARGET_OS_IPHONE */

/* --- The driver ------------------------------------------------------ */

static void *coreaudio_mic_init(void)
{
   return calloc(1, sizeof(coreaudio_mic_driver_t));
}

static void coreaudio_mic_free(void *driver_context)
{
   coreaudio_mic_driver_t *drv = (coreaudio_mic_driver_t*)driver_context;
   if (!drv)
      return;
   /* The frontend closes every microphone first; do not leak one
    * should that ever stop being true. */
   if (drv->mic)
      coreaudio_mic_close(drv, drv->mic);
   free(drv);
}

/* A single read can return at most the logical FIFO capacity and
 * INT_MAX bytes, rounded down to complete mono int16 or float samples. */
static size_t coreaudio_mic_read_size(const coreaudio_mic_t *mic, size_t len)
{
   if (len > mic->ring_size)
      len = mic->ring_size;
   if (len > INT_MAX)
      len = INT_MAX;
   return coreaudio_mic_whole_bytes(mic, len);
}

/* Reader side: what was captured before the last stop or start goes. */
static void coreaudio_mic_retire(coreaudio_mic_t *mic)
{
   if (     retro_atomic_load_acquire_int(&mic->discard_pending)
         && retro_atomic_exchange_int(&mic->discard_pending, 0))
   {
      size_t stale = retro_atomic_load_acquire_size(&mic->discard_until)
                   - retro_atomic_load_relaxed_size(&mic->ring.tail);
      if (stale <= mic->ring.capacity)
         retro_spsc_skip(&mic->ring, stale);
   }
}

/* Sleeps until the capture fifo holds len bytes, then says how many it
 * holds. The same bounded wait coreaudio_mic_read() does - one slice of
 * the render callback's period - without the copy, so a unit that has
 * stopped delivering returns what it has and the caller comes back
 * later rather than parking here. */
static size_t coreaudio_mic_wait_readable(void *driver_context,
      void *mic_context, size_t len)
{
   coreaudio_mic_t *mic = (coreaudio_mic_t*)mic_context;
   size_t avail;

   (void)driver_context;
   if (!mic || !mic->ring_init)
      return 0;

#if !TARGET_OS_IPHONE
   /* The worker only calls read after this reports captured samples.
    * A disconnected input may never produce another one. */
   coreaudio_mic_reconnect_if_changed(mic);
#endif

   coreaudio_mic_retire(mic);
   avail = retro_spsc_read_avail(&mic->ring);
   if (avail < coreaudio_mic_read_size(mic, len))
   {
      int key = retro_eventcount_prepare_wait(&mic->park);
      size_t ready = retro_spsc_read_avail(&mic->ring);
      if (ready != avail)
      {
         retro_eventcount_cancel_wait(&mic->park);
         return ready;
      }
      retro_eventcount_commit_wait_timeout(&mic->park, key, 10000);
      avail = retro_spsc_read_avail(&mic->ring);
   }
   return avail;
}

static int coreaudio_mic_read(void *driver_context, void *mic_context,
      void *buf, size_t len)
{
   coreaudio_mic_t *mic = (coreaudio_mic_t*)mic_context;
   size_t n;

   (void)driver_context;
   if (!mic || !mic->ring_init || !buf)
      return -1;

#if !TARGET_OS_IPHONE
   coreaudio_mic_reconnect_if_changed(mic);
#endif

   len = coreaudio_mic_read_size(mic, len);
   if (!len)
      return 0;

   coreaudio_mic_retire(mic);
   n = retro_spsc_read(&mic->ring, buf, len);
   if (!n)
   {
      int key = retro_eventcount_prepare_wait(&mic->park);
      n = retro_spsc_read(&mic->ring, buf, len);
      if (n)
         retro_eventcount_cancel_wait(&mic->park);
      else
      {
         retro_eventcount_commit_wait_timeout(&mic->park, key, 10000);
         n = retro_spsc_read(&mic->ring, buf, len);
      }
   }
   return (int)n;
}

/* The next len bytes where the ring holds them, or NULL when they are
 * not all there in one piece: read() has the wait and the wrap. */
static const void *coreaudio_mic_borrow(void *mic_context, size_t len)
{
   const void *span     = NULL;
   coreaudio_mic_t *mic = (coreaudio_mic_t*)mic_context;
   if (!mic || !mic->ring_init || !len
         || len != coreaudio_mic_whole_bytes(mic, len))
      return NULL;
   coreaudio_mic_retire(mic);
   return retro_spsc_peek_span(&mic->ring, &span) >= len ? span : NULL;
}

static void coreaudio_mic_release(void *mic_context, size_t len)
{
   coreaudio_mic_t *mic = (coreaudio_mic_t*)mic_context;
   retro_spsc_read_end(&mic->ring, len);
}

static struct audio_device_list *coreaudio_mic_device_list_new(const void *driver_context)
{
#if TARGET_OS_IPHONE
   (void)driver_context;
   return NULL;
#else
   UInt32 i, count = 0;
   AudioDeviceID *devices;
   struct audio_device_list *sl;

   (void)driver_context;
   if (!(sl = audio_device_list_new()))
      return NULL;
   if (!(devices = coreaudio_hal_devices(&count)))
   {
      audio_device_list_free(sl);
      return NULL;
   }

   for (i = 0; i < count; i++)
   {
      char name[256], uid[256];
      if (!coreaudio_mic_device_has_input(devices[i]))
         continue;
      if (     !coreaudio_mic_device_string(devices[i],
                  kAudioDevicePropertyDeviceNameCFString, name, sizeof(name))
            || !coreaudio_mic_device_string(devices[i],
                  kAudioDevicePropertyDeviceUID, uid, sizeof(uid)))
         continue;
      {
         char *id = strdup(uid);
         if (id && audio_device_list_append(sl, name, 0))
            sl->entries[sl->size - 1].backend_data = id;
         else
            free(id);
      }
   }

   free(devices);
   if (!sl->size)
   {
      audio_device_list_free(sl);
      return NULL;
   }
   return sl;
#endif
}

static void coreaudio_mic_device_list_free(const void *driver_context,
      struct audio_device_list *sl)
{
   (void)driver_context;
   audio_device_list_free(sl);
}

static void *coreaudio_mic_open(void *driver_context, const char *device,
      unsigned rate, unsigned latency, unsigned *new_rate)
{
   coreaudio_mic_driver_t *drv = (coreaudio_mic_driver_t*)driver_context;
   coreaudio_mic_t *mic;
   ca_component_desc_t desc = {0};
   AURenderCallbackStruct cb;
   void *comp;
   UInt32 one = 1, zero = 0, max_frames;
   uint64_t fifo_frames;
   size_t fifo_size, scratch_bytes;

   if (!drv)
      return NULL;
   if (drv->mic)
   {
      RARCH_WARN("[CoreAudio] A microphone is already open; closing it first.\n");
      coreaudio_mic_close(drv, drv->mic);
   }
   if (!ca_cm_resolve())
      return NULL;
   if (!(mic = (coreaudio_mic_t*)calloc(1, sizeof(*mic))))
      return NULL;

   if (pthread_mutex_init(&mic->control_lock, NULL) != 0)
   {
      free(mic);
      return NULL;
   }
   retro_atomic_int_init(&mic->running, 0);
   retro_atomic_int_init(&mic->initialized, 0);
   mic->sample_rate = rate;
   if (!retro_eventcount_init(&mic->park))
      goto error;

#if TARGET_OS_IPHONE
   /* The session must be in a record category before the unit will
    * capture, and its rate is the unit's rate. Objective-C, in Cocoa. */
   {
      unsigned actual = 0;
      if (!cocoa_audio_session_begin_record(rate, &actual))
         goto error;
      if (actual)
         mic->sample_rate = actual;
   }
#else
   retro_atomic_int_init(&mic->device_changed, 0);
   mic->device = coreaudio_mic_find_device(device);
   if (mic->device == CA_OBJECT_UNKNOWN)
   {
      mic->device         = coreaudio_mic_default_device();
      mic->follow_default = true;
   }
#endif

   /* The unit: input enabled on bus 1, output disabled on bus 0. */
   desc.type         = kAudioUnitType_Output;
#if TARGET_OS_IPHONE
   desc.subtype      = kAudioUnitSubType_RemoteIO;
#else
   desc.subtype      = kAudioUnitSubType_HALOutput;
#endif
   desc.manufacturer = kAudioUnitManufacturer_Apple;
   if (!(comp = ca_cm.find_next(NULL, &desc)))
      goto error;
   if (ca_cm.open(comp, &mic->unit) != noErr || !mic->unit)
      goto error;
   if (AudioUnitSetProperty(mic->unit, kAudioOutputUnitProperty_EnableIO,
            kAudioUnitScope_Input, 1, &one, sizeof(one)) != noErr)
      goto error;
   AudioUnitSetProperty(mic->unit, kAudioOutputUnitProperty_EnableIO,
         kAudioUnitScope_Output, 0, &zero, sizeof(zero));

#if !TARGET_OS_IPHONE
   if (mic->device != CA_OBJECT_UNKNOWN
         && AudioUnitSetProperty(mic->unit, kAudioOutputUnitProperty_CurrentDevice,
            kAudioUnitScope_Global, 0, &mic->device, sizeof(mic->device)) != noErr)
   {
      RARCH_WARN("[CoreAudio] Input device %u refused; using the default.\n",
            (unsigned)mic->device);
      mic->follow_default = true;
      mic->device = CA_OBJECT_UNKNOWN;
   }
   {
      AudioDeviceID actual = CA_OBJECT_UNKNOWN;
      UInt32 size          = sizeof(actual);
      if (AudioUnitGetProperty(mic->unit, kAudioOutputUnitProperty_CurrentDevice,
               kAudioUnitScope_Global, 0, &actual, &size) == noErr)
         mic->device = actual;
   }
#endif

   /* The client format on the output side of the input bus: mono int16
    * at the device's own rate, so the unit converts nothing it need not. */
   coreaudio_mic_set_format(mic, false);
#if !TARGET_OS_IPHONE
   {
      AudioStreamBasicDescription hw = {0};
      UInt32 size = sizeof(hw);
      if (AudioUnitGetProperty(mic->unit, kAudioUnitProperty_StreamFormat,
               kAudioUnitScope_Input, 1, &hw, &size) == noErr &&
               size == sizeof(hw) && coreaudio_rate_valid(hw.mSampleRate))
      {
         mic->sample_rate         = (unsigned)hw.mSampleRate;
         mic->format.mSampleRate  = hw.mSampleRate;
      }
   }
#endif
   if (AudioUnitSetProperty(mic->unit, kAudioUnitProperty_StreamFormat,
            kAudioUnitScope_Output, 1, &mic->format, sizeof(mic->format)) != noErr)
      goto error;

#if TARGET_OS_IPHONE || (defined(MAC_OS_X_VERSION_MAX_ALLOWED) && MAC_OS_X_VERSION_MAX_ALLOWED >= 1060)
   /* Every capture pull supplies storage, either a FIFO span or our
    * wrap buffer. Ask the unit to omit its own output buffer. Units
    * that reject the hint can keep their default allocation. */
   AudioUnitSetProperty(mic->unit, kAudioUnitProperty_ShouldAllocateBuffer,
         kAudioUnitScope_Output, 1, &zero, sizeof(zero));
#endif

   cb.inputProc       = coreaudio_mic_input_cb;
   cb.inputProcRefCon = mic;
   if (AudioUnitSetProperty(mic->unit, kAudioOutputUnitProperty_SetInputCallback,
            kAudioUnitScope_Global, 0, &cb, sizeof(cb)) != noErr)
      goto error;

#if !TARGET_OS_IPHONE
   /* A short device period for the capture side. Advisory. */
   {
      UInt32 period = 256;
      AudioUnitSetProperty(mic->unit, kAudioDevicePropertyBufferFrameSize,
            kAudioUnitScope_Global, 0, &period, sizeof(period));
   }
#endif

   if (AudioUnitInitialize(mic->unit) != noErr)
      goto error;
   retro_atomic_store_release_int(&mic->initialized, 1);

   /* The render buffer, sized from what the unit may hand over per
    * slice, so the callback allocates nothing. */
   max_frames = coreaudio_max_frames_per_slice(mic->unit);
   if (!max_frames)
      max_frames = 4096;
   /* AudioBuffer.mDataByteSize must represent a complete render. */
   if ((uint64_t)max_frames * mic->format.mBytesPerFrame > UINT32_MAX)
      goto error;
   mic->max_frames_per_slice = max_frames;
   scratch_bytes = (size_t)max_frames * mic->format.mBytesPerFrame;
   /* Size the logical FIFO in complete frames. Zero latency requests
    * the default 100 ms buffer; a shorter request still fits one frame. */
   fifo_frames = (uint64_t)(latency ? latency : 100) * mic->sample_rate / 1000;
   if (!fifo_frames)
      fifo_frames = 1;
   if (fifo_frames > SIZE_MAX / mic->format.mBytesPerFrame)
      goto error;
   fifo_size = (size_t)fifo_frames * mic->format.mBytesPerFrame;
   mic->ring_size = fifo_size;
   /* A mirrored FIFO lets AudioUnitRender write a slice across the wrap.
    * The queue falls back to ordinary storage when mirroring is unavailable. */
   if (!(mic->ring_init = retro_spsc_init_mirrored(&mic->ring, fifo_size)))
      goto error;

   /* At most fifo_size bytes are published. If even a full queue leaves
    * one maximum slice free, a mirrored ring can lend every render its
    * entire destination, including across the physical wrap. */
   if (!mic->ring.mirror || mic->ring.capacity - fifo_size < scratch_bytes)
      if (!(mic->cb_buf = malloc(scratch_bytes)))
         goto error;

#if !TARGET_OS_IPHONE
   if (mic->follow_default)
      coreaudio_mic_listen_default(mic, true);
#endif

   RARCH_LOG("[CoreAudio] Microphone open: %u Hz mono %s, %u ms fifo.\n",
         mic->sample_rate, mic->use_float ? "float" : "int16", latency);
   if (new_rate)
      *new_rate = mic->sample_rate;
   drv->mic = mic;
   return mic;

error:
   RARCH_ERR("[CoreAudio] Failed to open the microphone.\n");
   /* close() takes a handle that was only partly built. */
   coreaudio_mic_close(drv, mic);
   return NULL;
}

static void coreaudio_mic_close(void *driver_context, void *mic_context)
{
   coreaudio_mic_driver_t *drv = (coreaudio_mic_driver_t*)driver_context;
   coreaudio_mic_t *mic        = (coreaudio_mic_t*)mic_context;
   if (!mic)
      return;

#if !TARGET_OS_IPHONE
   if (mic->follow_default)
      coreaudio_mic_listen_default(mic, false);
#endif
   coreaudio_mic_stop(drv, mic);

   /* Stopping does not wait for a callback in flight; disposing does,
    * so everything the callback touches outlives the dispose. */
   if (mic->unit)
   {
      if (retro_atomic_load_acquire_int(&mic->initialized))
         AudioUnitUninitialize(mic->unit);
      ca_cm.close(mic->unit);
      mic->unit = NULL;
   }
   if (mic->cb_buf)
      free(mic->cb_buf);
   if (mic->ring_init)
      retro_spsc_free(&mic->ring);
   retro_eventcount_free(&mic->park);
   pthread_mutex_destroy(&mic->control_lock);
   if (drv && drv->mic == mic)
      drv->mic = NULL;
   free(mic);
}

static bool coreaudio_mic_alive(const void *driver_context, const void *mic_context)
{
   const coreaudio_mic_t *mic = (const coreaudio_mic_t*)mic_context;
   (void)driver_context;
   /* Not whether the unit runs: a reconnect that failed is tried again
    * by the reader on the next device change, so it has to go on being
    * asked. Written by this thread alone. */
   return mic && mic->capture_requested;
}

/* The reader may be reading, or converting a span it borrowed. */
static void coreaudio_mic_discard(coreaudio_mic_t *mic)
{
   if (!mic->ring_init)
      return;
   retro_atomic_store_release_size(&mic->discard_until,
         retro_atomic_load_acquire_size(&mic->ring.head));
   retro_atomic_store_release_int(&mic->discard_pending, 1);
}

static bool coreaudio_mic_start(void *driver_context, void *mic_context)
{
   coreaudio_mic_t *mic = (coreaudio_mic_t*)mic_context;
   bool success = false;
   (void)driver_context;
   if (!mic || !mic->unit)
      return false;
   pthread_mutex_lock(&mic->control_lock);
   if (retro_atomic_load_acquire_int(&mic->initialized))
   {
      if (retro_atomic_load_acquire_int(&mic->running))
         success = true;
      else
      {
         coreaudio_mic_discard(mic);
         if (AudioOutputUnitStart(mic->unit) == noErr)
         {
            retro_atomic_store_release_int(&mic->running, 1);
            success = true;
         }
         else
            RARCH_ERR("[CoreAudio] Failed to start the microphone.\n");
      }
   }
   if (success)
      mic->capture_requested = true;
   pthread_mutex_unlock(&mic->control_lock);
   return success;
}

static bool coreaudio_mic_stop(void *driver_context, void *mic_context)
{
   coreaudio_mic_t *mic = (coreaudio_mic_t*)mic_context;
   OSStatus status = noErr;
   (void)driver_context;
   if (!mic || !mic->unit)
      return true;
   pthread_mutex_lock(&mic->control_lock);
   mic->capture_requested = false;
   if (retro_atomic_load_acquire_int(&mic->running))
   {
      status = AudioOutputUnitStop(mic->unit);
      retro_atomic_store_release_int(&mic->running, 0);
      coreaudio_mic_discard(mic);
   }
   pthread_mutex_unlock(&mic->control_lock);
   return status == noErr;
}

static bool coreaudio_mic_use_float(const void *driver_context, const void *mic_context)
{
   const coreaudio_mic_t *mic = (const coreaudio_mic_t*)mic_context;
   (void)driver_context;
   return mic && mic->use_float;
}

microphone_driver_t microphone_coreaudio = {
   coreaudio_mic_init,
   coreaudio_mic_free,
   coreaudio_mic_read,
   "coreaudio",
   coreaudio_mic_device_list_new,
   coreaudio_mic_device_list_free,
   coreaudio_mic_open,
   coreaudio_mic_close,
   coreaudio_mic_alive,
   coreaudio_mic_start,
   coreaudio_mic_stop,
   coreaudio_mic_use_float,
   coreaudio_mic_wait_readable,
   coreaudio_mic_borrow,
   coreaudio_mic_release
};
#endif /* HAVE_MICROPHONE */
