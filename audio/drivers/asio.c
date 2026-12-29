/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2024-2026 - RetroArch contributors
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
 *  with RetroArch.  If not, see <http://www.gnu.org/licenses/>.
 *
 *  ASIO audio driver — SDK-free COM-based implementation.
 *
 *  This driver accesses ASIO hardware through the COM vtable interface
 *  directly, without requiring the proprietary Steinberg ASIO SDK.
 *  All necessary types, constants, and structures are defined here
 *  from the publicly documented ASIO specification.
 *
 *  The thiscall calling convention problem (MSVC passes 'this' in ECX,
 *  GCC/MinGW passes it on the stack) is solved with inline assembly
 *  wrappers for each vtable call.
 *
 *  NOTE ON write_raw: This driver does NOT implement write_raw.
 *  RetroArch's audio rate control system works by dynamically adjusting
 *  the sinc resampler ratio each frame to keep the driver's audio buffer
 *  at ~50% saturation.  The write_raw fast path bypasses the software
 *  resampler and passes the rate_adjust parameter to the driver, which
 *  must apply it internally.  ASIO locks its sample rate at init time
 *  via ASIOSetSampleRate() and provides no mechanism to adjust it
 *  dynamically during streaming — ASIOSetSampleRate() during playback
 *  triggers a full driver reset (kAsioResetRequest).  Without dynamic
 *  rate adjustment, the audio buffer would slowly drift until it
 *  underruns or overruns, breaking A/V sync within minutes.  The
 *  software sinc resampler remains the only viable path.
 */

#ifdef HAVE_ASIO

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>

#include <boolean.h>
#include <retro_inline.h>
#include <compat/strl.h>
#include <string/stdstring.h>
#include "../device_list.h"
#include <retro_atomic.h>
#include <features/features_cpu.h>

#include "asio_convert.h"
#include "asio_ring.h"
#include <retro_spsc.h>

#include <rthreads/retro_eventcount.h>

#include "../audio_driver.h"
#include "../../verbosity.h"
#include "../../configuration.h"

/* ═══════════════════════════════════════════════════════════════════
 *  ASIO type definitions (from the public ASIO specification)
 * ═══════════════════════════════════════════════════════════════════ */

typedef long ASIOBool;
#define ASIOFalse 0L
#define ASIOTrue  1L

typedef long ASIOError;
#define ASE_OK               0L
#define ASE_SUCCESS          0x3f4847a0L
#define ASE_NotPresent      (-1000L)
#define ASE_HWMalfunction   (-999L)
#define ASE_InvalidParameter (-998L)
#define ASE_InvalidMode     (-997L)
#define ASE_SPNotAdvancing  (-996L)
#define ASE_NoClock         (-995L)
#define ASE_NoMemory        (-994L)

/* ASIOSampleType and its values, with the conversion that writes them,
 * live in asio_convert.h: pure C, tested on any host. */

typedef double ASIOSampleRate;

typedef struct ASIODriverInfo
{
   long asioVersion;
   long driverVersion;
   char name[32];
   char errorMessage[124];
   void *sysRef;
} ASIODriverInfo;

typedef struct ASIOClockSource
{
   long index;
   long associatedChannel;
   long associatedGroup;
   ASIOBool isCurrentSource;
   char name[32];
} ASIOClockSource;

typedef struct ASIOChannelInfo
{
   long channel;
   ASIOBool isInput;
   ASIOBool isActive;
   long channelGroup;
   ASIOSampleType type;
   char name[32];
} ASIOChannelInfo;

typedef struct ASIOBufferInfo
{
   ASIOBool isInput;
   long channelNum;
   void *buffers[2];
} ASIOBufferInfo;

/* The time information the driver hands the callback, laid out as the
 * SDK lays it out - this is an ABI, not an interface of ours, so the
 * field order and the widths are the SDK's and nothing here may be
 * rearranged.
 *
 * ASIOSamples and ASIOTimeStamp are 64-bit quantities that the SDK
 * carries as two 32-bit halves on Windows: asiosys.h leaves
 * NATIVE_INT64 at 0 there, so the struct form is what a Windows driver
 * writes and the struct form is what has to be read back. They are
 * recombined below rather than being declared as long long, which
 * would be the wrong size on nothing but would be the wrong LAYOUT
 * here. */
typedef struct ASIOSamples
{
   unsigned long hi;
   unsigned long lo;
} ASIOSamples;

typedef struct ASIOTimeStamp
{
   unsigned long hi;
   unsigned long lo;
} ASIOTimeStamp;

typedef struct ASIOTimeCode
{
   double        speed;
   ASIOSamples   timeCodeSamples;
   unsigned long flags;
   char          future[64];
} ASIOTimeCode;

typedef struct AsioTimeInfo
{
   double         speed;
   ASIOTimeStamp  systemTime;     /* nanoseconds */
   ASIOSamples    samplePosition;
   ASIOSampleRate sampleRate;
   unsigned long  flags;
   char           reserved[12];
} AsioTimeInfo;

typedef struct ASIOTime
{
   long         reserved[4];
   AsioTimeInfo timeInfo;
   ASIOTimeCode timeCode;
} ASIOTime;

/* The layout above is only right if a long is four bytes here, which
 * it is on Windows and is the whole reason the 64-bit fields are split
 * in two. These fail the build rather than the stream if that ever
 * stops being true - a wrong layout does not misbehave visibly, it
 * reads a driver's numbers as garbage inside a real-time callback.
 * samples/audio/asio_clock asserts the same offsets against the SDK's
 * published ones. */
typedef char asio_assert_long_is_32[(sizeof(unsigned long) == 4) ? 1 : -1];
typedef char asio_assert_timeinfo_size[(sizeof(AsioTimeInfo) == 48) ? 1 : -1];
typedef char asio_assert_samplepos_at_16[
   (offsetof(AsioTimeInfo, samplePosition) == 16) ? 1 : -1];
typedef char asio_assert_systemtime_at_8[
   (offsetof(AsioTimeInfo, systemTime) == 8) ? 1 : -1];
typedef char asio_assert_flags_at_32[
   (offsetof(AsioTimeInfo, flags) == 32) ? 1 : -1];
typedef char asio_assert_timeinfo_at_16[
   (offsetof(ASIOTime, timeInfo) == 16) ? 1 : -1];

/* AsioTimeInfo::flags. Only the two that say whether the two numbers
 * this driver wants are meaningful at all; a driver is entitled to
 * leave either unset on any given callback. */
#define kSystemTimeValid     (1UL << 0)
#define kSamplePositionValid (1UL << 1)

/* Callback function signatures */
typedef void (*asio_buffer_switch_fn)(long index, ASIOBool directProcess);
typedef void (*asio_sample_rate_changed_fn)(ASIOSampleRate sRate);
typedef long (*asio_message_fn)(long selector, long value,
      void *message, double *opt);
typedef ASIOTime *(*asio_buffer_switch_time_info_fn)(
      ASIOTime *params, long index, ASIOBool directProcess);

typedef struct ASIOCallbacks
{
   asio_buffer_switch_fn           bufferSwitch;
   asio_sample_rate_changed_fn     sampleRateDidChange;
   asio_message_fn                 asioMessage;
   asio_buffer_switch_time_info_fn bufferSwitchTimeInfo;
} ASIOCallbacks;

/* ASIOMessage selectors */
#define kAsioSelectorSupported  1L
#define kAsioEngineVersion      2L
#define kAsioResetRequest       3L
#define kAsioBufferSizeChange   4L
#define kAsioResyncRequest      5L
#define kAsioLatenciesChanged   6L
#define kAsioSupportsTimeInfo   7L

/* ═══════════════════════════════════════════════════════════════════
 *  IASIO COM vtable layout
 *
 *  ASIO drivers are COM in-process servers.  The IASIO interface
 *  inherits from IUnknown (QueryInterface, AddRef, Release) and
 *  adds the ASIO methods in a fixed vtable order.
 *
 *  On MSVC, these use __thiscall (this in ECX).
 *  On GCC/MinGW, we must call through inline asm wrappers.
 * ═══════════════════════════════════════════════════════════════════ */

/* Vtable slot indices (after IUnknown's 3 slots) */
#define CYCLED_VTABLE_OFFSET 3
enum iasio_vtable_index
{
   CYCLED_IASIO_INIT = 0,           /* ASIOBool init(void *sysHandle) */
   CYCLED_IASIO_GET_DRIVER_NAME,     /* void getDriverName(char *name) */
   CYCLED_IASIO_GET_DRIVER_VERSION,  /* long getDriverVersion() */
   CYCLED_IASIO_GET_ERROR_MESSAGE,   /* void getErrorMessage(char *str) */
   CYCLED_IASIO_START,               /* ASIOError start() */
   CYCLED_IASIO_STOP,                /* ASIOError stop() */
   CYCLED_IASIO_GET_CHANNELS,        /* ASIOError getChannels(long*, long*) */
   CYCLED_IASIO_GET_LATENCIES,       /* ASIOError getLatencies(long*, long*) */
   CYCLED_IASIO_GET_BUFFER_SIZE,     /* ASIOError getBufferSize(long*, long*, long*, long*) */
   CYCLED_IASIO_CAN_SAMPLE_RATE,     /* ASIOError canSampleRate(ASIOSampleRate) */
   CYCLED_IASIO_GET_SAMPLE_RATE,     /* ASIOError getSampleRate(ASIOSampleRate*) */
   CYCLED_IASIO_SET_SAMPLE_RATE,     /* ASIOError setSampleRate(ASIOSampleRate) */
   CYCLED_IASIO_GET_CLOCK_SOURCES,   /* ASIOError getClockSources(ASIOClockSource*, long*) */
   CYCLED_IASIO_SET_CLOCK_SOURCE,    /* ASIOError setClockSource(long) */
   CYCLED_IASIO_GET_SAMPLE_POSITION, /* ASIOError getSamplePosition(int64*, int64*) */
   CYCLED_IASIO_GET_CHANNEL_INFO,    /* ASIOError getChannelInfo(ASIOChannelInfo*) */
   CYCLED_IASIO_CREATE_BUFFERS,      /* ASIOError createBuffers(ASIOBufferInfo*, long, long, ASIOCallbacks*) */
   CYCLED_IASIO_DISPOSE_BUFFERS,     /* ASIOError disposeBuffers() */
   CYCLED_IASIO_CONTROL_PANEL,       /* ASIOError controlPanel() */
   CYCLED_IASIO_FUTURE,              /* ASIOError future(long, void*) */
   CYCLED_IASIO_OUTPUT_READY         /* ASIOError outputReady() */
};

/* ═══════════════════════════════════════════════════════════════════
 *  Thiscall wrappers for GCC/MinGW
 *
 *  ASIO COM objects use MSVC's __thiscall convention: 'this' is
 *  passed in ECX, all other args on the stack right-to-left.
 *  GCC doesn't support __thiscall natively, so we use inline asm
 *  to load ECX before calling through the vtable.
 *
 *  For x86_64 (64-bit), Windows uses a uniform calling convention
 *  where 'this' is the first arg in RCX — no special handling needed.
 * ═══════════════════════════════════════════════════════════════════ */

/* Get a vtable function pointer from a COM interface */
#define IASIO_VTBL(iface, idx) \
   (((void **)(*(void **)(iface)))[CYCLED_VTABLE_OFFSET + (idx)])

/* Cast a void* vtable slot to a typed function pointer.
 * Direct (fntype)void_ptr is forbidden by ISO C (-Wpedantic).
 * Going through memcpy is the standards-blessed workaround
 * that all compilers optimize to a no-op. */
#define IASIO_CALL(fntype, iface, idx) \
   (*(fntype *)&(((void **)(*(void **)(iface)))[CYCLED_VTABLE_OFFSET + (idx)]))

#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
/* ── 64-bit (x86_64 and ARM64, both MSVC and GCC/MinGW/Clang) ──
 * Windows x64 and ARM64 both use a single unified calling convention
 * — 'this' goes as the first argument (RCX on x64, X0 on ARM64).
 * No special handling needed. */

typedef ASIOBool  (__cdecl *iasio_init_fn)(void *this_, void *sysHandle);
typedef void      (__cdecl *iasio_get_str_fn)(void *this_, char *str);
typedef long      (__cdecl *iasio_get_long_fn)(void *this_);
typedef ASIOError (__cdecl *iasio_no_arg_fn)(void *this_);
typedef ASIOError (__cdecl *iasio_get_channels_fn)(void *this_, long *, long *);
typedef ASIOError (__cdecl *iasio_get_buffer_size_fn)(void *this_, long *, long *, long *, long *);
typedef ASIOError (__cdecl *iasio_sample_rate_fn)(void *this_, ASIOSampleRate);
typedef ASIOError (__cdecl *iasio_get_sample_rate_fn)(void *this_, ASIOSampleRate *);
typedef ASIOError (__cdecl *iasio_get_channel_info_fn)(void *this_, ASIOChannelInfo *);
typedef ASIOError (__cdecl *iasio_create_buffers_fn)(void *this_, ASIOBufferInfo *, long, long, ASIOCallbacks *);
typedef ASIOError (__cdecl *iasio_set_long_fn)(void *this_, long);
typedef ASIOError (__cdecl *iasio_future_fn)(void *this_, long, void *);

#define ASIO_CALL_INIT(iface, sysHandle) \
   IASIO_CALL(iasio_init_fn, iface, CYCLED_IASIO_INIT)(iface, sysHandle)
#define ASIO_CALL_GET_DRIVER_NAME(iface, name) \
   IASIO_CALL(iasio_get_str_fn, iface, CYCLED_IASIO_GET_DRIVER_NAME)(iface, name)
