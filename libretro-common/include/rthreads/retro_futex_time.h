/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (retro_futex_time.h).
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

/* The timeout of a raw futex syscall.
 *
 * The kernel reads the one of __NR_futex in its own layout: two longs.
 * struct timespec is the C library's, and on a 32-bit system whose time_t
 * is 64-bit it is 16 bytes where the kernel reads 8, so it cannot be
 * handed over as it is. RETRO_FUTEX_TIME gives what the kernel reads;
 * where the two are the same it is @ts itself.
 *
 * For Linux, where the caller makes the syscall itself. */

#ifndef __LIBRETRO_SDK_FUTEX_TIME_H
#define __LIBRETRO_SDK_FUTEX_TIME_H

#include <limits.h>
#include <stdint.h>
#include <time.h>
#include <sys/syscall.h>

#include <retro_inline.h>

/* A 32-bit system newer than the two-long call has the 64-bit one only.
 * x32's own call takes struct timespec. */
#if defined(__NR_futex)
#define RETRO_FUTEX_NR __NR_futex
#elif defined(__NR_futex_time64)
#define RETRO_FUTEX_NR __NR_futex_time64
#endif
#if defined(__NR_futex_time64) && defined(RETRO_FUTEX_NR)
#if RETRO_FUTEX_NR == __NR_futex_time64
#define RETRO_FUTEX_TIME64 1
#endif
#endif

#if LONG_MAX > 2147483647L || (defined(__x86_64__) && defined(__ILP32__))
typedef struct timespec retro_futex_time_t;
#define RETRO_FUTEX_TIME(out, ts) ((void)(out), (ts))
#else
typedef struct retro_futex_time
{
#ifdef RETRO_FUTEX_TIME64
   int64_t tv_sec;
   int64_t tv_nsec;
#else
   long tv_sec;
   long tv_nsec;
#endif
} retro_futex_time_t;

static INLINE const retro_futex_time_t *retro_futex_time(
      retro_futex_time_t *out, const struct timespec *ts)
{
   out->tv_sec  = ts->tv_sec;
   out->tv_nsec = ts->tv_nsec;
   if ((int64_t)out->tv_sec != (int64_t)ts->tv_sec)   /* does not fit */
   {
      out->tv_sec  = INT32_MAX;
      out->tv_nsec = 999999999L;
   }
   return out;
}
#define RETRO_FUTEX_TIME(out, ts) retro_futex_time((out), (ts))
#endif

#endif