#define ASIO_CALL_GET_DRIVER_VERSION(iface) \
   IASIO_CALL(iasio_get_long_fn, iface, CYCLED_IASIO_GET_DRIVER_VERSION)(iface)
#define ASIO_CALL_GET_ERROR_MESSAGE(iface, msg) \
   IASIO_CALL(iasio_get_str_fn, iface, CYCLED_IASIO_GET_ERROR_MESSAGE)(iface, msg)
#define ASIO_CALL_START(iface) \
   IASIO_CALL(iasio_no_arg_fn, iface, CYCLED_IASIO_START)(iface)
#define ASIO_CALL_STOP(iface) \
   IASIO_CALL(iasio_no_arg_fn, iface, CYCLED_IASIO_STOP)(iface)
#define ASIO_CALL_GET_CHANNELS(iface, inp, outp) \
   IASIO_CALL(iasio_get_channels_fn, iface, CYCLED_IASIO_GET_CHANNELS)(iface, inp, outp)
#define ASIO_CALL_GET_LATENCIES(iface, inp, outp) \
   IASIO_CALL(iasio_get_channels_fn, iface, CYCLED_IASIO_GET_LATENCIES)(iface, inp, outp)
#define ASIO_CALL_GET_BUFFER_SIZE(iface, a, b, c, d) \
   IASIO_CALL(iasio_get_buffer_size_fn, iface, CYCLED_IASIO_GET_BUFFER_SIZE)(iface, a, b, c, d)
#define ASIO_CALL_CAN_SAMPLE_RATE(iface, r) \
   IASIO_CALL(iasio_sample_rate_fn, iface, CYCLED_IASIO_CAN_SAMPLE_RATE)(iface, r)
#define ASIO_CALL_GET_SAMPLE_RATE(iface, r) \
   IASIO_CALL(iasio_get_sample_rate_fn, iface, CYCLED_IASIO_GET_SAMPLE_RATE)(iface, r)
#define ASIO_CALL_SET_SAMPLE_RATE(iface, r) \
   IASIO_CALL(iasio_sample_rate_fn, iface, CYCLED_IASIO_SET_SAMPLE_RATE)(iface, r)
#define ASIO_CALL_GET_CHANNEL_INFO(iface, ci) \
   IASIO_CALL(iasio_get_channel_info_fn, iface, CYCLED_IASIO_GET_CHANNEL_INFO)(iface, ci)
#define ASIO_CALL_CREATE_BUFFERS(iface, bi, nc, bs, cb) \
   IASIO_CALL(iasio_create_buffers_fn, iface, CYCLED_IASIO_CREATE_BUFFERS)(iface, bi, nc, bs, cb)
#define ASIO_CALL_DISPOSE_BUFFERS(iface) \
   IASIO_CALL(iasio_no_arg_fn, iface, CYCLED_IASIO_DISPOSE_BUFFERS)(iface)
#define ASIO_CALL_CONTROL_PANEL(iface) \
   IASIO_CALL(iasio_no_arg_fn, iface, CYCLED_IASIO_CONTROL_PANEL)(iface)
#define ASIO_CALL_OUTPUT_READY(iface) \
   IASIO_CALL(iasio_no_arg_fn, iface, CYCLED_IASIO_OUTPUT_READY)(iface)
#define ASIO_CALL_RELEASE(iface) \
   (*(iasio_no_arg_fn *)&(((void **)(*(void **)(iface)))[2]))(iface)

#elif defined(_MSC_VER) && defined(_M_IX86)
/* ── 32-bit MSVC ──
 * MSVC natively supports __thiscall, so we can use it directly
 * in the function pointer typedefs. */

typedef ASIOBool  (__thiscall *iasio_init_fn)(void *this_, void *sysHandle);
typedef void      (__thiscall *iasio_get_str_fn)(void *this_, char *str);
typedef long      (__thiscall *iasio_get_long_fn)(void *this_);
typedef ASIOError (__thiscall *iasio_no_arg_fn)(void *this_);
typedef ASIOError (__thiscall *iasio_get_channels_fn)(void *this_, long *, long *);
typedef ASIOError (__thiscall *iasio_get_buffer_size_fn)(void *this_, long *, long *, long *, long *);
typedef ASIOError (__thiscall *iasio_sample_rate_fn)(void *this_, ASIOSampleRate);
typedef ASIOError (__thiscall *iasio_get_sample_rate_fn)(void *this_, ASIOSampleRate *);
typedef ASIOError (__thiscall *iasio_get_channel_info_fn)(void *this_, ASIOChannelInfo *);
typedef ASIOError (__thiscall *iasio_create_buffers_fn)(void *this_, ASIOBufferInfo *, long, long, ASIOCallbacks *);
typedef ASIOError (__thiscall *iasio_set_long_fn)(void *this_, long);
typedef ASIOError (__thiscall *iasio_future_fn)(void *this_, long, void *);

#define ASIO_CALL_INIT(iface, sysHandle) \
   ((iasio_init_fn)IASIO_VTBL(iface, CYCLED_IASIO_INIT))(iface, sysHandle)
#define ASIO_CALL_GET_DRIVER_NAME(iface, name) \
   ((iasio_get_str_fn)IASIO_VTBL(iface, CYCLED_IASIO_GET_DRIVER_NAME))(iface, name)
#define ASIO_CALL_GET_DRIVER_VERSION(iface) \
   ((iasio_get_long_fn)IASIO_VTBL(iface, CYCLED_IASIO_GET_DRIVER_VERSION))(iface)
#define ASIO_CALL_GET_ERROR_MESSAGE(iface, msg) \
   ((iasio_get_str_fn)IASIO_VTBL(iface, CYCLED_IASIO_GET_ERROR_MESSAGE))(iface, msg)
#define ASIO_CALL_START(iface) \
   ((iasio_no_arg_fn)IASIO_VTBL(iface, CYCLED_IASIO_START))(iface)
#define ASIO_CALL_STOP(iface) \
   ((iasio_no_arg_fn)IASIO_VTBL(iface, CYCLED_IASIO_STOP))(iface)
#define ASIO_CALL_GET_CHANNELS(iface, inp, outp) \
   ((iasio_get_channels_fn)IASIO_VTBL(iface, CYCLED_IASIO_GET_CHANNELS))(iface, inp, outp)
#define ASIO_CALL_GET_LATENCIES(iface, inp, outp) \
   ((iasio_get_channels_fn)IASIO_VTBL(iface, CYCLED_IASIO_GET_LATENCIES))(iface, inp, outp)
#define ASIO_CALL_GET_BUFFER_SIZE(iface, a, b, c, d) \
   ((iasio_get_buffer_size_fn)IASIO_VTBL(iface, CYCLED_IASIO_GET_BUFFER_SIZE))(iface, a, b, c, d)
#define ASIO_CALL_CAN_SAMPLE_RATE(iface, r) \
   ((iasio_sample_rate_fn)IASIO_VTBL(iface, CYCLED_IASIO_CAN_SAMPLE_RATE))(iface, r)
#define ASIO_CALL_GET_SAMPLE_RATE(iface, r) \
   ((iasio_get_sample_rate_fn)IASIO_VTBL(iface, CYCLED_IASIO_GET_SAMPLE_RATE))(iface, r)
#define ASIO_CALL_SET_SAMPLE_RATE(iface, r) \
   ((iasio_sample_rate_fn)IASIO_VTBL(iface, CYCLED_IASIO_SET_SAMPLE_RATE))(iface, r)
#define ASIO_CALL_GET_CHANNEL_INFO(iface, ci) \
   ((iasio_get_channel_info_fn)IASIO_VTBL(iface, CYCLED_IASIO_GET_CHANNEL_INFO))(iface, ci)
#define ASIO_CALL_CREATE_BUFFERS(iface, bi, nc, bs, cb) \
   ((iasio_create_buffers_fn)IASIO_VTBL(iface, CYCLED_IASIO_CREATE_BUFFERS))(iface, bi, nc, bs, cb)
#define ASIO_CALL_DISPOSE_BUFFERS(iface) \
   ((iasio_no_arg_fn)IASIO_VTBL(iface, CYCLED_IASIO_DISPOSE_BUFFERS))(iface)
#define ASIO_CALL_CONTROL_PANEL(iface) \
   ((iasio_no_arg_fn)IASIO_VTBL(iface, CYCLED_IASIO_CONTROL_PANEL))(iface)
#define ASIO_CALL_OUTPUT_READY(iface) \
   ((iasio_no_arg_fn)IASIO_VTBL(iface, CYCLED_IASIO_OUTPUT_READY))(iface)
#define ASIO_CALL_RELEASE(iface) \
   ((iasio_no_arg_fn)(((void **)(*(void **)(iface)))[2]))(iface)

#elif defined(__i386__) && !defined(_MSC_VER)
/* ── 32-bit GCC/MinGW ──
 * GCC doesn't support __thiscall.  Must use inline asm wrappers
 * to load 'this' into ECX before each vtable call. */

static INLINE ASIOBool asio_thiscall_init(void *iface, void *sysHandle)
{
   ASIOBool ret;
   void *fn = IASIO_VTBL(iface, CYCLED_IASIO_INIT);
   __asm__ __volatile__ (
      "pushl %2\n\t"
      "movl  %1, %%ecx\n\t"
      "call  *%3\n\t"
      : "=a"(ret)
      : "r"(iface), "r"(sysHandle), "r"(fn)
      : "ecx", "edx", "memory"
   );
   return ret;
}

static INLINE void asio_thiscall_get_str(void *iface, int idx, char *str)
{
   void *fn = IASIO_VTBL(iface, idx);
   __asm__ __volatile__ (
      "pushl %1\n\t"
      "movl  %0, %%ecx\n\t"
      "call  *%2\n\t"
      :
      : "r"(iface), "r"(str), "r"(fn)
      : "eax", "ecx", "edx", "memory"
   );
}

static INLINE long asio_thiscall_get_long(void *iface, int idx)
{
   long ret;
   void *fn = IASIO_VTBL(iface, idx);
   __asm__ __volatile__ (
      "movl %1, %%ecx\n\t"
      "call *%2\n\t"
      : "=a"(ret)
      : "r"(iface), "r"(fn)
      : "ecx", "edx", "memory"
   );
   return ret;
}

static INLINE ASIOError asio_thiscall_no_arg(void *iface, int idx)
{
   ASIOError ret;
   void *fn = IASIO_VTBL(iface, idx);
   __asm__ __volatile__ (
      "movl %1, %%ecx\n\t"
      "call *%2\n\t"
      : "=a"(ret)
      : "r"(iface), "r"(fn)
      : "ecx", "edx", "memory"
   );
   return ret;
}

static INLINE ASIOError asio_thiscall_two_longs(void *iface, int idx,
      long *a, long *b)
{
   ASIOError ret;
   void *fn = IASIO_VTBL(iface, idx);
   __asm__ __volatile__ (
      "pushl %3\n\t"
      "pushl %2\n\t"
      "movl  %1, %%ecx\n\t"
      "call  *%4\n\t"
      : "=a"(ret)
      : "r"(iface), "r"(a), "r"(b), "r"(fn)
      : "ecx", "edx", "memory"
   );
   return ret;
}

static INLINE ASIOError asio_thiscall_four_longs(void *iface, int idx,
      long *a, long *b, long *c, long *d)
{
   ASIOError ret;
   void *fn = IASIO_VTBL(iface, idx);
   /* Store args in a local array so asm only needs 2 register inputs
    * (this + fn).  Avoids "impossible constraints" on i686 where GCC
    * cannot allocate 6 simultaneous register operands. */
   void *args[4];
   args[0] = (void *)a;
   args[1] = (void *)b;
   args[2] = (void *)c;
   args[3] = (void *)d;
   __asm__ __volatile__ (
      "pushl 12(%2)\n\t"    /* args[3] = d */
      "pushl  8(%2)\n\t"    /* args[2] = c */
      "pushl  4(%2)\n\t"    /* args[1] = b */
      "pushl   (%2)\n\t"    /* args[0] = a */
      "movl  %1, %%ecx\n\t"
      "call  *%3\n\t"
      : "=a"(ret)
      : "r"(iface), "r"(args), "r"(fn)
      : "ecx", "edx", "memory"
   );
   return ret;
}

/* ASIOSampleRate is a double — passed on the FPU stack or as two
 * 32-bit words on the regular stack depending on the driver.
 * Most drivers expect it as a 64-bit value pushed onto the stack. */
static INLINE ASIOError asio_thiscall_set_sample_rate(void *iface,
      int idx, ASIOSampleRate rate)
{
   ASIOError ret;
   void *fn = IASIO_VTBL(iface, idx);
   __asm__ __volatile__ (
      "subl  $8, %%esp\n\t"
      "fldl  %2\n\t"
      "fstpl (%%esp)\n\t"
      "movl  %1, %%ecx\n\t"
      "call  *%3\n\t"
      : "=a"(ret)
      : "r"(iface), "m"(rate), "r"(fn)
      : "ecx", "edx", "memory", "st"
   );
   return ret;
}

static INLINE ASIOError asio_thiscall_get_sample_rate(void *iface,
      int idx, ASIOSampleRate *rate)
{
   ASIOError ret;
   void *fn = IASIO_VTBL(iface, idx);
   __asm__ __volatile__ (
      "pushl %2\n\t"
      "movl  %1, %%ecx\n\t"
      "call  *%3\n\t"
      : "=a"(ret)
      : "r"(iface), "r"(rate), "r"(fn)
      : "ecx", "edx", "memory"
   );
   return ret;
}

static INLINE ASIOError asio_thiscall_get_channel_info(void *iface,
      ASIOChannelInfo *ci)
{
   ASIOError ret;
   void *fn = IASIO_VTBL(iface, CYCLED_IASIO_GET_CHANNEL_INFO);
   __asm__ __volatile__ (
      "pushl %2\n\t"
      "movl  %1, %%ecx\n\t"
      "call  *%3\n\t"
      : "=a"(ret)
      : "r"(iface), "r"(ci), "r"(fn)
      : "ecx", "edx", "memory"
   );
   return ret;
}

static INLINE ASIOError asio_thiscall_create_buffers(void *iface,
      ASIOBufferInfo *bi, long nc, long bs, ASIOCallbacks *cb)
{
   ASIOError ret;
   void *fn = IASIO_VTBL(iface, CYCLED_IASIO_CREATE_BUFFERS);
   /* Store args in a local array — same register-pressure fix as
    * asio_thiscall_four_longs above. */
   void *args[4];
   args[0] = (void *)bi;
   args[1] = (void *)(intptr_t)nc;
   args[2] = (void *)(intptr_t)bs;
   args[3] = (void *)cb;
   __asm__ __volatile__ (
      "pushl 12(%2)\n\t"    /* args[3] = cb */
      "pushl  8(%2)\n\t"    /* args[2] = bs */
      "pushl  4(%2)\n\t"    /* args[1] = nc */
      "pushl   (%2)\n\t"    /* args[0] = bi */
      "movl  %1, %%ecx\n\t"
      "call  *%3\n\t"
      : "=a"(ret)
      : "r"(iface), "r"(args), "r"(fn)
      : "ecx", "edx", "memory"
   );
   return ret;
}

static INLINE void asio_thiscall_release(void *iface)
{
   void *fn = ((void **)(*(void **)(iface)))[2]; /* IUnknown::Release */
   __asm__ __volatile__ (
      "movl %0, %%ecx\n\t"
      "call *%1\n\t"
      :
      : "r"(iface), "r"(fn)
      : "eax", "ecx", "edx", "memory"
   );
}

#define ASIO_CALL_INIT(iface, sh)           asio_thiscall_init(iface, sh)
#define ASIO_CALL_GET_DRIVER_NAME(iface, n) asio_thiscall_get_str(iface, CYCLED_IASIO_GET_DRIVER_NAME, n)
#define ASIO_CALL_GET_DRIVER_VERSION(iface) asio_thiscall_get_long(iface, CYCLED_IASIO_GET_DRIVER_VERSION)
#define ASIO_CALL_GET_ERROR_MESSAGE(iface, m) asio_thiscall_get_str(iface, CYCLED_IASIO_GET_ERROR_MESSAGE, m)
#define ASIO_CALL_START(iface)              asio_thiscall_no_arg(iface, CYCLED_IASIO_START)
#define ASIO_CALL_STOP(iface)               asio_thiscall_no_arg(iface, CYCLED_IASIO_STOP)
#define ASIO_CALL_GET_CHANNELS(iface, i, o) asio_thiscall_two_longs(iface, CYCLED_IASIO_GET_CHANNELS, i, o)
#define ASIO_CALL_GET_LATENCIES(iface, i, o) asio_thiscall_two_longs(iface, CYCLED_IASIO_GET_LATENCIES, i, o)
#define ASIO_CALL_GET_BUFFER_SIZE(iface, a, b, c, d) asio_thiscall_four_longs(iface, CYCLED_IASIO_GET_BUFFER_SIZE, a, b, c, d)
#define ASIO_CALL_CAN_SAMPLE_RATE(iface, r) asio_thiscall_set_sample_rate(iface, CYCLED_IASIO_CAN_SAMPLE_RATE, r)
#define ASIO_CALL_GET_SAMPLE_RATE(iface, r) asio_thiscall_get_sample_rate(iface, CYCLED_IASIO_GET_SAMPLE_RATE, r)
#define ASIO_CALL_SET_SAMPLE_RATE(iface, r) asio_thiscall_set_sample_rate(iface, CYCLED_IASIO_SET_SAMPLE_RATE, r)
#define ASIO_CALL_GET_CHANNEL_INFO(iface, ci) asio_thiscall_get_channel_info(iface, ci)
#define ASIO_CALL_CREATE_BUFFERS(iface, bi, nc, bs, cb) asio_thiscall_create_buffers(iface, bi, nc, bs, cb)
#define ASIO_CALL_DISPOSE_BUFFERS(iface)    asio_thiscall_no_arg(iface, CYCLED_IASIO_DISPOSE_BUFFERS)
#define ASIO_CALL_CONTROL_PANEL(iface)     asio_thiscall_no_arg(iface, CYCLED_IASIO_CONTROL_PANEL)
#define ASIO_CALL_OUTPUT_READY(iface)       asio_thiscall_no_arg(iface, CYCLED_IASIO_OUTPUT_READY)
#define ASIO_CALL_RELEASE(iface)            asio_thiscall_release(iface)

#else
#error "Unsupported architecture for ASIO driver"
#endif

/* ═══════════════════════════════════════════════════════════════════
 *  Registry-based driver enumeration
 * ═══════════════════════════════════════════════════════════════════ */

/* The ring room set aside for the frontend's whole-pass handover
 * (ra_asio_set_pass_bytes): a core frame of audio at 30 Hz, 48 kHz */
#define ASIO_PASS_FRAMES 1600
#define ASIO_MAX_DRIVERS     32
#define ASIO_REG_PATH        "SOFTWARE\\ASIO"

typedef struct asio_driver_entry
{
   char name[64];
   CLSID clsid;
} asio_driver_entry_t;

/* Enumerate installed ASIO drivers from the registry.
 * Returns number of drivers found, up to max_entries. */
static int asio_enumerate_drivers(asio_driver_entry_t *entries,
      int max_entries)
{
   HKEY asio_key;
   int count = 0;
   LONG rc;

   rc = RegOpenKeyExA(HKEY_LOCAL_MACHINE, ASIO_REG_PATH,
         0, KEY_READ, &asio_key);
   if (rc != ERROR_SUCCESS)
      return 0;

   for (count = 0; count < max_entries; count++)
   {
      char sub_name[128];
      DWORD sub_name_len = sizeof(sub_name);
      HKEY sub_key;
      char clsid_str[64];
      DWORD clsid_len = sizeof(clsid_str);
      wchar_t clsid_w[64];

      rc = RegEnumKeyExA(asio_key, count, sub_name, &sub_name_len,
            NULL, NULL, NULL, NULL);
      if (rc != ERROR_SUCCESS)
         break;

      rc = RegOpenKeyExA(asio_key, sub_name, 0, KEY_READ, &sub_key);
      if (rc != ERROR_SUCCESS)
         continue;

      rc = RegQueryValueExA(sub_key, "CLSID", NULL, NULL,
            (LPBYTE)clsid_str, &clsid_len);
      RegCloseKey(sub_key);

      if (rc != ERROR_SUCCESS)
         continue;

      /* Convert CLSID string to GUID */
      MultiByteToWideChar(CP_ACP, 0, clsid_str, -1, clsid_w, 64);
      if (FAILED(CLSIDFromString(clsid_w, &entries[count].clsid)))
         continue;

      strlcpy(entries[count].name, sub_name,
            sizeof(entries[count].name));
   }

   RegCloseKey(asio_key);
   return count;
}

/* Load an ASIO driver COM object by CLSID.
 * Note: ASIO uses the CLSID as both the class ID and the interface ID. */
static void *asio_load_driver(const CLSID *clsid)
{
   void *iface = NULL;
   /* In C, REFCLSID/REFIID (CoCreateInstance's 1st and 4th args) are
    * 'const IID *'; in C++ they are 'const IID &'. ASIO uses the CLSID
    * as both the class ID and the interface ID, so pass the same GUID
    * for both, dereferencing under CXX_BUILD. */
#ifdef __cplusplus
   HRESULT hr  = CoCreateInstance(*clsid, NULL,
         CLSCTX_INPROC_SERVER, *clsid, &iface);
#else
   HRESULT hr  = CoCreateInstance(clsid, NULL,
         CLSCTX_INPROC_SERVER, clsid, &iface);
#endif
   if (FAILED(hr))
      return NULL;
   return iface;
}

/* ═══════════════════════════════════════════════════════════════════
 *  Driver state and globals
 * ═══════════════════════════════════════════════════════════════════ */

typedef struct ra_asio
{
   void              *iasio;        /* COM interface pointer */
   /* Lock-free SPSC ring buffer between asio_write (producer, main
    * thread) and asio_cb_buffer_switch (consumer, ASIO callback
    * thread).  Pre-port this used fifo_buffer_t with no surrounding
    * lock, which was a real cross-thread race on first/end -- see
    * commit message.  retro_spsc_t is the SPSC primitive designed
    * for this exact pattern: lock-free (avoiding the priority-
    * inversion concern of locking from a real-time audio callback),
    * acquire/release ordering on the cursors, single-producer /
    * single-consumer enforced by the type contract.
    *
    * Embedded by value (not via pointer) so the lifetime exactly
    * tracks ra_asio_t.  Initialised with retro_spsc_init in
    * ra_asio_init / ra_asio_init_via_persistent and freed with
    * retro_spsc_free in the corresponding teardown paths.  The
    * `ring_initialized` flag below distinguishes "never-initialised"
    * from "init succeeded" so cleanup paths know whether to call
    * retro_spsc_free.  retro_spsc_t doesn't carry that bit
    * internally because most callers know their own lifecycle. */
   retro_spsc_t       ring;
   bool               ring_initialized;
   /* Only the bounded wait a full ring puts the writer into; the ring
    * is a retro_spsc and the callback is a real-time one that must not
    * take a lock, so a lock here could never have guarded the
    * predicate - which is exactly the window asio_write() describes.
    * prepare_wait registers before the re-check, so a callback that
    * drains from that point on cannot be slept through. */
   retro_eventcount_t park;
   /* The raw ring room a parked wait_writable() needs, 0 for any: the
    * buffer switch notifies only once it is there, so a writer waiting
    * for a pass is not woken at every period to find too little. */
   retro_atomic_size_t park_want;
#ifdef HAVE_MICROPHONE
   ASIOSampleType     capture_type;
   long               capture_channel;
   ASIOBufferInfo     buf_info[9];  /* outputs followed by the mono input */
#else
   ASIOBufferInfo     buf_info[8];
#endif
   unsigned           channels;     /* how many of them: the layout's */
   uint32_t           layout;       /* the frontend's mask across them */
   /* Deinterleave scratch, owned by the consumer (ASIO callback).
    * One bulk retro_spsc_read per callback lands here and the format
    * conversion below reads out of it, instead of taking the ring's
    * cursors once per frame.  Sized for buffer_frames stereo float
    * frames; allocated once buffer_frames is known in ra_asio_init and
    * kept across park/reclaim, since the ASIO buffer size is fixed by
    * the driver for the lifetime of the COM object. */
   float             *scratch;
   ASIOSampleType     sample_type;
   long               buffer_frames;
   /* ASIOGetLatencies' output figure, in frames, once buffers exist:
    * the device stage behind the ring. Zero until then, and the ring
    * is sized from two periods instead. */
   long               output_latency;
   /* Whether ASIOOutputReady() returned ASE_OK when probed after the
    * buffers were created; the callback calls it only then. */
   bool               output_ready_supported;
   /* Whether the last period ended in silence for want of audio, so
    * the next audio is faded in. Callback thread only. */
   bool               last_underran;
   /* Periods that ended in silence for want of audio: one atomic add
    * on that path, read by the frontend's overlay. */
   retro_atomic_size_t underruns;

   /* The device clock, measured from the driver's own time information
    * rather than from when its callbacks happened to arrive.
    *
    * A callback timestamp carries the OS's scheduling jitter; the
    * sample position and system time the driver reports do not, so the
    * ratio between them over a long window is a much cleaner reading
    * of what the hardware clock is actually doing. The anchors are
    * touched only by the callback thread and need no synchronisation.
    * The result is published as one int - parts per million against
    * the nominal rate - because a single aligned word is the only
    * thing that can be handed across cheaply and correctly, and
    * because ppm is what the WASAPI overlay already reports. */
   uint64_t            clk_anchor_pos;
   uint64_t            clk_anchor_ns;
   int                 clk_have_anchor;
   /* A least-squares fit of sample position against system time, taken
    * over every callback rather than between two of them.
    *
    * Two points cannot do this: whatever noise sits on the anchor's
    * timestamp is divided by the window and appears in the answer as
    * drift, so half a millisecond on the anchor is fifty parts per
    * million at a ten-second window - larger than the drift being
    * looked for. A fit over every observation has no privileged point
    * for the noise to hide in.
    *
    * The sums are kept in seconds and samples relative to the anchor,
    * not in raw nanoseconds: a fit on numbers of the order 1e10 loses
    * the answer to cancellation when the squares are subtracted. */
   double              clk_sx;
   double              clk_sy;
   double              clk_sxx;
   double              clk_sxy;
   double              clk_n;
   retro_atomic_int_t  clk_ppm;   /* AUDIO_CLOCK_PPM_NONE until known */
   /* Frames the device has taken: a period per callback, silence
    * included. Written by the callback thread, read by the writer, so
    * atomic: an aligned word is what the machine will not tear, which
    * is not the same as the language allowing the unsynchronised pair
    * - and the underrun counter beside it is already atomic for the
    * same reason. */
   retro_atomic_size_t consumed;
   /* The frontend's reinit latch, taken on the main thread at init.
    * The ASIO callbacks run on the driver's own thread, where reaching
    * for a frontend singleton is the thing the worker-read audit
    * exists to catch; wasapi captures the same pointer at
    * sthread_create. */
   retro_atomic_int_t *reinit_request;
   /* Set by the message callback on kAsioResetRequest or
    * kAsioBufferSizeChange: the buffers are to be disposed and created
    * anew - the driver's preferred size may have changed - when the
    * frontend reinitialises audio, which the same callback requests. */
   retro_atomic_int_t rebuild_pending;
   /* Set by kAsioLatenciesChanged: the writer re-reads the latencies on
    * its own thread, which owns the COM apartment, and logs them. The
    * ring keeps its size until the next reinit; rate control absorbs
    * the change meanwhile. */
   retro_atomic_int_t latencies_changed;
   /* The device's output count, and the first of the two outputs the
    * buffers were created on: the audio_asio_output_channel setting,
    * clamped to the device. */
   long               out_channels;
   long               out_left;
   size_t             ring_size;
   /* Room the writer may use past ring_size, for the frontend's whole
    * pass at once (ra_asio_set_pass_bytes); set and read by the writer,
    * the ring's producer, only. Left out of write_avail(). */
   retro_atomic_size_t ring_pass_room;
   unsigned           sample_rate;
   /* Read by asio_cb_buffer_switch() on the driver's realtime thread
    * and written from the main thread; shutdown is also written from
    * the driver thread by asio_cb_message(). volatile carries no
    * ordering under MSVC /volatile:iso, which is what ARM64 builds
    * get, so state it explicitly like everything else this callback
    * touches. */
   retro_atomic_int_t shutdown;
   retro_atomic_int_t is_paused;
   bool               nonblock;
   bool               com_initialized;
   bool               buffers_created;
   /* The driver the settings asked for when this one was opened */
   char               device[64];
   /* ra_asio_lost()'s, on the main thread */
   size_t             lost_consumed;
   unsigned           lost_polls;
   bool               stale; /* not to be reused: see ra_asio_free() */
} ra_asio_t;

/* The device stage behind the ring, in frames: what ASIOGetLatencies
 * reports for output once buffers exist - a native driver says about
 * two periods, ASIO4ALL the WDM-KS pipeline it wraps, several times
 * that - or two periods until it has been asked. */
static size_t asio_device_frames(const ra_asio_t *ad)
{
   if (ad->output_latency > 0)
      return (size_t)ad->output_latency;
   return (size_t)ad->buffer_frames * 2;
}

/* Frames for the ring: the setting less the device stage, floored as
 * asio_ring.h says. retro_spsc rounds the result up to a power of two;
 * asio_size_ring() below keeps the size asked for. */
static size_t asio_ring_frames(const ra_asio_t *ad, unsigned latency)
{
   return asio_ring_frames_for(ad->sample_rate, latency,
         asio_device_frames(ad), (size_t)ad->buffer_frames);
}

/* Recreates the ring at the size the setting and the device stage call
 * for, when that differs enough from what it is; otherwise clears it.
 * Only while no callback can run: before ASIOStart, or between a stop
 * and a restart. Returns false when the new ring could not be made,
 * with the old one gone. */
static bool asio_size_ring(ra_asio_t *ad, unsigned latency)
{
   size_t want = asio_ring_frames(ad, latency) * ad->channels * sizeof(float);
   /* and a pass's worth on top, for set_pass_bytes() to allow */
   size_t room = want + (size_t)ASIO_PASS_FRAMES * ad->channels * sizeof(float);

   /* retro_spsc rounds its capacity up to a power of two. The ring's
    * size for every purpose here - what is reported, what is written
    * into, what the room is measured against - is the size asked for,
    * and the capacity beyond it goes unused: asio_ring_room() below
    * subtracts the excess. A 648-frame request came out as a 1024-frame
    * ring otherwise, 21 ms reported against a 16 ms setting. The
    * physical ring is remade only when the request no longer fits it
    * or would leave more than half of it idle. */
   if (ad->ring_initialized
         && room <= ad->ring.capacity
         && room * 2 > ad->ring.capacity)
   {
      retro_spsc_clear(&ad->ring);
      ad->ring_size = want;
      return true;
   }
   if (ad->ring_initialized)
      retro_spsc_free(&ad->ring);
   ad->ring_initialized = false;
   if (!retro_spsc_init(&ad->ring, room))
      return false;
   ad->ring_initialized = true;
   ad->ring_size        = want;
   return true;
}

/* Room in the ring against its logical size: the physical room less
 * the capacity that lies beyond the size asked for. */
static size_t asio_ring_room(const ra_asio_t *ad)
{
   size_t room   = retro_spsc_write_avail(&ad->ring);
   size_t excess = ad->ring.capacity - ad->ring_size
         - (size_t)retro_atomic_load_acquire_size(&ad->ring_pass_room);
   return room > excess ? room - excess : 0;
}

static void asio_log_stages(const ra_asio_t *ad, unsigned latency)
{
   size_t ring_frames   = ad->ring_size / (ad->channels * sizeof(float));
   size_t device_frames = asio_device_frames(ad);
   double ring_ms       = (double)ring_frames * 1000.0 / ad->sample_rate;
   double device_ms     = (double)device_frames * 1000.0 / ad->sample_rate;
   /* For the statistics overlay, next to the ring. */
   audio_driver_set_device_latency(device_frames);
   /* Rate control holds the ring about half full, so half the ring plus
    * the device stage is what leaves RetroArch on this path. */
   RARCH_LOG("[ASIO] %u ms setting: a %u-frame ring (%.1f ms, rate control holds it about half full) in front of the device's %s of %u frames (%.1f ms); about %.1f ms from write to the device.\n",
         latency, (unsigned)ring_frames, ring_ms,
         ad->output_latency > 0 ? "reported output latency" : "double buffer",
         (unsigned)device_frames, device_ms,
         ring_ms / 2.0 + device_ms);
}

/* Singleton — ASIO callbacks have no user-data parameter */
static ra_asio_t *g_asio = NULL;

/* Callbacks that have entered and not yet left. It lives outside the
 * instance because its whole purpose is to be readable after the
 * instance is gone, and it is raised before g_asio is read rather
 * than after: a callback that observes a live pointer has already
 * counted itself, so a teardown that clears the pointer and then
 * waits for this to reach zero cannot be running while one is
 * inside. Raised after the read, a callback preempted between the
 * two would be invisible to that wait. */
static retro_atomic_int_t g_asio_in_callback;
/* Notified by the last callback out. Never freed: a callback that
 * outlives ASIOStop may notify it at any time up to exit. */
static retro_eventcount_t g_asio_out;
static bool               g_asio_out_ready;

static void asio_callback_out(void)
{
#ifndef ASIO_TEST_NO_OUT_NOTIFY
   if (retro_atomic_fetch_sub_int(&g_asio_in_callback, 1) == 1)
      retro_eventcount_notify(&g_asio_out);
#else
   retro_atomic_fetch_sub_int(&g_asio_in_callback, 1);
#endif
}

/* Persistent instance that survives free/init cycles (core switches).
 * ASIO4ALL crashes if we destroy and recreate its COM object, so we
 * keep the driver alive and reuse it on the next init.  free() parks
 * the instance here; init() reclaims it. */
static ra_asio_t *g_asio_persistent = NULL;

/* ═══════════════════════════════════════════════════════════════════
 *  Sample conversion: ring buffer → ASIO deinterleaved output
 * ═══════════════════════════════════════════════════════════════════ */

static void asio_deinterleave_to_buffers(ra_asio_t *ad,
      long index, long frames)
{
   void    *bufs[8];
   unsigned c;
   size_t   frame_bytes = ad->channels * sizeof(float);
   /* Acquire-load on the producer's head cursor.  Pairs with the
    * release-store inside retro_spsc_write that asio_write
    * issues on the main thread, so the bytes we're about to read
    * out via retro_spsc_read are guaranteed visible. */
   size_t avail = retro_spsc_read_avail(&ad->ring);
   long have    = (long)(avail / frame_bytes);

   for (c = 0; c < ad->channels; c++)
      bufs[c] = ad->buf_info[c].buffers[index];

   if (have > frames)
      have = frames;

   /* Drain what we're going to use in one go.  The cursors are touched
    * exactly once per callback rather than once per frame; everything
    * below reads out of thread-local scratch.  retro_spsc_read is
    * capped by the read_avail above so it returns the full request,
    * but use its return value in case that contract changes. */
   if (have > 0)
      have = (long)(retro_spsc_read(&ad->ring, ad->scratch,
            (size_t)have * frame_bytes) / frame_bytes);

   /* Every type the specification defines, in asio_convert.h; the
    * five this used to handle left every other one - the Int32LSB24
    * family that pro interfaces report among them - to a silent
    * memset with nothing in the log. Audio that starts after a period
    * that ended in silence is faded in, and audio that runs out is
    * faded out, so an underrun's edges do not click. */
   asio_convert_frames(ad->sample_type, ad->scratch, have, frames,
         ad->channels, bufs, ad->last_underran);
   ad->last_underran = (have < frames);
   if (have < frames)
      retro_atomic_fetch_add_size(&ad->underruns, 1);
   retro_atomic_fetch_add_size(&ad->consumed, (size_t)frames);
}

/* ═══════════════════════════════════════════════════════════════════
 *  ASIO callbacks
 * ═══════════════════════════════════════════════════════════════════ */

#ifdef HAVE_MICROPHONE
#include "../common/mic_blocks.h"
static mic_blocks_t asio_mic_queue;
static retro_atomic_int_t asio_mic_rate;

static long asio_mic_channel(const char *device)
{
   char *end;
   long channel;
   if (!device || !*device || !strcmp(device, "default"))
      return 0;
   channel = strtol(device, &end, 10);
   return end == device || *end || channel < 0 ? -1 : channel;
}

static long asio_configured_mic_channel(void)
{
   settings_t *settings = config_get_ptr();
   return !settings->bools.microphone_enable || strcmp(settings->arrays.microphone_driver, "asio") ? -1 :
         asio_mic_channel(settings->arrays.microphone_device);
}

/* The driver reuses this input half on the next buffer switch. Convert
 * directly into the slot the microphone reader will borrow. */
static void asio_mic_publish(ra_asio_t *ad, long index)
{
   mic_blocks_t *q = &asio_mic_queue;
   int take = retro_atomic_load_acquire_int(&q->take);
   const unsigned char *src;
   size_t width;
   long remaining = ad->buffer_frames;
   if (!(take & 1) || ad->capture_type < 0 ||
         (unsigned)retro_atomic_load_acquire_int(&asio_mic_rate) != ad->sample_rate)
      return;
   src = (const unsigned char*)ad->buf_info[ad->channels].buffers[index];
   if (!src)
      return;
   width = asio_bytes_per_sample(ad->capture_type);
   while (remaining > 0)
   {
      int head = retro_atomic_load_relaxed_int(&q->head);
      int next = (head + 1) % MIC_BLOCK_COUNT;
      int i, n = (int)MIN(remaining, MIC_BLOCK_FRAMES);
      mic_block_t *b = &q->block[head];
      if (next == retro_atomic_load_acquire_int(&q->tail))
         return;
      if (ad->capture_type == ASIOSTFloat32LSB)
         memcpy(b->data, src, n * sizeof(float));
      else
         for (i = 0; i < n; i++)
            b->data[i] = asio_capture_sample(src + i * width, ad->capture_type, width);
      b->take = take;
      b->frames = n;
      retro_atomic_store_release_int(&q->head, next);
      remaining -= n;
      src += n * width;
   }
}
#endif

static void asio_cb_buffer_switch(long index,
      ASIOBool direct_process)
{
   ra_asio_t *ad;

   retro_atomic_fetch_add_int(&g_asio_in_callback, 1);
   ad = g_asio;
#ifdef HAVE_MICROPHONE
   if (ad && !retro_atomic_load_acquire_int(&ad->shutdown))
      asio_mic_publish(ad, index);
#endif

   if (     !ad || !ad->ring_initialized || !ad->scratch
         || retro_atomic_load_acquire_int(&ad->is_paused)
         || retro_atomic_load_acquire_int(&ad->shutdown))
   {
      if (ad && ad->buf_info[0].buffers[index])
      {
         size_t bsz = ad->buffer_frames
               * asio_bytes_per_sample(ad->sample_type);
         unsigned c;
         for (c = 0; c < ad->channels; c++)
            memset(ad->buf_info[c].buffers[index], 0, bsz);
         /* The zeros are output too; a driver that waits for the
          * notification would otherwise hold the previous half. */
         if (ad->output_ready_supported)
            ASIO_CALL_OUTPUT_READY(ad->iasio);
      }
      asio_callback_out();
      return;
   }

   asio_deinterleave_to_buffers(ad, index, ad->buffer_frames);

   /* Only where a parked wait_writable() has the room it published, or
    * where none published any. Fenced against the writer's store of
    * what it needs and its look at the ring, so one of the two sees
    * the other. */
   {
      size_t want;
      retro_atomic_thread_fence_seq_cst();
      want = retro_atomic_load_acquire_size(&ad->park_want);
      if (!want || retro_spsc_write_avail(&ad->ring) >= want)
         retro_eventcount_notify(&ad->park);
   }

   /* After the last store to this half, and only on a driver that
    * said it wants it: a driver that copies its buffers to the device
    * can ship this half now rather than at the next switch, one period
    * sooner. A driver that does not support it returns an error to
    * every call, and was being called every period regardless. */
   if (ad->output_ready_supported)
      ASIO_CALL_OUTPUT_READY(ad->iasio);

   asio_callback_out();
}

static void asio_cb_sample_rate_changed(ASIOSampleRate rate)
{
   /* The device's rate is the rate everything downstream was sized
    * and timed from: the ring's frames-to-time conversion, what the
    * latency is reported as, what the resampler produces, what the
    * sink estimator compares against. A change to it invalidates all
    * of them, so it is handled the way a reset request is - the
    * frontend reinitialises audio on the main thread, in its own
    * time - rather than being written to the log and otherwise
    * ignored, which left the whole pipeline running at a rate the
    * hardware had stopped using. */
   /* Some drivers report the rate they already run at, as they start. */
   if (g_asio && (unsigned)(rate + 0.5) == g_asio->sample_rate)
      return;
   RARCH_WARN("[ASIO] The device changed its sample rate to %.0f Hz; audio will reinitialise.\n",
         (double)rate);
   if (g_asio)
   {
      retro_atomic_store_release_int(&g_asio->rebuild_pending, 1);
      if (g_asio->reinit_request)
         retro_atomic_store_release_int(g_asio->reinit_request, 1);
   }
}

static long asio_cb_message(long selector, long value,
      void *message, double *opt)
{
   switch (selector)
   {
      case kAsioSelectorSupported:
         switch (value)
         {
            case kAsioEngineVersion:
            case kAsioSupportsTimeInfo:
            case kAsioResetRequest:
            case kAsioBufferSizeChange:
            case kAsioResyncRequest:
            case kAsioLatenciesChanged:
               return 1L;
         }
         return 0L;
      case kAsioEngineVersion:
         return 2L;
      case kAsioResetRequest:
      case kAsioBufferSizeChange:
         /* The driver's buffer size or sample rate has changed and it
          * wants the host to tear its buffers down and make them again.
          * As the WASAPI device-change path does, ask the frontend to
          * reinitialise audio - on the main thread, in its own time -
          * and have the reclaim path rebuild the buffers when it does.
          * This used to raise shutdown, which ended audio for the
          * session on any change from the driver's control panel. */
         RARCH_WARN("[ASIO] Driver requests %s; audio will reinitialise.\n",
               selector == kAsioResetRequest ? "a reset" : "a buffer size change");
         if (g_asio)
         {
            retro_atomic_store_release_int(&g_asio->rebuild_pending, 1);
            if (g_asio->reinit_request)
               retro_atomic_store_release_int(g_asio->reinit_request, 1);
         }
         return 1L;
      case kAsioResyncRequest:
         /* The driver lost its place - a system pause, a clock that
          * stalled - and asks the host to resync. Nothing here keeps
          * time of its own: the ring's fill is what rate control
          * steers, and it re-converges. Acknowledged, and said. */
         RARCH_LOG("[ASIO] Driver requests a resync; rate control will re-converge.\n");
         return 1L;
      case kAsioLatenciesChanged:
         /* Re-read on the writer's thread, not this one. */
         RARCH_LOG("[ASIO] Driver reports its latencies changed.\n");
         if (g_asio)
            retro_atomic_store_release_int(&g_asio->latencies_changed, 1);
         return 1L;
      case kAsioSupportsTimeInfo:
         return 1L; /* We implement bufferSwitchTimeInfo */
      default:
         return 0L;
   }
}

/* Recombines one of the SDK's split 64-bit quantities. */
static INLINE uint64_t asio_int64(unsigned long hi, unsigned long lo)
{
   return ((uint64_t)(uint32_t)hi << 32) | (uint32_t)lo;
}

static ASIOTime * asio_cb_buffer_switch_time_info(
      ASIOTime *params, long index, ASIOBool direct_process)
{
   /* The driver's own account of where the hardware is, taken before
    * the period is filled so the reading is not charged for the
    * conversion work below it.
    *
    * Nothing here feeds rate control. This measures the device clock
    * beside the estimator that already drives it, so the two can be
    * compared on real hardware before either is trusted over the
    * other - and so that saying yes to kAsioSupportsTimeInfo stops
    * being a claim this driver does not act on. */
   if (params)
   {
      ra_asio_t *ad = g_asio;
      unsigned long flags = params->timeInfo.flags;

      if (     ad
            && (flags & kSamplePositionValid)
            && (flags & kSystemTimeValid))
      {
         uint64_t pos = asio_int64(params->timeInfo.samplePosition.hi,
                                   params->timeInfo.samplePosition.lo);
         uint64_t ns  = asio_int64(params->timeInfo.systemTime.hi,
                                   params->timeInfo.systemTime.lo);

         if (!ad->clk_have_anchor)
         {
            ad->clk_anchor_pos  = pos;
            ad->clk_anchor_ns   = ns;
            ad->clk_have_anchor = 1;
            ad->clk_sx = ad->clk_sy = ad->clk_sxx = ad->clk_sxy = 0.0;
            ad->clk_n  = 0.0;
         }
         /* Both must move forward: a driver that resets its position,
          * or reports the same instant twice, starts the fit again
          * rather than feeding it a negative or zero step. */
         else if (pos >= ad->clk_anchor_pos && ns > ad->clk_anchor_ns)
         {
            double x = (double)(ns  - ad->clk_anchor_ns) / 1000000000.0;
            double y = (double)(pos - ad->clk_anchor_pos);
            double d;

            ad->clk_sx  += x;
            ad->clk_sy  += y;
            ad->clk_sxx += x * x;
            ad->clk_sxy += x * y;
            ad->clk_n   += 1.0;

            /* A second of window before the first reading, so the fit
             * has a span to work across and not just a cluster. */
            d = ad->clk_n * ad->clk_sxx - ad->clk_sx * ad->clk_sx;
            if (x >= 1.0 && d > 0.0 && ad->sample_rate)
            {
               /* Samples per second: the slope of position against
                * time, which is the hardware rate. */
               double measured = (ad->clk_n * ad->clk_sxy
                     - ad->clk_sx * ad->clk_sy) / d;
               double ppm      = (measured / (double)ad->sample_rate - 1.0)
                  * 1000000.0;

               /* Ten percent out is not a clock, it is a driver
                * reporting something this code has misread; it is
                * dropped rather than published. */
               if (ppm > -100000.0 && ppm < 100000.0)
               {
                  retro_atomic_store_release_int(&ad->clk_ppm, (int)ppm);
               }
            }
         }
         else
         {
            ad->clk_anchor_pos = pos;
            ad->clk_anchor_ns  = ns;
            ad->clk_sx = ad->clk_sy = ad->clk_sxx = ad->clk_sxy = 0.0;
            ad->clk_n  = 0.0;
         }
      }
   }

   asio_cb_buffer_switch(index, direct_process);
   return params;
}

static ASIOCallbacks g_asio_callbacks = {
   asio_cb_buffer_switch,
   asio_cb_sample_rate_changed,
   asio_cb_message,
   asio_cb_buffer_switch_time_info
};

/* One thing worth noting: if RetroArch switches away from the ASIO driver to a different audio driver (e.g. user changes from "asio" to "wasapi" in settings), free() parks the instance but init() is never called again for ASIO — so g_asio_persistent holds the parked instance until exit. That's not a growing leak (it's a fixed ~100 bytes plus the ring buffer), but it does hold the ASIO COM object and device open. If you wanted to handle that edge case, you'd need a destructor that runs on actual driver unload, but RetroArch doesn't have that mechanism */

/* Called at process exit to clean up a parked ASIO instance.
 * This prevents COM object leaks and satisfies leak checkers. */
/* Waits until no callback is inside, or until the deadline. Some
 * drivers - ASIO4ALL among them - still have one in flight when
 * ASIOStop returns, and the buffers it is writing into are about to
 * be disposed.
 *
 * This used to be Sleep(20), which is a guess: too long on a machine
 * where the callback had already left and, on a driver or a machine
 * where it had not, not a wait at all but a gap before the same
 * use-after-free. Waiting on the count is the same idea made
 * answerable. The deadline is there because a driver that never
 * returns from its callback must not hang the process on exit; at
 * that point there is nothing left to do but proceed and say so. */
static void asio_wait_callbacks_out(void)
{
   /* cpu_features_get_time_usec() is QueryPerformanceCounter here. */
   retro_time_t deadline = cpu_features_get_time_usec() + 200 * 1000;

   for (;;)
   {
      retro_time_t now;
      int key = retro_eventcount_prepare_wait(&g_asio_out);
      if (retro_atomic_load_seq_cst_int(&g_asio_in_callback) <= 0)
      {
         retro_eventcount_cancel_wait(&g_asio_out);
         return;
      }
      if ((now = cpu_features_get_time_usec()) >= deadline)
      {
         retro_eventcount_cancel_wait(&g_asio_out);
         RARCH_WARN("[ASIO] A callback is still running after 200 ms; tearing down anyway.\n");
         return;
      }
      retro_eventcount_commit_wait_timeout(&g_asio_out, key,
            deadline - now);
   }
}

/* The whole teardown: stop, dispose, release the COM object, free what
 * the instance owns. The callback is gated on g_asio, which the caller
 * has cleared, and counts itself in before it reads that pointer - so
 * waiting for the count to fall to zero is what says no callback is
 * inside the buffers about to go. */
static void asio_destroy(ra_asio_t *ad)
{
   if (ad->iasio)
   {
      ASIO_CALL_STOP(ad->iasio);
      asio_wait_callbacks_out();
      if (ad->buffers_created)
         ASIO_CALL_DISPOSE_BUFFERS(ad->iasio);
      ASIO_CALL_RELEASE(ad->iasio);
   }

   if (ad->ring_initialized)
   {
      retro_spsc_free(&ad->ring);
      ad->ring_initialized = false;
   }

   if (ad->scratch)
   {
      free(ad->scratch);
      ad->scratch = NULL;
   }

   retro_eventcount_free(&ad->park);

   if (ad->com_initialized)
      CoUninitialize();

   free(ad);
}

static void asio_atexit_cleanup(void)
{
   ra_asio_t *ad = g_asio_persistent;
   if (!ad)
      ad = g_asio;
   if (!ad)
      return;

   g_asio            = NULL;
   g_asio_persistent = NULL;
   asio_destroy(ad);
}

/* ═══════════════════════════════════════════════════════════════════
 *  RetroArch audio_driver_t implementation
 * ═══════════════════════════════════════════════════════════════════ */

/* Prime the ring to the rate-control setpoint (half capacity) with
 * silence.  Init/reclaim-time only - not on any streaming path.
 *
 * Streaming starts the moment ASIOStart is called, but the writer has
 * produced nothing yet: an empty ring means a deterministic burst of
 * underruns (a pop) on every fresh init and on every park/reclaim -
 * i.e. every content load, fullscreen toggle and settings change.
 * Half capacity is exactly where rate control holds the ring in
 * steady state, so priming there adds no latency beyond the setpoint
 * and no convergence transient: the stream begins already balanced,
 * with silence draining ahead of the first real audio. */
static void asio_prime_ring(ra_asio_t *ad)
{
   static const char zeros[512] = {0}; /* zero-initialised */
   size_t left = asio_ring_room(ad) / 2;
   while (left > 0)
   {
      size_t n = (left < sizeof(zeros)) ? left : sizeof(zeros);
      retro_spsc_write(&ad->ring, zeros, n);
      left -= n;
   }
}

static void asio_dispose_buffers(ra_asio_t *ad)
{
   if (ad->buffers_created)
      ASIO_CALL_DISPOSE_BUFFERS(ad->iasio);
   ad->buffers_created = false;
}

/* Everything that depends on the driver's buffer size, from asking for
 * it to a primed ring: the period, the scratch it needs, the output
 * channel's sample type, the buffers themselves, the OutputReady probe,
 * the latencies, and the ring sized from them. Run at first init, and
 * again on reclaim after the driver asked for a reset, when its
 * preferred size may have changed. g_asio is set by the caller before
 * this, as the driver may call back during ASIOCreateBuffers. */
/* The device period to ask for. The driver's preferred size is the
 * default and the ceiling: it is what the driver was tuned around and
 * what its control panel shows. Below it only when the preferred size
 * is more than a quarter of the latency setting - the device stage is
 * about two periods, and two periods of more than a quarter would be
 * more than half the setting in the device alone - and then the
 * smallest legal size at or above that quarter. Legal sizes follow
 * the specification's granularity: a positive step from the minimum,
 * only the three advertised when zero, powers of two when negative.
 * A device whose sizes are locked gets its preferred size. */
static long asio_choose_period(unsigned sample_rate, unsigned latency,
      long min_sz, long max_sz, long pref_sz, long gran)
{
   long target = (long)((uint64_t)sample_rate * latency / 4000);
   long chosen;

   if (target < min_sz)
      target = min_sz;
   if (pref_sz <= target || min_sz >= pref_sz)
      return pref_sz;

   if (gran > 0)
   {
      chosen = min_sz + ((target - min_sz + gran - 1) / gran) * gran;
   }
   else if (gran < 0)
   {
      chosen = min_sz;
      while (chosen < target && chosen < max_sz)
         chosen <<= 1;
   }
   else
      return pref_sz;

   if (chosen > pref_sz)
      chosen = pref_sz;
   if (chosen > max_sz)
      chosen = max_sz;
   if (chosen < min_sz)
      chosen = min_sz;
   return chosen;
}

static bool asio_create_buffers(ra_asio_t *ad, unsigned latency)
{
   long min_sz, max_sz, pref_sz, gran;
   long in_lat, out_lat;
   ASIOChannelInfo ch_info;

   if (ASIO_CALL_GET_BUFFER_SIZE(ad->iasio,
            &min_sz, &max_sz, &pref_sz, &gran) != ASE_OK)
   {
      RARCH_ERR("[ASIO] Failed to query buffer size.\n");
      return false;
   }
   RARCH_LOG("[ASIO] Buffer sizes: min=%ld, max=%ld, preferred=%ld, granularity=%ld\n",
         min_sz, max_sz, pref_sz, gran);
   ad->buffer_frames = asio_choose_period(ad->sample_rate, latency,
         min_sz, max_sz, pref_sz, gran);
   RARCH_LOG("[ASIO] Using buffer size: %ld frames (%.1f ms)%s.\n",
         ad->buffer_frames,
         (float)ad->buffer_frames * 1000.0f / ad->sample_rate,
         ad->buffer_frames == pref_sz ? ", the driver's preferred size"
               : ", below the driver's preferred size for the latency setting");

   /* The outputs to play through: the setting names the first, and
    * the layout's channels follow it in the layout's order - an ASIO
    * device lists its outputs as numbered mono channels with no
    * positions of their own, so the positions are the user's wiring
    * and the setting's word for it; outputs first+0.. carry the
    * layout's positions in ascending bit order. On a multi-output
    * interface the first outputs are not always the ones the user is
    * listening to - a digital pair before the analog ones is common.
    * A device short of outputs for the layout gets stereo, and a
    * setting past the device's outputs falls back to the first, both
    * said so. */
   {
      long left       = (long)config_get_ptr()->uints.audio_asio_output_channel;
      ad->layout      = audio_driver_requested_layout();
      ad->channels    = audio_layout_channels(ad->layout);
      if (ad->channels > 2 && left + (long)ad->channels > ad->out_channels)
      {
         RARCH_WARN("[ASIO] Layout 0x%03x needs %u outputs from output %ld and this device has %ld; playing stereo.\n",
               ad->layout, ad->channels, left + 1, ad->out_channels);
         ad->layout   = AUDIO_LAYOUT_STEREO;
         ad->channels = 2;
      }
      if (left < 0 || left + 1 >= ad->out_channels)
      {
         if (left != 0)
            RARCH_WARN("[ASIO] Output channel setting %ld is past this device's %ld outputs; using the first pair.\n",
                  left, ad->out_channels);
         left = 0;
      }
      ad->out_left = left;
   }

   /* Scratch for one period of interleaved float; sized to the period,
    * so made again when the period is. */
   free(ad->scratch);
   ad->scratch = (float *)malloc((size_t)ad->buffer_frames
         * ad->channels * sizeof(float));
   if (!ad->scratch)
   {
      RARCH_ERR("[ASIO] Failed to allocate deinterleave scratch.\n");
      return false;
   }

   ch_info.channel  = ad->out_left;
   ch_info.isInput  = ASIOFalse;
   if (ASIO_CALL_GET_CHANNEL_INFO(ad->iasio, &ch_info) != ASE_OK)
   {
      RARCH_ERR("[ASIO] Failed to query channel info.\n");
      return false;
   }
   ad->sample_type = ch_info.type;
   if (!asio_convert_known(ad->sample_type))
      RARCH_ERR("[ASIO] Output sample type %ld is not one this driver converts; the device will be silent.\n",
            (long)ad->sample_type);
   RARCH_LOG("[ASIO] Output sample type: %ld (%s)\n",
         (long)ad->sample_type, ch_info.name);
   /* ASIO describes a sample type per channel, and this driver
    * converts with one for all of them. That held while it opened a
    * fixed stereo pair; it opens an arbitrary run of outputs now, so
    * every one of them is asked and any that differs is refused here
    * rather than written as the wrong format for the rest of the
    * session. */
   {
      unsigned c;
      char     names[256];
      size_t   _len = 0;
      names[0] = '\0';
      for (c = 0; c < ad->channels; c++)
      {
         ASIOChannelInfo other;
         other.channel = ad->out_left + (long)c;
         other.isInput = ASIOFalse;
         if (ASIO_CALL_GET_CHANNEL_INFO(ad->iasio, &other) != ASE_OK)
         {
            RARCH_ERR("[ASIO] Failed to query output %ld.\n", other.channel + 1);
            return false;
         }
         if (other.type != ad->sample_type)
         {
            RARCH_ERR("[ASIO] Output %ld is sample type %ld where output %ld is %ld; this driver converts one type for every channel it opens.\n",
                  other.channel + 1, (long)other.type,
                  ad->out_left + 1, (long)ad->sample_type);
            return false;
         }
         _len += strlcpy(names + _len, c ? ", " : "", sizeof(names) - _len);
         _len += strlcpy(names + _len, other.name, sizeof(names) - _len);
      }
      RARCH_LOG("[ASIO] Playing through outputs %ld to %ld: %s.\n",
            ad->out_left + 1, ad->out_left + (long)ad->channels, names);
   }

   memset(ad->buf_info, 0, sizeof(ad->buf_info));
   {
      unsigned c;
      for (c = 0; c < ad->channels; c++)
      {
         ad->buf_info[c].isInput    = ASIOFalse;
         ad->buf_info[c].channelNum = ad->out_left + (long)c;
      }
      if (ad->channels > 2)
         RARCH_LOG("[ASIO] Layout 0x%03x across outputs %ld to %ld, in the layout's order.\n",
               ad->layout, ad->out_left + 1, ad->out_left + (long)ad->channels);
   }

   /* Sized from two periods for now - the device's reported latency is
    * only known once buffers exist - and resized to it below, before
    * the stream starts. */
   ad->output_latency = 0;
   if (!asio_size_ring(ad, latency))
   {
      RARCH_ERR("[ASIO] Failed to create ring buffer.\n");
      return false;
   }

#ifdef HAVE_MICROPHONE
   ad->capture_type = -1;
   ad->capture_channel = asio_configured_mic_channel();
   if (ad->capture_channel >= 0)
   {
      ASIOChannelInfo input;
      memset(&input, 0, sizeof(input));
      input.isInput = ASIOTrue;
      input.channel = ad->capture_channel;
      if (ASIO_CALL_GET_CHANNEL_INFO(ad->iasio, &input) == ASE_OK &&
            asio_convert_known(input.type))
      {
         ad->buf_info[ad->channels].isInput = ASIOTrue;
         ad->buf_info[ad->channels].channelNum = input.channel;
         if (ASIO_CALL_CREATE_BUFFERS(ad->iasio, ad->buf_info, (long)ad->channels + 1,
                  ad->buffer_frames, &g_asio_callbacks) == ASE_OK)
            ad->capture_type = input.type;
      }
   }
   if (ad->capture_type < 0 &&
#else
   if (
#endif
         ASIO_CALL_CREATE_BUFFERS(ad->iasio,
            ad->buf_info, (long)ad->channels, ad->buffer_frames,
            &g_asio_callbacks) != ASE_OK)
   {
      RARCH_ERR("[ASIO] Failed to create buffers.\n");
      return false;
   }
   ad->buffers_created = true;

   /* Probe ASIOOutputReady once, now that buffers exist and before the
    * latencies are read: a driver that honours it knows from this call
    * that the host will notify it, and reports the shorter output
    * latency that follows. */
   ad->output_ready_supported = (ASIO_CALL_OUTPUT_READY(ad->iasio) == ASE_OK);
   RARCH_LOG("[ASIO] ASIOOutputReady: %s.\n",
         ad->output_ready_supported ? "supported; the callback will notify each half" : "not supported");

   if (ASIO_CALL_GET_LATENCIES(ad->iasio, &in_lat, &out_lat) == ASE_OK)
   {
      RARCH_LOG("[ASIO] Latencies: input=%ld, output=%ld frames (%.1f ms).\n",
            in_lat, out_lat,
            (float)out_lat * 1000.0f / ad->sample_rate);
      ad->output_latency = out_lat;
   }

   /* The device stage is known now; size the ring to the setting less
    * it. No callback runs between ASIOCreateBuffers returning and
    * ASIOStart, so the ring is single-threaded here. */
   if (!asio_size_ring(ad, latency))
   {
      RARCH_ERR("[ASIO] Failed to size ring buffer.\n");
      return false;
   }
   asio_prime_ring(ad);
   asio_log_stages(ad, latency);
   return true;
}

static void *ra_asio_init(const char *device, unsigned rate,
      unsigned latency,  unsigned *new_rate)
{
   int i, num_drivers;
   asio_driver_entry_t drivers[ASIO_MAX_DRIVERS];
   const CLSID *use_clsid = NULL;
   char drv_name[64];
   char err_msg[128];
   long in_ch, out_ch;
   ASIOSampleRate current_rate;
   ra_asio_t *ad;

   if (g_asio)
   {
      RARCH_ERR("[ASIO] Already initialized (singleton).\n");
      return NULL;
   }

   if (!g_asio_out_ready)
   {
      if (!retro_eventcount_init(&g_asio_out))
      {
         RARCH_ERR("[ASIO] Failed to create sync primitives.\n");
         return NULL;
      }
      g_asio_out_ready = true;
   }

   /* Reclaim a parked instance from a previous free() call.
    * This avoids destroying and recreating the ASIO COM object,
    * which crashes ASIO4ALL whose audio thread doesn't terminate
    * synchronously with ASIOStop. */
   if (     g_asio_persistent
         && !string_is_equal_noncase(g_asio_persistent->device,
               device ? device : ""))
   {
      RARCH_LOG("[ASIO] Another ASIO driver is asked for; releasing the parked one.\n");
      asio_destroy(g_asio_persistent);
      g_asio_persistent = NULL;
   }
   if (g_asio_persistent)
   {
      ra_asio_t *ad     = g_asio_persistent;
      bool rate_moved   = false;
      g_asio_persistent = NULL;

      ad->reinit_request = &audio_state_get_ptr()->reinit_request;

      /* Nothing was freed when this was parked, so a callback still
       * in flight from then was harmless - it read a cleared g_asio
       * and left. What follows here is not harmless: the ring is
       * cleared and resized. So the same wait the teardown makes is
       * made here, and "no callback is inside" stops being an
       * argument about ASIOStop and becomes a thing that was
       * checked. */
      asio_wait_callbacks_out();

      RARCH_LOG("[ASIO] Reclaiming parked driver instance.\n");

      retro_atomic_int_init(&ad->shutdown, 0);
      retro_atomic_int_init(&ad->is_paused, 0);
      ad->nonblock   = false;
      ad->lost_polls = 0;

      /* The clock measurement starts again with this session. Its
       * window is anchored against a sample position and a rate, and
       * this path is where both may change - carrying the old anchor
       * across would measure the gap between two sessions and call it
       * drift. */
      ad->clk_have_anchor = 0;
      ad->clk_n           = 0.0;
      retro_atomic_store_release_int(&ad->clk_ppm, AUDIO_CLOCK_PPM_NONE);

      /* The rate, settled before anything is sized from it.
       *
       * ad->sample_rate is only ever what this driver last asked for.
       * A reset that came from the driver's own control panel may have
       * moved the hardware since - which is exactly what the rate-change
       * callback reports - so the driver is asked what it is at now.
       * Without that, the comparison below is the request against a
       * stale number, finds them equal, sets nothing, and the buffers,
       * the period, the latency conversion and the ring are all built
       * from a rate the hardware had stopped using. */
      {
         ASIOSampleRate actual = 0.0;
         if (     ASIO_CALL_GET_SAMPLE_RATE(ad->iasio, &actual) == ASE_OK
               && actual > 0.0
               && (unsigned)actual != ad->sample_rate)
         {
            RARCH_LOG("[ASIO] The driver is at %u Hz where this driver had %u Hz.\n",
                  (unsigned)actual, ad->sample_rate);
            ad->sample_rate = (unsigned)actual;
         }
      }

      /* Then what the core wants, if the driver will take it. A rate
       * that moves needs the buffers made again around it, so it joins
       * the reasons to rebuild below rather than being applied after
       * them as it was. */
      if (     rate != ad->sample_rate
            && ASIO_CALL_CAN_SAMPLE_RATE(ad->iasio, (ASIOSampleRate)rate) == ASE_OK
            && ASIO_CALL_SET_SAMPLE_RATE(ad->iasio, (ASIOSampleRate)rate) == ASE_OK)
      {
         RARCH_LOG("[ASIO] The core asks for %u Hz; the driver took it.\n", rate);
         ad->sample_rate = rate;
         rate_moved      = true;
      }

      /* The driver asked for a reset while it ran - its buffer size or
       * sample rate changed, from its control panel or otherwise - and
       * the frontend reinitialised audio for it. The buffers are
       * disposed and made again at whatever size it prefers now, in
       * place of ending audio for the session. */
      if (     retro_atomic_load_acquire_int(&ad->rebuild_pending)
            || rate_moved
#ifdef HAVE_MICROPHONE
            || ad->capture_channel != asio_configured_mic_channel()
#endif
            || (long)config_get_ptr()->uints.audio_asio_output_channel != ad->out_left)
      {
         RARCH_LOG("[ASIO] Rebuilding buffers: %s.\n",
               retro_atomic_load_acquire_int(&ad->rebuild_pending)
               ? "the driver asked for a reset"
               : rate_moved ? "the sample rate changed"
               : "the output channels changed");
         retro_atomic_store_release_int(&ad->rebuild_pending, 0);
         asio_dispose_buffers(ad);
         g_asio = ad;
         if (!asio_create_buffers(ad, latency))
         {
            g_asio = NULL;
            asio_destroy(ad);
            goto open;
         }
         g_asio = NULL;
      }

      if (new_rate)
         *new_rate = ad->sample_rate;

      /* Discard any stale audio left over from the previous
       * session.  Safe here because the ASIO callback isn't
       * running yet (g_asio is still NULL until the next line),
       * so the SPSC is single-threaded at this point.  For the
       * same reason it is safe to recreate the ring outright when
       * the latency-derived size changed (audio settings changes
       * reinit the driver through free()/init(), which lands here
       * on the reuse path - without this, a latency change would
       * silently keep the old ring size). */
      if (!asio_size_ring(ad, latency))
      {
         RARCH_ERR("[ASIO] Failed to resize ring buffer.\n");
         asio_destroy(ad);
         goto open;
      }
      asio_log_stages(ad, latency);
      asio_prime_ring(ad);

      g_asio = ad;

      if (ASIO_CALL_START(ad->iasio) != ASE_OK)
      {
         RARCH_ERR("[ASIO] Failed to restart.\n");
         g_asio = NULL;
         asio_destroy(ad);
         goto open;
      }

      RARCH_LOG("[ASIO] Restarted successfully.\n");
      return ad;
   }

   /* Also where a parked instance would not start again. Parked once
    * more it would refuse every later try the same way: a driver does not
    * find its device again by itself once that has been unplugged. */
open:
   ad = (ra_asio_t *)calloc(1, sizeof(ra_asio_t));
   if (!ad)
      return NULL;
   if (device)
      strlcpy(ad->device, device, sizeof(ad->device));
   /* Taken here, on the main thread, for the driver's callbacks. */
   ad->reinit_request = &audio_state_get_ptr()->reinit_request;
   retro_atomic_size_init(&ad->underruns, 0);
   retro_atomic_int_init(&ad->clk_ppm, AUDIO_CLOCK_PPM_NONE);
   ad->clk_have_anchor = 0;
   retro_atomic_size_init(&ad->consumed, 0);

   /* Register cleanup for process exit — ensures the parked
    * instance is properly torn down even if free() only parks it. */
   {
      static bool atexit_registered = false;
      if (!atexit_registered)
      {
         atexit(asio_atexit_cleanup);
         atexit_registered = true;
      }
   }

   /* Initialize COM — ASIO drivers are in-process COM servers.
    * Must use single-threaded apartment (STA) because most ASIO
    * drivers use COM marshaling or window messages to dispatch
    * bufferSwitch callbacks, which requires an STA message pump
    * on the calling thread. */
   if (SUCCEEDED(CoInitialize(NULL)))
      ad->com_initialized = true;

   /* Enumerate available ASIO drivers */
   num_drivers = asio_enumerate_drivers(drivers, ASIO_MAX_DRIVERS);
   if (num_drivers <= 0)
   {
      RARCH_ERR("[ASIO] No ASIO drivers found in registry.\n");
      goto error;
   }

   RARCH_LOG("[ASIO] Found %d driver(s):\n", num_drivers);
   for (i = 0; i < num_drivers; i++)
      RARCH_LOG("[ASIO]   %d: %s\n", i, drivers[i].name);

   /* Select driver — match by name or use first available */
   use_clsid = &drivers[0].clsid;
   if (device && *device)
   {
      for (i = 0; i < num_drivers; i++)
      {
         if (string_is_equal_noncase(drivers[i].name, device))
         {
            use_clsid = &drivers[i].clsid;
            RARCH_LOG("[ASIO] Selected driver: %s\n", drivers[i].name);
            break;
         }
      }
      if (i == num_drivers)
         RARCH_WARN("[ASIO] Driver '%s' not found, using '%s'.\n",
               device, drivers[0].name);
   }

   /* Load the COM object */
   ad->iasio = asio_load_driver(use_clsid);
   if (!ad->iasio)
   {
      RARCH_ERR("[ASIO] Failed to load ASIO driver COM object.\n");
      goto error;
   }

   /* Initialize the driver.
    * sysHandle must be the application's main window handle (HWND)
    * on Windows.  Many ASIO drivers (especially Realtek) use this
    * to create internal message-only windows for dispatching
    * bufferSwitch callbacks via the message pump.  Without a valid
    * HWND, the driver may initialize successfully but never issue
    * any callbacks. */
   {
      HWND hwnd = GetForegroundWindow();
      if (!hwnd)
         hwnd = GetDesktopWindow();
      if (!ASIO_CALL_INIT(ad->iasio, hwnd))
      {
         ASIO_CALL_GET_ERROR_MESSAGE(ad->iasio, err_msg);
         RARCH_ERR("[ASIO] Init failed: %s\n", err_msg);
         goto error;
      }
   }

   ASIO_CALL_GET_DRIVER_NAME(ad->iasio, drv_name);
   RARCH_LOG("[ASIO] Driver: %s (v%ld)\n",
         drv_name, ASIO_CALL_GET_DRIVER_VERSION(ad->iasio));

   /* Query channels */
   if (ASIO_CALL_GET_CHANNELS(ad->iasio, &in_ch, &out_ch) != ASE_OK
         || out_ch < 2)
   {
      RARCH_ERR("[ASIO] Need at least 2 output channels (have %ld).\n", out_ch);
      goto error;
   }
   RARCH_LOG("[ASIO] Channels: %ld in, %ld out.\n", in_ch, out_ch);
   ad->out_channels = out_ch;

   /* Set sample rate */
   if (ASIO_CALL_CAN_SAMPLE_RATE(ad->iasio, (ASIOSampleRate)rate) == ASE_OK)
   {
      ASIO_CALL_SET_SAMPLE_RATE(ad->iasio, (ASIOSampleRate)rate);
      ad->sample_rate = rate;
   }
   else
   {
      /* Use whatever the driver is currently set to */
      ASIO_CALL_GET_SAMPLE_RATE(ad->iasio, &current_rate);
      ad->sample_rate = (unsigned)current_rate;
      RARCH_WARN("[ASIO] Requested %u Hz not supported, using %.0f Hz.\n",
            rate, current_rate);
   }

   if (new_rate)
      *new_rate = ad->sample_rate;

   /* Query buffer size */
   retro_atomic_store_release_size(&ad->ring_pass_room, 0);
   retro_atomic_size_init(&ad->park_want, 0);
   if (!retro_eventcount_init(&ad->park))
   {
      RARCH_ERR("[ASIO] Failed to create sync primitives.\n");
      goto error;
   }

   /* g_asio before the buffers: the driver may call back during
    * ASIOCreateBuffers. */
   g_asio = ad;
   if (!asio_create_buffers(ad, latency))
   {
      g_asio = NULL;
      goto error;
   }

   /* Start streaming — the driver will issue bufferSwitch callbacks
    * to prefill its output buffers.  The callback will output silence
    * from the empty ring buffer, which is correct. */
   if (ASIO_CALL_START(ad->iasio) != ASE_OK)
   {
      RARCH_ERR("[ASIO] Failed to start.\n");
      g_asio = NULL;
      goto error;
   }

   RARCH_LOG("[ASIO] Started successfully.\n");
   return ad;

error:
   if (ad->iasio)
   {
      if (ad->buffers_created)
         ASIO_CALL_DISPOSE_BUFFERS(ad->iasio);
      ASIO_CALL_RELEASE(ad->iasio);
   }
   if (ad->ring_initialized)
   {
      retro_spsc_free(&ad->ring);
      ad->ring_initialized = false;
   }
   if (ad->scratch)
   {
      free(ad->scratch);
      ad->scratch = NULL;
   }
   retro_eventcount_free(&ad->park);
   if (ad->com_initialized)
      CoUninitialize();
   free(ad);
   return NULL;
}

/* How many period-long waits a blocked write or wait_writable() may
 * take before giving up on the callback making room. The callback
 * drains and notifies every period while streaming; a driver that has
 * stopped calling it back - reset, device lost, stalled - never does,
 * and shutdown is not raised for that. */
#define ASIO_WAIT_LAPS 8

/* A latency change the driver announced, read from the writer's side */
static void asio_pick_up_latencies(ra_asio_t *ad)
{
   if (retro_atomic_load_acquire_int(&ad->latencies_changed))
   {
      long in_lat = 0, out_lat = 0;
      retro_atomic_store_release_int(&ad->latencies_changed, 0);
      if (ASIO_CALL_GET_LATENCIES(ad->iasio, &in_lat, &out_lat) == ASE_OK)
      {
         RARCH_LOG("[ASIO] Latencies now: input=%ld, output=%ld frames (%.1f ms); the ring is resized at the next reinit.\n",
               in_lat, out_lat, (float)out_lat * 1000.0f / ad->sample_rate);
         ad->output_latency = out_lat;
         audio_driver_set_device_latency(asio_device_frames(ad));
      }
   }
}

static size_t ra_asio_write_begin(void *data, size_t len, void **region)
{
   ra_asio_t *ad = (ra_asio_t *)data;
   void  *ptr    = NULL;
   size_t room, span;
   *region       = NULL;
   if (!ad || retro_atomic_load_acquire_int(&ad->shutdown))
      return 0;
   asio_pick_up_latencies(ad);
   room = asio_ring_room(ad);
   span = retro_spsc_write_begin(&ad->ring, &ptr);
   if (span > room)
      span = room;
   if (span > len)
      span = len;
   span = asio_ring_align_bytes(span, ad->channels);
   if (!span || !ptr)
   {
      retro_spsc_write_end(&ad->ring, 0);
      return 0;
   }
   *region = ptr;
   return span;
}

static ssize_t ra_asio_write_end(void *data, size_t len)
{
   ra_asio_t *ad = (ra_asio_t *)data;
   len = asio_ring_align_bytes(len, ad->channels);
   retro_spsc_write_end(&ad->ring, len);
   return (ssize_t)len;
}

static ssize_t ra_asio_write(void *data, const void *buf, size_t len)
{
   ra_asio_t *ad      = (ra_asio_t *)data;
   const char *src    = (const char *)buf;
   size_t written     = 0;
   int64_t wait_us    = 1000;
   int laps           = ASIO_WAIT_LAPS;

   if (!ad || retro_atomic_load_acquire_int(&ad->shutdown))
      return -1;

   asio_pick_up_latencies(ad);

   /* Bound for the blocking wait below, one device period.  Both
    * operands are fixed for the lifetime of the COM object, so this is
    * loop-invariant. */
   if (ad->sample_rate)
   {
      wait_us = (int64_t)ad->buffer_frames * 1000000 / ad->sample_rate;
      if (wait_us < 1000)
         wait_us = 1000;
   }

   while (len > 0)
   {
      size_t avail, to_write;

      if (retro_atomic_load_acquire_int(&ad->shutdown))
         return -1;

      avail    = asio_ring_room(ad);
      to_write = (len < avail) ? len : avail;
      /* A whole frame of the layout in use, which is what the
       * callback reads in. */
      to_write = asio_ring_align_bytes(to_write, ad->channels);

      if (to_write > 0)
      {
         /* retro_spsc_write returns bytes actually written.  We've
          * already capped to_write by retro_spsc_write_avail above,
          * so the return value will equal to_write -- but use it
          * defensively in case the contract ever changes. */
         size_t actually_written =
            retro_spsc_write(&ad->ring, src, to_write);
         src     += actually_written;
         len     -= actually_written;
         written += actually_written;
      }
      else if (!ad->nonblock)
      {
         /* Paused, the callback zero-fills and returns before it drains
          * or notifies: nothing here would ever be woken. The write
          * returns what went; the rest is the caller's to retry once
          * the stream is started. */
         if (retro_atomic_load_acquire_int(&ad->is_paused))
            break;
         /* Registered before the ring and the two flags are read
          * again, so a callback that drains from here on either shows
          * up in the re-check or ends the park at once. The predicate
          * is the ring's write_avail, which is lock-free by design -
          * the consumer is a real-time ASIO callback and must not take
          * a lock - so a lock here could never have guarded it, and a
          * signal raised between the test above and the wait reached
          * no waiter. That is what this closes.
          *
          * Still timed, for the reason that has not changed:
          * asio_cb_buffer_switch is the only thing that notifies
          * during streaming and it returns early - before notifying -
          * once shutdown or is_paused is set. A park entered before
          * that point has nothing left to end it, so the bound and the
          * laps below are what stand between a driver reset and a hung
          * emulator thread. */
         {
            int key = retro_eventcount_prepare_wait(&ad->park);
            if (     asio_ring_room(ad)
                  || retro_atomic_load_acquire_int(&ad->shutdown)
                  || retro_atomic_load_acquire_int(&ad->is_paused))
               retro_eventcount_cancel_wait(&ad->park);
            else
               retro_eventcount_commit_wait_timeout(&ad->park, key,
                     wait_us);
         }
         /* And bounded overall: a driver that has stopped calling back
          * without shutting down ends the write with what went. */
         if (--laps < 0)
            break;
      }
      else
         break;
   }

   return (ssize_t)written;
}

static bool ra_asio_stop(void *data)
{
   ra_asio_t *ad = (ra_asio_t *)data;
   if (ad)
      retro_atomic_store_release_int(&ad->is_paused, 1);
   return true;
}

static bool ra_asio_start(void *data, bool u)
{
   ra_asio_t *ad = (ra_asio_t *)data;
   if (ad)
      retro_atomic_store_release_int(&ad->is_paused, 0);
   return true;
}

static bool ra_asio_alive(void *data)
{
   ra_asio_t *ad = (ra_asio_t *)data;
   if (!ad)
      return false;
   return    !retro_atomic_load_acquire_int(&ad->is_paused)
          && !retro_atomic_load_acquire_int(&ad->shutdown);
}

static void ra_asio_set_nonblock_state(void *data, bool state)
{
   ra_asio_t *ad = (ra_asio_t *)data;
   if (ad)
      ad->nonblock = state;
}

static void ra_asio_free(void *data)
{
   int clk_ppm;
   ra_asio_t *ad = (ra_asio_t *)data;
   if (!ad)
      return;

   /* What the driver's own time information said the hardware clock
    * was doing, against the rate this driver asked for. Logged beside
    * the underrun count rather than acted on: until this has been read
    * off real interfaces it is a measurement, not an input. */
   clk_ppm = retro_atomic_load_acquire_int(&ad->clk_ppm);
   if (clk_ppm != AUDIO_CLOCK_PPM_NONE)
      RARCH_LOG("[ASIO] Device clock, from the driver's time information:"
            " %+d ppm against %u Hz.\n", clk_ppm, ad->sample_rate);
   else
      RARCH_LOG("[ASIO] Device clock: the driver reported no usable time"
            " information.\n");

   retro_atomic_store_release_int(&ad->shutdown, 1);
   retro_atomic_store_release_int(&ad->is_paused, 0);

   retro_eventcount_notify(&ad->park);

   /* Park the instance for reuse on the next init() call.
    * ASIO4ALL's audio thread does not terminate synchronously
    * with ASIOStop, so destroying the COM object here causes
    * a crash when init() calls CoCreateInstance again.
    * Instead we keep the driver alive — ASIOStop halts
    * streaming but the COM object and buffers remain valid. */
   /* Detach from the callback - silence output while parked or gone. */
   g_asio = NULL;

   /* Leaving the driver, not restarting it: the audio driver setting
    * is written before the reinit that follows a change of driver, so
    * a setting that no longer says asio here means the next init will
    * be another driver's. Parking would hold the device - exclusive,
    * under ASIO - for the rest of the session while another driver
    * tries to use it; the instance is released instead. A core swap or
    * an audio setting change leaves the setting at asio, and parks. */
   if (     ad->stale
         || !string_is_equal(config_get_ptr()->arrays.audio_driver, "asio"))
   {
      RARCH_LOG("[ASIO] Driver released: %s.\n", ad->stale
            ? "it has stopped calling back"
            : "the audio driver setting is no longer asio");
      asio_destroy(ad);
      return;
   }

   if (ad->iasio)
      ASIO_CALL_STOP(ad->iasio);

   /* No retro_spsc_clear here.  The pre-port fifo_clear at this
    * site was racy with stray ASIO callbacks that may still be
    * running after ASIO_CALL_STOP returns (some drivers, notably
    * ASIO4ALL, don't synchronously join their audio thread).
    * The restart path in ra_asio_init_via_persistent calls
    * retro_spsc_clear anyway, so any stale data will be flushed
    * before the next run -- after the callback is provably
    * stopped (g_asio == NULL gates it). */

   /* Store for reuse */
   g_asio_persistent = ad;

   RARCH_LOG("[ASIO] Driver parked for reuse.\n");
}

/* A driver whose device is gone may ask for a reset, or may just stop
 * calling back. The frontend asks this a few times a second on the main
 * thread; it takes eight times in a row with nothing consumed, counted
 * rather than timed, since a driver that calls back through the main
 * thread's messages goes quiet whenever that thread is busy. The
 * instance goes with its device: with no callback left to be inside of
 * it, releasing it is safe, and it would not play again. */
static bool ra_asio_lost(void *data)
{
   ra_asio_t *ad   = (ra_asio_t *)data;
   size_t consumed = retro_atomic_load_acquire_size(&ad->consumed);
   if (     consumed != ad->lost_consumed
         || retro_atomic_load_acquire_int(&ad->is_paused))
   {
      ad->lost_consumed = consumed;
      ad->lost_polls    = 0;
      return false;
   }
   if (++ad->lost_polls < 8)
      return false;
   ad->stale = true;
   return true;
}

static bool ra_asio_use_float(void *data) { return true; }

/* Park on the eventcount the ASIO buffer-switch callback notifies,
 * until at least len bytes fit in the ring, capped at half of it so the
 * wait always ends; timed at one hardware buffer, as ra_asio_write()
 * waits. The bound stays because the callback stops notifying once
 * shutdown or is_paused is set, so a park entered after that has
 * nothing left to end it. Returns the free space then, or 0 once the
 * driver has shut down. */
static size_t ra_asio_wait_writable(void *data, size_t len)
{
   ra_asio_t *ad   = (ra_asio_t *)data;
   int64_t wait_us = 1000;
   size_t avail;
   int laps        = ASIO_WAIT_LAPS;

   if (!ad || !ad->ring_initialized)
      return 0;
   if (ad->sample_rate)
   {
      wait_us = (int64_t)ad->buffer_frames * 1000000 / ad->sample_rate;
      if (wait_us < 1000)
         wait_us = 1000;
   }
   if (len > ad->ring_size / 2)
   {
      size_t cap  = ad->ring_size / 2;
      size_t pass = (size_t)retro_atomic_load_acquire_size(&ad->ring_pass_room);
      /* a whole pass, where the frontend was allowed one */
      if (pass > cap)
         cap = pass;
      if (len > cap)
         len = cap;
   }
   /* A pass's room takes a pass to come, not a period: the bound is
    * twice the time to free what is waited for, a period at the least */
   if (ad->sample_rate && ad->channels)
   {
      int64_t need = (int64_t)(len / (ad->channels * sizeof(float)))
            * 2000000 / ad->sample_rate;
      if (need > wait_us)
         wait_us = need;
   }

   for (;;)
   {
      /* Shut down or paused, the callback drains nothing and notifies
       * nothing: no space is coming from this call. */
      if (     retro_atomic_load_acquire_int(&ad->shutdown)
            || retro_atomic_load_acquire_int(&ad->is_paused))
         return 0;
      avail = asio_ring_room(ad);
      if (avail >= len)
         return avail;
      /* No room after this many periods: the driver is not calling
       * back, and the pass is handed back rather than waited on. */
      if (--laps < 0)
         return 0;
      {
         /* Registered before the ring and the flags are read again, so
          * a callback that drains from here on cannot be slept
          * through. The two returns above are the reasons this stays
          * bounded: nothing notifies once shutdown or is_paused is
          * set. */
         int key;
         /* What the ring must have free, raw, for this to return:
          * published before the look below, so the gated notify in
          * the buffer switch cannot be missed. */
         retro_atomic_store_release_size(&ad->park_want, len
               + (ad->ring.capacity - ad->ring_size
                  - (size_t)retro_atomic_load_acquire_size(&ad->ring_pass_room)));
         key = retro_eventcount_prepare_wait(&ad->park);
         if (     asio_ring_room(ad) >= len
               || retro_atomic_load_acquire_int(&ad->shutdown)
               || retro_atomic_load_acquire_int(&ad->is_paused))
            retro_eventcount_cancel_wait(&ad->park);
         else
            retro_eventcount_commit_wait_timeout(&ad->park, key, wait_us);
         retro_atomic_store_release_size(&ad->park_want, 0);
      }
   }
}

static size_t ra_asio_underruns(void *data)
{
   ra_asio_t *ad = (ra_asio_t*)data;
   return ad ? retro_atomic_load_acquire_size(&ad->underruns) : 0;
}

/* The device clock, for the statistics overlay. */
static bool ra_asio_device_clock_ppm(void *data, double *ppm)
{
   ra_asio_t *ad = (ra_asio_t*)data;
   int v;
   if (!ad)
      return false;
   v = retro_atomic_load_acquire_int(&ad->clk_ppm);
   if (v == AUDIO_CLOCK_PPM_NONE)
      return false;
   *ppm = (double)v;
   return true;
}

static size_t ra_asio_frames_consumed(void *data)
{
   ra_asio_t *ad = (ra_asio_t *)data;
   return ad ? retro_atomic_load_acquire_size(&ad->consumed) : 0;
}

static size_t ra_asio_write_avail(void *data)
{
   ra_asio_t *ad = (ra_asio_t *)data;
   size_t room, pass;
   if (!ad || !ad->ring_initialized)
      return 0;
   /* the ring as rate control knows it: without the pass room */
   room = asio_ring_room(ad);
   pass = (size_t)retro_atomic_load_acquire_size(&ad->ring_pass_room);
   return room > pass ? room - pass : 0;
}

/* Lets the ring take a whole pass of the frontend's past ring_size: see
 * set_pass_bytes in audio_driver.h. The buffer switch takes a period at
 * a time whatever the ring holds, so this moves where the audio in
 * flight waits, not how much there is. The writer, the ring's producer,
 * is the only caller. */
static size_t ra_asio_set_pass_bytes(void *data, size_t bytes)
{
   ra_asio_t *ad = (ra_asio_t *)data;
   size_t frame, max;
   if (!ad || !ad->ring_initialized || !ad->channels)
      return 0;
   frame = ad->channels * sizeof(float);
   max   = (size_t)ASIO_PASS_FRAMES * frame;
   if (bytes > max)
      bytes = max;
   bytes -= bytes % frame;
   retro_atomic_store_release_size(&ad->ring_pass_room, bytes);
   return bytes;
}

static size_t ra_asio_buffer_size(void *data)
{
   ra_asio_t *ad = (ra_asio_t *)data;
   if (!ad)
      return 0;
   return ad->ring_size;
}

static void *ra_asio_device_list_new(void *data)
{
   int i, num;
   asio_driver_entry_t drivers[ASIO_MAX_DRIVERS];
   bool com_init = false;
   struct audio_device_list *sl = audio_device_list_new();

   if (!sl)
      return NULL;

   if (SUCCEEDED(CoInitialize(NULL)))
      com_init = true;

   num = asio_enumerate_drivers(drivers, ASIO_MAX_DRIVERS);

   for (i = 0; i < num; i++)
      audio_device_list_append(sl, drivers[i].name, 0);

   if (com_init)
      CoUninitialize();

   return sl;
}

static void ra_asio_device_list_free(void *data, void *slp)
{
   struct audio_device_list *sl = (struct audio_device_list *)slp;
   if (sl)
      audio_device_list_free(sl);
}

static uint32_t asio_layout(void *data)
{
   ra_asio_t *ad = (ra_asio_t*)data;
   return (ad && ad->channels > 2) ? ad->layout : AUDIO_LAYOUT_STEREO;
}

audio_driver_t audio_asio = {
   ra_asio_init,
   ra_asio_write,
   ra_asio_stop,
   ra_asio_start,
   ra_asio_alive,
   ra_asio_set_nonblock_state,
   ra_asio_free,
   ra_asio_use_float,
   "asio",
   ra_asio_device_list_new,
   ra_asio_device_list_free,
   ra_asio_write_avail,
   ra_asio_buffer_size,
   NULL, /* write_raw — ASIO cannot dynamically adjust sample rate
         * for A/V sync rate control.  Software resampler handles it. */
   ra_asio_wait_writable,
   ra_asio_frames_consumed,
   ra_asio_underruns,
   asio_layout,
   NULL, /* frames_consumed_fallback */
   ra_asio_device_clock_ppm,
   NULL, /* thread_grant */
   ra_asio_write_begin,
   ra_asio_write_end,
   NULL, /* presentation_position */
   ra_asio_set_pass_bytes,
   true,  /* lend_complete */
   false, /* lend_tail_readable */
   NULL,  /* queue_write_avail */
   ra_asio_lost
};

/* Called from the menu to open the ASIO driver's control panel.
 * This allows the user to select the output device, configure
 * buffer sizes, and adjust driver-specific settings.  Essential
 * for drivers like ASIO4ALL that require the user to enable
 * specific audio endpoints before streaming can work. */
bool audio_asio_open_control_panel(void)
{
   ra_asio_t *ad = g_asio ? g_asio : g_asio_persistent;
   if (ad && ad->iasio)
   {
      RARCH_LOG("[ASIO] Opening driver control panel...\n");
      ASIO_CALL_CONTROL_PANEL(ad->iasio);
      RARCH_LOG("[ASIO] Control panel closed.\n");
      return true;
   }
   RARCH_WARN("[ASIO] Cannot open control panel: driver not initialized.\n");
   return false;
}

/* The device's name for output channel ch - "Analog 1", "SPDIF L" -
 * from the running or parked instance, for the menu to show beside the
 * output channel setting. False, and buf untouched, when no instance
 * exists or the channel does not. */
bool audio_asio_output_channel_name(unsigned ch, char *buf, size_t len)
{
   ra_asio_t *ad = g_asio ? g_asio : g_asio_persistent;
   ASIOChannelInfo info;
   if (!ad || !ad->iasio || (long)ch >= ad->out_channels)
      return false;
   info.channel = (long)ch;
   info.isInput = ASIOFalse;
   if (ASIO_CALL_GET_CHANNEL_INFO(ad->iasio, &info) != ASE_OK)
      return false;
   strlcpy(buf, info.name, len);
   return true;
}

/* The device's output count, or 0 with no instance. */
unsigned audio_asio_output_channel_count(void)
{
   ra_asio_t *ad = g_asio ? g_asio : g_asio_persistent;
   return (ad && ad->iasio && ad->out_channels > 0) ? (unsigned)ad->out_channels : 0;
}

#endif /* HAVE_ASIO */

#ifdef HAVE_MICROPHONE
static void *asio_mic_init(void) { return &microphone_asio; }
static void asio_mic_free(void *ctx) {}

static void *asio_mic_open(void *ctx, const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   if (!ctx || !new_rate || !g_asio || g_asio->capture_type < 0 ||
         asio_mic_channel(device) != g_asio->capture_channel)
      return NULL;
   *new_rate = g_asio->sample_rate;
   retro_atomic_store_release_int(&asio_mic_rate, (int)*new_rate);
   return &asio_mic_queue;
}

static bool asio_mic_alive(const void *ctx, const void *handle)
{
   return handle && (retro_atomic_load_acquire_int(&asio_mic_queue.take) & 1);
}
static bool asio_mic_start(void *ctx, void *m) { return mic_blocks_state(m, true); }
static bool asio_mic_stop(void *ctx, void *m) { return mic_blocks_state(m, false); }
static void asio_mic_close(void *ctx, void *m) { mic_blocks_state(m, false); }

microphone_driver_t microphone_asio = {
   asio_mic_init, asio_mic_free, mic_blocks_read, "asio", NULL, NULL,
   asio_mic_open, asio_mic_close, asio_mic_alive, asio_mic_start, asio_mic_stop,
   mic_blocks_float, NULL, NULL, mic_blocks_release, true, mic_blocks_borrow
};
#endif
