/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Alfred Agrell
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

#ifndef __STDC_LIMIT_MACROS
#define __STDC_LIMIT_MACROS
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>
#include <memalign.h>
#include <compat/strl.h>
#include <compat/intrinsics.h>

#include "state_manager.h"
#include "msg_hash.h"
#include "core.h"
#include "core_info.h"
#include "retroarch.h"
#include "verbosity.h"
#include "content.h"
#include "core_session.h"
#include "audio/audio_driver.h"

#ifdef HAVE_NETWORKING
#include "network/netplay/netplay.h"
#endif

/* This makes Valgrind throw errors if a core overflows its savestate size. */
/* Keep it off unless you're chasing a core bug, it slows things down. */
#define STRICT_BUF_SIZE 0

struct state_manager_pool
{
   uint8_t *blocks;
   unsigned *holds;
   size_t stride;
   size_t blocksize;
   unsigned count;
   unsigned refs;
};

/* A dirty run of this many words or more is copied with memcpy; a
 * shorter one by the loop, which for the few-word runs that dominate
 * a delta costs less than a call. */
#ifndef STATE_MANAGER_MEMCPY_WORDS
#define STATE_MANAGER_MEMCPY_WORDS 32
#endif

#ifndef UINT16_MAX
#define UINT16_MAX 0xffff
#endif

#ifndef UINT32_MAX
#define UINT32_MAX 0xffffffffu
#endif

#if defined(__x86_64__) || defined(__i386__) || defined(__i486__) || defined(__i686__) || defined(_M_IX86) || defined(_M_AMD64) || defined(_M_X64)
#define CPU_X86
#endif

/* Other arches SIGBUS (usually) on unaligned accesses. */
#ifndef CPU_X86
#define NO_UNALIGNED_MEM
#endif

#if __SSE2__
#include <emmintrin.h>
/* An AVX2 scanner doubles the bytes compared per iteration. It is selected at
 * runtime, and is only built where the compiler can emit an AVX2 function
 * without raising the baseline ISA for the whole file. */
#if (defined(__GNUC__) || defined(__clang__)) && (defined(__i386__) || defined(__x86_64__))
#include <immintrin.h>
#include <features/features_cpu.h>
#if defined(__clang__) && (defined(__SCE__) || defined(_MSC_VER))
/* Clang's immintrin.h for PlayStation and clang-cl only declares the
 * intrinsics of ISAs enabled for the whole build, so per-function
 * targets cannot reach them; build a tier only when the baseline has it. */
#ifdef __AVX2__
#define STATE_MANAGER_HAVE_AVX2_SCAN 1
#endif
#if defined(__AVX512F__) && defined(__AVX512BW__)
#define STATE_MANAGER_HAVE_AVX512_SCAN 1
#endif
#else
#define STATE_MANAGER_HAVE_AVX2_SCAN 1
/* AVX-512BW intrinsics need GCC 5 or Clang 4. RETRO_SIMD_AVX512 promises
 * BW, so the flag alone gates the scanner at runtime. */
#if (defined(__clang__) && __clang_major__ >= 4) \
   || (!defined(__clang__) && __GNUC__ >= 5)
#define STATE_MANAGER_HAVE_AVX512_SCAN 1
#endif
#endif
#endif
#endif

/* Tail padding on each block, in bytes. Must be >= the widest vector load
 * find_change() or find_same() can issue (64 for AVX-512). */
#define STATE_MANAGER_SCAN_PAD 64

/* The scan tiers are compiled as whole copies of raw_compress (below), so
 * the scans must inline into each copy: a call per scan costs more than
 * the scan on a densely dirty state. */
#ifdef STATE_MANAGER_HAVE_AVX2_SCAN
#define STATE_MANAGER_SCAN_INLINE static INLINE __attribute__((always_inline))
#else
#define STATE_MANAGER_SCAN_INLINE static INLINE
#endif

/* There's no equivalent in libc, you'd think so ...
 * std::mismatch exists, but it's not optimized at all. */
#ifdef STATE_MANAGER_HAVE_AVX2_SCAN
__attribute__((target("avx2")))
static INLINE size_t find_change_avx2(const uint16_t *a, const uint16_t *b)
{
   const __m256i *a256;
   const __m256i *b256;
   /* Dirty states call this every few words; a 16-byte look first keeps
    * those short scans at SSE2 latency before going wide. */
   uint32_t head = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(
            _mm_loadu_si128((const __m128i*)a),
            _mm_loadu_si128((const __m128i*)b)));

   if (head != 0xffff)
      return (size_t)compat_ctz(~head & 0xffff) >> 1;
   head = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(
            _mm256_loadu_si256((const __m256i*)(a + 8)),
            _mm256_loadu_si256((const __m256i*)(b + 8))));
   if (head != 0xffffffffu)
      return (16 + (size_t)compat_ctz(~head)) >> 1;

   /* The first 48 bytes are equal; step back to the 32-byte boundary
    * inside them so the loads below never straddle a line. */
   a256 = (const __m256i*)((uintptr_t)(a + 24) & ~(uintptr_t)31);
   b256 = (const __m256i*)((const uint8_t*)b
         + ((const uint8_t*)a256 - (const uint8_t*)a));

   for (;;)
   {
      __m256i v0    = _mm256_loadu_si256(a256);
      __m256i v1    = _mm256_loadu_si256(b256);
      __m256i c     = _mm256_cmpeq_epi8(v0, v1);
      uint32_t mask = (uint32_t)_mm256_movemask_epi8(c);

      if (mask != 0xffffffffu)
      {
         size_t ret = ((size_t)((const uint8_t*)a256 - (const uint8_t*)a)
               + (size_t)compat_ctz(~mask));

         return (ret >> 1);
      }

      a256++;
      b256++;
   }
}

/* Same scan for the first equal 32-bit word as the SSE2 loop in
 * find_same(), eight words per step. */
__attribute__((target("avx2")))
static INLINE const uint32_t *find_same_avx2(const uint32_t *a, const uint32_t *b)
{
   /* A dirty run usually ends within a word or two: look at four first. */
   unsigned head = (unsigned)_mm_movemask_ps(_mm_castsi128_ps(
            _mm_cmpeq_epi32(_mm_loadu_si128((const __m128i*)a),
               _mm_loadu_si128((const __m128i*)b))));

   if (head)
      return a + compat_ctz(head);

   a += 4;
   b += 4;

   for (;;)
   {
      __m256i v0 = _mm256_loadu_si256((const __m256i*)a);
      __m256i v1 = _mm256_loadu_si256((const __m256i*)b);
      unsigned mask = (unsigned)_mm256_movemask_ps(_mm256_castsi256_ps(
               _mm256_cmpeq_epi32(v0, v1)));

      if (mask)
         return a + compat_ctz(mask);

      a += 8;
      b += 8;
   }
}

#ifdef STATE_MANAGER_HAVE_AVX512_SCAN
/* 64 bytes per compare, and the compare writes the mask directly: no
 * movemask, and the first differing byte is the lowest set bit. */
__attribute__((target("avx512f,avx512bw")))
static INLINE size_t find_change_avx512(const uint16_t *a, const uint16_t *b)
{
   const uint8_t *a8 = (const uint8_t*)a + 80;
   const uint8_t *b8 = (const uint8_t*)b + 80;
   /* Widen as the scan proves long: 16 bytes, then two 32-byte steps, and
    * only then 64. Most scans in a dirty state end in the first 80 bytes,
    * where the narrow compares answer sooner than a 64-byte one. */
   unsigned head = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(
            _mm_loadu_si128((const __m128i*)a),
            _mm_loadu_si128((const __m128i*)b)));
   uint32_t m32;

   if (head != 0xffff)
      return (size_t)compat_ctz(~head & 0xffff) >> 1;
   m32 = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(
            _mm256_loadu_si256((const __m256i*)((const uint8_t*)a + 16)),
            _mm256_loadu_si256((const __m256i*)((const uint8_t*)b + 16))));
   if (m32 != 0xffffffffu)
      return (16 + (size_t)compat_ctz(~m32)) >> 1;
   m32 = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(
            _mm256_loadu_si256((const __m256i*)((const uint8_t*)a + 48)),
            _mm256_loadu_si256((const __m256i*)((const uint8_t*)b + 48))));
   if (m32 != 0xffffffffu)
      return (48 + (size_t)compat_ctz(~m32)) >> 1;

   /* The first 80 bytes are equal; step back to the line boundary inside
    * them so every 64-byte load from here is a whole line. */
   a8 = (const uint8_t*)((uintptr_t)a8 & ~(uintptr_t)63);
   b8 = (const uint8_t*)b + (a8 - (const uint8_t*)a);

   for (;;)
   {
      __mmask64 mask = _mm512_cmpneq_epi8_mask(
            _mm512_loadu_si512((const void*)a8),
            _mm512_loadu_si512((const void*)b8));

      if (mask)
         return ((size_t)(a8 - (const uint8_t*)a)
               + compat_ctz_u64((uint64_t)mask)) >> 1;

      a8 += 64;
      b8 += 64;
   }
}

__attribute__((target("avx512f,avx512bw")))
static INLINE const uint32_t *find_same_avx512(const uint32_t *a, const uint32_t *b)
{
   /* Four words, then eight, then sixteen a step, as find_change_avx512. */
   unsigned head = (unsigned)_mm_movemask_ps(_mm_castsi128_ps(
            _mm_cmpeq_epi32(_mm_loadu_si128((const __m128i*)a),
               _mm_loadu_si128((const __m128i*)b))));

   if (head)
      return a + compat_ctz(head);
   head = (unsigned)_mm256_movemask_ps(_mm256_castsi256_ps(
            _mm256_cmpeq_epi32(_mm256_loadu_si256((const __m256i*)(a + 4)),
               _mm256_loadu_si256((const __m256i*)(b + 4)))));
   if (head)
      return a + 4 + compat_ctz(head);

   a += 12;
   b += 12;

   for (;;)
   {
      __mmask16 mask = _mm512_cmpeq_epi32_mask(
            _mm512_loadu_si512((const void*)a),
            _mm512_loadu_si512((const void*)b));

      if (mask)
         return a + compat_ctz((unsigned)mask);

      a += 16;
      b += 16;
   }
}
#endif

/* 0 = SSE2, 1 = AVX2, 2 = AVX-512BW. Read once; the CPU does not change.
 * File scope so samples/state_rewind can pin each tier the CPU allows and
 * check they all produce the same patch. */
static int state_manager_scan_cached = -1;

static int state_manager_scan_tier(void)
{
   if (state_manager_scan_cached < 0)
   {
      uint64_t cpu = cpu_features_get();
      int tier     = 0;
      if (cpu & RETRO_SIMD_AVX2)
         tier = 1;
#ifdef STATE_MANAGER_HAVE_AVX512_SCAN
      if (cpu & RETRO_SIMD_AVX512)
         tier = 2;
#endif
      state_manager_scan_cached = tier;
   }
   return state_manager_scan_cached;
}
#endif

/* 'tier' is a constant in each copy of raw_compress, so the branches on
 * it fold away. */
STATE_MANAGER_SCAN_INLINE size_t find_change(const uint16_t *a,
      const uint16_t *b, int tier)
{
#if __SSE2__
   const __m128i *a128 = (const __m128i*)a;
   const __m128i *b128 = (const __m128i*)b;

#ifdef STATE_MANAGER_HAVE_AVX512_SCAN
   if (tier == 2)
      return find_change_avx512(a, b);
#endif
#ifdef STATE_MANAGER_HAVE_AVX2_SCAN
   if (tier == 1)
      return find_change_avx2(a, b);
#endif

   for (;;)
   {
      __m128i v0    = _mm_loadu_si128(a128);
      __m128i v1    = _mm_loadu_si128(b128);
      __m128i c     = _mm_cmpeq_epi8(v0, v1);
      uint32_t mask = _mm_movemask_epi8(c);

      if (mask != 0xffff) /* Something has changed, figure out where. */
      {
         /* calculate the real offset to the differing byte */
         size_t ret = (((uint8_t*)a128 - (uint8_t*)a) |
               (compat_ctz(~mask)));

         /* and convert that to the uint16_t offset */
         return (ret >> 1);
      }

      a128++;
      b128++;
   }
#else
   const uint16_t *a_org = a;
   (void)tier;
#ifdef NO_UNALIGNED_MEM
   while (((uintptr_t)a & (sizeof(size_t) - 1)) && *a == *b)
   {
      a++;
      b++;
   }
   if (*a == *b)
#endif
   {
      const size_t *a_big = (const size_t*)a;
      const size_t *b_big = (const size_t*)b;

      while (*a_big == *b_big)
      {
         a_big++;
         b_big++;
      }
      a = (const uint16_t*)a_big;
      b = (const uint16_t*)b_big;

      while (*a == *b)
      {
         a++;
         b++;
      }
   }
   return a - a_org;
#endif
}

STATE_MANAGER_SCAN_INLINE size_t find_same(const uint16_t *a,
      const uint16_t *b, int tier)
{
   const uint16_t *a_org = a;
   (void)tier;
#ifdef NO_UNALIGNED_MEM
   if (((uintptr_t)a & (sizeof(uint32_t) - 1)) && *a != *b)
   {
      a++;
      b++;
   }
   if (*a != *b)
#endif
   {
      /* With this, it's random whether two consecutive identical
       * words are caught.
       *
       * Luckily, compression rate is the same for both cases, and
       * three is always caught.
       *
       * (We prefer to miss two-word blocks, anyways; fewer iterations
       * of the outer loop, as well as in the decompressor.) */
      const uint32_t *a_big = (const uint32_t*)a;
      const uint32_t *b_big = (const uint32_t*)b;

#if __SSE2__
      /* Four words per iteration. The granularity stays 32-bit -- the lane
       * mask is per word, so this stops at exactly the word the scalar loop
       * would, which the compressed output depends on. The wider scans keep
       * that granularity. */
#ifdef STATE_MANAGER_HAVE_AVX2_SCAN
      if (tier)
      {
         const uint32_t *hit =
#ifdef STATE_MANAGER_HAVE_AVX512_SCAN
            (tier == 2) ? find_same_avx512(a_big, b_big) :
#endif
            find_same_avx2(a_big, b_big);
         b_big += hit - a_big;
         a_big  = hit;
      }
      else
#endif
      for (;;)
      {
         __m128i v0 = _mm_loadu_si128((const __m128i*)a_big);
         __m128i v1 = _mm_loadu_si128((const __m128i*)b_big);
         int mask   = _mm_movemask_ps(_mm_castsi128_ps(
                  _mm_cmpeq_epi32(v0, v1)));

         if (mask)
         {
            unsigned lane = (unsigned)compat_ctz((unsigned)mask);

            a_big += lane;
            b_big += lane;
            break;
         }

         a_big += 4;
         b_big += 4;
      }
#else
      while (*a_big != *b_big)
      {
         a_big++;
         b_big++;
      }
#endif
      a = (const uint16_t*)a_big;
      b = (const uint16_t*)b_big;

      if (a != a_org && a[-1] == b[-1])
      {
         a--;
         b--;
      }
   }
   return a - a_org;
}

/* Adds two sizes, or reports that the sum does not fit. */
static bool state_manager_size_add(size_t a, size_t b, size_t *out)
{
   if (a > (size_t)-1 - b)
      return false;
   *out = a + b;
   return true;
}

/* Multiplies two sizes, or reports that the product does not fit. */
static bool state_manager_size_mul(size_t a, size_t b, size_t *out)
{
   if (b && a > (size_t)-1 / b)
      return false;
   *out = a * b;
   return true;
}

/* Returns the maximum compressed size of a savestate.
 * It is very likely to compress to far less.
 *
 * Every term derives from @uncomp, which reaches here from a core's
 * retro_serialize_size(), so the roundings and the per-block overhead
 * are added and multiplied under check. Returns 0 when the answer does
 * not fit a size_t; a real answer always carries the three closing
 * uint16_t and so is never 0. */
static size_t state_manager_raw_maxsize(size_t uncomp)
{
   /* bytes covered by a compressed block */
   const size_t maxcblkcover = UINT16_MAX * sizeof(uint16_t);
   size_t uncomp16;
   size_t maxcblks;
   size_t overhead;
   size_t total;

   /* uncompressed size, rounded to 16 bits */
   if (!state_manager_size_add(uncomp, sizeof(uint16_t) - 1, &uncomp16))
      return 0;
   uncomp16 &= -sizeof(uint16_t);

   /* number of blocks */
   if (!state_manager_size_add(uncomp, maxcblkcover - 1, &maxcblks))
      return 0;
   maxcblks /= maxcblkcover;

   /* two u16 overhead per block */
   if (!state_manager_size_mul(maxcblks, sizeof(uint16_t) * 2, &overhead))
      return 0;
   if (!state_manager_size_add(uncomp16, overhead, &total))
      return 0;
   /* three u16 to end it */
   if (!state_manager_size_add(total, sizeof(uint16_t) * 3, &total))
      return 0;

   return total;
}

/*
 * A reverse delta. Takes two savestates, 'src' the older and 'dst' the
 * newer, and creates a patch that, applied to a copy of 'dst', restores
 * 'src': the patch stores the old words of every run that differs, so
 * a rewind step applies it to the current state to get the previous
 * one. The next push swaps the blocks, so the block that was 'dst'
 * becomes 'src' for the following patch.
 *
 * 'patch' must be size 'state_manager_raw_maxsize(len)' or more.
 * Returns the number of bytes actually written to 'patch'.
 */
STATE_MANAGER_SCAN_INLINE size_t state_manager_raw_compress_tier(
      const void *src, const void *dst, size_t len, void *patch, int tier)
{
   const uint16_t  *old16 = (const uint16_t*)src;
   const uint16_t  *new16 = (const uint16_t*)dst;
   uint16_t *compressed16 = (uint16_t*)patch;
   size_t          num16s = (len + sizeof(uint16_t) - 1)
      / sizeof(uint16_t);

   while (num16s)
   {
      size_t i, changed;
      size_t skip = find_change(old16, new16, tier);

      if (skip >= num16s)
         break;

      old16  += skip;
      new16  += skip;
      num16s -= skip;

      if (skip > UINT16_MAX)
      {
         /* This will make it scan the entire thing again,
          * but it only hits on 8GB unchanged data anyways,
          * and if you're doing that, you've got bigger problems. */
         if (skip > UINT32_MAX)
            skip         = UINT32_MAX;

         *compressed16++ = 0;
         *compressed16++ = skip;
         *compressed16++ = skip >> 16;
         continue;
      }

      changed = find_same(old16, new16, tier);
      if (changed > UINT16_MAX)
         changed = UINT16_MAX;

      *compressed16++ = changed;
      *compressed16++ = skip;

      /* The typical dirty run is a few words, where a call costs more
       * than the loop; a long one - a framebuffer, a redrawn tilemap -
       * is a copy. */
      if (changed >= STATE_MANAGER_MEMCPY_WORDS)
         memcpy(compressed16, old16, changed * sizeof(uint16_t));
      else
         for (i = 0; i < changed; i++)
            compressed16[i] = old16[i];

      old16        += changed;
      new16        += changed;
      num16s       -= changed;
      compressed16 += changed;
   }

   compressed16[0]  = 0;
   compressed16[1]  = 0;
   compressed16[2]  = 0;

   return (uint8_t*)(compressed16 + 3) - (uint8_t*)patch;
}

#ifdef STATE_MANAGER_HAVE_AVX2_SCAN
/* flatten pulls the scans in: they share this target, but a plain
 * always_inline cannot reach them through the baseline copy. */
__attribute__((target("avx2"), flatten))
static size_t state_manager_raw_compress_avx2(const void *src,
      const void *dst, size_t len, void *patch)
{
   return state_manager_raw_compress_tier(src, dst, len, patch, 1);
}
#endif

#ifdef STATE_MANAGER_HAVE_AVX512_SCAN
__attribute__((target("avx512f,avx512bw"), flatten))
static size_t state_manager_raw_compress_avx512(const void *src,
      const void *dst, size_t len, void *patch)
{
   return state_manager_raw_compress_tier(src, dst, len, patch, 2);
}
#endif

static size_t state_manager_raw_compress(const void *src,
      const void *dst, size_t len, void *patch)
{
#ifdef STATE_MANAGER_HAVE_AVX2_SCAN
   switch (state_manager_scan_tier())
   {
#ifdef STATE_MANAGER_HAVE_AVX512_SCAN
      case 2:
         return state_manager_raw_compress_avx512(src, dst, len, patch);
#endif
      case 1:
         return state_manager_raw_compress_avx2(src, dst, len, patch);
      default:
         break;
   }
#endif
   return state_manager_raw_compress_tier(src, dst, len, patch, 0);
}

/*
 * Takes 'patch' from a previous call to 'state_manager_raw_compress'
 * and applies it to 'data' ('src' from that call),
 * yielding 'dst' in that call.
 *
 * If the given arguments do not match a previous call to
 * state_manager_raw_compress(), anything at all can happen.
 */
/* Applies a patch to 'data', a block of 'len' bytes. Two passes: the
 * first walks every token and checks that each run of changed words
 * and each skip stays inside the block and that the record ends inside
 * 'patch_len' bytes; the second writes. A record that fails the first
 * pass changes nothing and returns false, so a corrupted ring cannot
 * write past the block, nor leave it half-applied. */
static bool state_manager_raw_decompress(const void *patch, size_t patch_len,
      void *data, size_t len)
{
   const uint16_t *patch16 = (const uint16_t*)patch;
   const uint16_t *p       = patch16;
   size_t patch_words      = patch_len / sizeof(uint16_t);
   size_t words            = len / sizeof(uint16_t);
   size_t at               = 0;
   uint16_t *out16         = (uint16_t*)data;

   for (;;)
   {
      uint16_t numchanged;
      if ((size_t)(p - patch16) >= patch_words)
         return false;
      numchanged = *p++;
      if (numchanged)
      {
         uint16_t skip;
         if ((size_t)(p - patch16) + 1 + numchanged > patch_words)
            return false;
         skip = *p++;
         if (skip > words - at)
            return false;
         at += skip;
         if (numchanged > words - at)
            return false;
         at += numchanged;
         p  += numchanged;
      }
      else
      {
         uint32_t numunchanged;
         if ((size_t)(p - patch16) + 2 > patch_words)
            return false;
         numunchanged = p[0] | ((uint32_t)p[1] << 16);
         if (!numunchanged)
            break;
         p += 2;
         if (numunchanged > words - at)
            return false;
         at += numunchanged;
      }
   }

   for (p = patch16;;)
   {
      uint16_t numchanged = *(p++);

      if (numchanged)
      {
         uint16_t i;

         out16       += *p++;

         /* The typical run is a few words, where a call costs more
          * than the loop; a long one is a copy. */
         if (numchanged >= STATE_MANAGER_MEMCPY_WORDS)
            memcpy(out16, p, numchanged * sizeof(uint16_t));
         else
            for (i = 0; i < numchanged; i++)
               out16[i]  = p[i];

         p           += numchanged;
         out16       += numchanged;
      }
      else
      {
         uint32_t numunchanged = p[0] | ((uint32_t)p[1] << 16);

         if (!numunchanged)
            break;
         p       += 2;
         out16   += numunchanged;
      }
   }
   return true;
}

/* The start offsets point to 'nextstart' of any given compressed frame.
 * Each uint16 is stored native endian; anything that claims any other
 * endianness refers to the endianness of this specific item.
 * The uint32 is stored little endian.
 *
 * Each size value is stored native endian if alignment is not enforced;
 * if it is, they're little endian.
 *
 * The start of the buffer contains a size pointing to the end of the
 * buffer; the end points to its start.
 *
 * Wrapping is handled by returning to the start of the buffer if the
 * compressed data could potentially hit the edge;
 *
 * if the compressed data could potentially overwrite the tail pointer,
 * the tail retreats until it can no longer collide.
 *
 * This means that on average, ~2 * maxcompsize is
 * unused at any given moment. */

/* These are called very few constant times per frame,
 * keep it as simple as possible. */
static INLINE void write_size_t(void *ptr, size_t val)
{
   memcpy(ptr, &val, sizeof(val));
}

static INLINE size_t read_size_t(const void *ptr)
{
   size_t ret;

   memcpy(&ret, ptr, sizeof(ret));
   return ret;
}

static struct state_manager_pool *state_manager_pool_new(
      size_t blocksize, size_t stride, unsigned count)
{
   struct state_manager_pool *pool;
   size_t bytes, meta;
   unsigned i;
   if (!state_manager_size_mul(count, sizeof(unsigned), &meta)
         || !state_manager_size_add(meta, sizeof(*pool), &meta)
         || !state_manager_size_add(meta, 63, &meta)
         || !state_manager_size_mul(count, stride, &bytes))
      return NULL;
   meta &= ~(size_t)63;
   if (!state_manager_size_add(meta, bytes, &bytes)
         || bytes > (size_t)-1 - 64 - sizeof(uintptr_t))
      return NULL;
   if (!(pool = (struct state_manager_pool*)memalign_alloc(64, bytes)))
      return NULL;
   /* Prefault the arena before it can enter the frame path. */
   memset(pool, 0, bytes);
   pool->blocks    = (uint8_t*)pool + meta;
   pool->holds     = (unsigned*)(pool + 1);
   pool->stride    = stride;
   pool->blocksize = blocksize;
   pool->count     = count;
   pool->refs      = 1;
   for (i = 0; i < count; i++)
      ((uint16_t*)(pool->blocks + i * stride))[blocksize / 2 + 3] = (uint16_t)i;
   return pool;
}

void state_manager_pool_release(struct state_manager_pool *pool)
{
   if (pool && !--pool->refs)
      memalign_free(pool);
}

void state_manager_lease_release(struct state_manager_lease *lease)
{
   struct state_manager_pool *pool = lease->pool;
   if (!pool)
      return;
   pool->holds[lease->slot]--;
   lease->pool = NULL;
   lease->data = NULL;
   state_manager_pool_release(pool);
}

bool state_manager_lease_acquire(struct state_manager_pool *pool,
      struct state_manager_lease *lease, size_t size)
{
   unsigned i;
   if (!pool || lease->pool || size > pool->blocksize)
      return false;
   for (i = 0; i < pool->count; i++)
      if (!pool->holds[i])
      {
         pool->holds[i] = 1;
         pool->refs++;
         lease->pool = pool;
         lease->slot = i;
         lease->data = pool->blocks + i * pool->stride;
         return true;
      }
   return false;
}

/* A reader keeps its bytes; only a rewind needs to copy them before writing. */
static bool state_manager_writable(state_manager_t *state,
      uint8_t **block, bool preserve)
{
   struct state_manager_pool *pool = state->pool;
   unsigned slot = (unsigned)((*block - pool->blocks) / pool->stride);
   unsigned i;
   if (pool->holds[slot] == 1)
      return true;
   for (i = 0; i < pool->count; i++)
      if (!pool->holds[i])
      {
         uint8_t *next = pool->blocks + i * pool->stride;
         if (preserve)
            memcpy(next, *block, pool->blocksize);
         pool->holds[slot]--;
         pool->holds[i] = 1;
         *block = next;
         return true;
      }
   return false;
}

struct state_manager_pool *state_manager_reserve_leases(
      struct state_manager_rewind_state *rewind_st,
      unsigned count, size_t core_size)
{
   state_manager_t *state;
   struct state_manager_pool *pool, *old;
   if (!rewind_st || !(state = rewind_st->state) || state->keeper || !count
         || count > UINT16_MAX - 2 || !core_size
         || core_size > state->blocksize)
      return NULL;
   old = state->pool;
   if (old->count < count + 2)
   {
      if (old->refs != 1 || !(pool = state_manager_pool_new(
                  state->blocksize, old->stride, count + 2)))
         return NULL;
      /* Only the ring's base is live; the other slot is scratch. */
      if (state->thisblock_initialized)
         memcpy(pool->blocks, state->thisblock, state->blocksize);
      pool->holds[0]   = pool->holds[1] = 1;
      state->pool      = pool;
      state->thisblock = pool->blocks;
      state->nextblock = pool->blocks + pool->stride;
      state_manager_pool_release(old);
   }
   state->pool->refs++;
   return state->pool;
}

static uint8_t *state_manager_kept_slot(const state_manager_t *state, unsigned i)
{
   return state->data + ((state->kept_first + i) % state->kept_slots)
         * state->blocksize;
}

static void state_manager_kept_release(state_manager_t *state, unsigned i)
{
   size_t size      = 0;
   uint8_t *slot    = state_manager_kept_slot(state, i);
   const void *core = content_rewind_state_core(slot, state->blocksize, &size);
   if (core)
      state->keeper->release(core, size);
   memset(slot, 0, 8);
}

static void state_manager_kept_settle(state_manager_t *state)
{
   if (state->kept_popped)
      state_manager_kept_release(state, state->entries);
   state->kept_popped = false;
}

static void state_manager_kept_clear(state_manager_t *state)
{
   state_manager_kept_settle(state);
   while (state->entries)
      state_manager_kept_release(state, --state->entries);
}

/* The newest goes when the next is asked for: it is loaded until then. The
 * oldest stays, and is gone back to again and again. */
static bool state_manager_kept_pop(state_manager_t *state, const void **data)
{
   state_manager_kept_settle(state);
   *data = state->entries
         ? state_manager_kept_slot(state, state->entries - 1) : NULL;
   if (state->entries < 2)
      return false;
   state->entries--;
   state->kept_popped = true;
   return true;
}

static void *state_manager_kept_next(state_manager_t *state)
{
   state_manager_kept_settle(state);
   if (state->entries == state->kept_slots)
   {
      state_manager_kept_release(state, 0);
      state->kept_first = (state->kept_first + 1) % state->kept_slots;
      state->entries--;
   }
   return state_manager_kept_slot(state, state->entries);
}

static state_manager_t *state_manager_new_kept(size_t state_size,
      size_t buffer_size, const struct state_manager_keeper *keeper)
{
   state_manager_t *state;
   size_t stride, slots;
   if (!state_manager_size_add(state_size, 15, &stride))
      return NULL;
   stride &= ~(size_t)15;
   slots   = buffer_size / stride;
   if (slots > keeper->max_states)
      slots = keeper->max_states;
   if (slots < 2 || !(state = (state_manager_t*)calloc(1, sizeof(*state))))
      return NULL;
   if (!(state->data = (uint8_t*)calloc(slots, stride)))
   {
      free(state);
      return NULL;
   }
   state->keeper     = keeper;
   state->blocksize  = stride;
   state->kept_slots = (unsigned)slots;
   return state;
}

static void state_manager_free(state_manager_t *state)
{
   if (!state)
      return;

   if (state->keeper)
      state_manager_kept_clear(state);
   if (state->data)
      free(state->data);
   if (state->pool)
   {
      struct state_manager_pool *pool = state->pool;
      pool->holds[(state->thisblock - pool->blocks) / pool->stride]--;
      pool->holds[(state->nextblock - pool->blocks) / pool->stride]--;
      state_manager_pool_release(pool);
      state->pool = NULL;
   }
#if STRICT_BUF_SIZE
   if (state->debugblock)
      free(state->debugblock);
   state->debugblock = NULL;
#endif
   state->data       = NULL;
   state->thisblock  = NULL;
   state->nextblock  = NULL;
}

static state_manager_t *state_manager_new(
      size_t state_size, size_t buffer_size)
{
   size_t max_comp_size, block_size, alloc_size, single_block_alloc;
   uint8_t *state_data    = NULL;
   state_manager_t *state = (state_manager_t*)calloc(1, sizeof(*state));

   if (!state)
      return NULL;

   /* state_size is whatever the core answered retro_serialize_size()
    * with. The block layout, the sentinel positions and the two-block
    * doubling all derive from it, and an unchecked derivation wraps to
    * an allocation smaller than the offsets computed from the same
    * numbers, so each step is taken under check and a size that cannot
    * be laid out is refused. */
   if (!state_manager_size_add(state_size, sizeof(uint16_t) - 1, &block_size))
      goto error;
   block_size        &= -sizeof(uint16_t);

   /* the compressed data is surrounded by pointers to the other side */
   if (!(max_comp_size = state_manager_raw_maxsize(state_size)))
      goto error;
   if (!state_manager_size_add(max_comp_size, sizeof(size_t) * 2,
            &max_comp_size))
      goto error;

   state_data         = (uint8_t*)malloc(buffer_size);

   if (!state_data)
      goto error;

   /* Combine thisblock and nextblock into a single allocation.
    * Each block needs: block_size rounded to uint16_t alignment, plus the
    * four sentinel uint16_t, plus STATE_MANAGER_SCAN_PAD.
    *
    * find_change() deliberately scans past the end of the logical data --
    * the caller bounds the result afterwards -- and terminates only on the
    * sentinel at byte block_size + 6. The final vector load may therefore
    * begin at that sentinel and read a full vector beyond it, so the tail
    * padding must be at least the widest load find_change can issue.
    * Keep the two in step: widening the scanner means widening this. */
   if (!state_manager_size_add(block_size,
            sizeof(uint16_t) * 4 + STATE_MANAGER_SCAN_PAD,
            &single_block_alloc))
      goto error;
   /* Both blocks start on a 64-byte line, so a scan position sits at the
    * same offset within a line in each: once the wide scans align one side
    * their loads never straddle a line on either. */
   if (!state_manager_size_add(single_block_alloc, 63, &single_block_alloc))
      goto error;
   single_block_alloc &= ~(size_t)63;
   if (!state_manager_size_mul(single_block_alloc, 2, &alloc_size))
      goto error;
   state->pool = state_manager_pool_new(block_size, single_block_alloc, 2);
   if (!state->pool)
      goto error;
   state->pool->holds[0] = state->pool->holds[1] = 1;

   state->blocksize   = block_size;
   state->maxcompsize = max_comp_size;
   state->data        = state_data;
   state->thisblock   = state->pool->blocks;
   state->nextblock   = state->pool->blocks + single_block_alloc;
   state->capacity    = buffer_size;

   state->head        = state->data + sizeof(size_t);
   state->tail        = state->data + sizeof(size_t);

#if STRICT_BUF_SIZE
   state->debugsize   = state_size;
   state->debugblock  = (uint8_t*)malloc(state_size);
#endif

   return state;

error:
   if (state_data)
      free(state_data);
   state_manager_pool_release(state->pool);
   free(state);

   return NULL;
}

static bool state_manager_pop(state_manager_t *state, const void **data)
{
   size_t start;
   uint8_t *out                 = NULL;
   const uint8_t *compressed    = NULL;

   if (state->keeper)
      return state_manager_kept_pop(state, data);

   *data                        = NULL;

   if (!state->thisblock_initialized)
      return false;

   if (state->thisblock_valid)
   {
      state->thisblock_valid    = false;
      state->entries--;
      *data                     = state->thisblock;
      return true;
   }

   *data                        = state->thisblock;
   if (state->head == state->tail)
      return false;

   start                        = read_size_t(state->head - sizeof(size_t));
   /* start comes out of the buffer itself, so it is checked by
    * subtracting from the capacity rather than adding to it: the
    * addition wraps on a corrupt value and lets the bound pass. */
   if (     state->capacity < sizeof(size_t)
         || start > state->capacity - sizeof(size_t))
      return false;
   compressed                   = state->data + start + sizeof(size_t);
   if (!state_manager_writable(state, &state->thisblock, true))
   {
      *data = NULL;
      return false;
   }
   *data                        = state->thisblock;
   out                          = state->thisblock;

   /* The record runs from its start to the size_t that pointed here;
    * a record that does not decode inside that, or inside the block,
    * is the end of the ring's usable history. */
   if (!state_manager_raw_decompress(compressed,
            (size_t)(state->head - sizeof(size_t) - compressed), out,
            state->blocksize))
      return false;

   state->head                  = state->data + start;
   state->entries--;
   return true;
}

static bool state_manager_push_where(state_manager_t *state, void **data)
{
   if (state->keeper)
   {
      *data = state_manager_kept_next(state);
      return true;
   }

   /* We need to ensure we have an uncompressed copy of the last
    * pushed state, or we could end up applying a 'patch' to wrong
    * savestate, and that'd blow up rather quickly. */

   if (!state->thisblock_valid)
   {
      const void *ignored;
      if (state_manager_pop(state, &ignored))
      {
         state->thisblock_valid = true;
         state->entries++;
      }
   }

   *data = NULL;
   if (!state_manager_writable(state, &state->nextblock, false))
      return false;
   *data = state->nextblock;
#if STRICT_BUF_SIZE
   *data = state->debugblock;
#endif
   return true;
}

/* With @repeat, for a state that did not serialize, the record changes
 * nothing: its pop repeats the newest state, so a movie, stepped back a
 * frame per pop, still finds each older state on its own frame. */
static void state_manager_push_do(state_manager_t *state, bool repeat)
{
   uint8_t *swap = NULL;

   if (state->keeper)
   {
      /* a repeat has nothing in it, so that it changes nothing */
      if (repeat)
         memset(state_manager_kept_slot(state, state->entries), 0, 8);
      if (!repeat || state->entries)
         state->entries++;
      return;
   }

   if (repeat && !state->thisblock_valid)
      return;

#if STRICT_BUF_SIZE
   if (!repeat)
      memcpy(state->nextblock, state->debugblock, state->debugsize);
#endif

   if (state->thisblock_valid)
   {
      uint8_t *compressed;
      const uint8_t *oldb, *newb;
      size_t headpos, tailpos, remaining;
      if (state->capacity < sizeof(size_t) + state->maxcompsize)
      {
         RARCH_ERR("[Rewind] %s.\n",
               msg_hash_to_str(MSG_REWIND_BUFFER_CAPACITY_INSUFFICIENT));
         return;
      }

recheckcapacity:;
      headpos   = state->head - state->data;
      tailpos   = state->tail - state->data;
      remaining = (tailpos + state->capacity -
            sizeof(size_t) - headpos - 1) % state->capacity + 1;

      if (remaining <= state->maxcompsize)
      {
         state->tail = state->data + read_size_t(state->tail);
         state->entries--;
         goto recheckcapacity;
      }

      oldb              = state->thisblock;
      newb              = state->nextblock;
      compressed        = state->head + sizeof(size_t);

      if (repeat)
      {
         memset(compressed, 0, sizeof(uint16_t) * 3);
         compressed    += sizeof(uint16_t) * 3;
      }
      else
         compressed    += state_manager_raw_compress(oldb, newb,
               state->blocksize, compressed);

      /* The next record must fit before the end of the ring without
       * folding mid-record; if it will not, the head folds to the
       * start now, and the record that starts there is dropped, as a
       * record dropped for room anywhere else is. */
      if (compressed - state->data + state->maxcompsize > state->capacity)
      {
         compressed     = state->data;
         if (state->tail == state->data + sizeof(size_t))
         {
            state->tail = state->data + read_size_t(state->tail);
            state->entries--;
         }
      }
      write_size_t(compressed, state->head-state->data);
      compressed       += sizeof(size_t);
      write_size_t(state->head, compressed-state->data);
      state->head       = compressed;
   }
   else
      state->thisblock_valid = true;

   if (!repeat)
   {
      swap                   = state->thisblock;
      state->thisblock       = state->nextblock;
      state->nextblock       = swap;
   }

   state->thisblock_initialized = true;
   state->entries++;
}

static bool state_manager_core_save(
      struct state_manager_rewind_state *rewind_st, void *state)
{
   const struct state_manager_keeper *keeper = rewind_st->state->keeper;
   bool ret;
   if (!keeper)
      return content_serialize_state_rewind(state, rewind_st->size);
   keeper->begin();
   ret = content_serialize_state_rewind(state, rewind_st->size);
   keeper->end();
   return ret;
}

static bool state_manager_core_load(
      struct state_manager_rewind_state *rewind_st, const void *state)
{
   state_manager_t *kept                     = rewind_st->state;
   const struct state_manager_keeper *keeper = kept->keeper;
   size_t size;
   bool ret;
   if (!keeper)
      return content_deserialize_state_rewind(state, rewind_st->size);
   for (;;)
   {
      if (!content_rewind_state_core(state, rewind_st->size, &size))
         return true;
      keeper->begin();
      ret = content_deserialize_state_rewind(state, rewind_st->size);
      keeper->end();
      if (ret)
         return true;
      /* It has let go of that one. Then it is the one before it. */
      if (!kept->kept_popped)
         state_manager_kept_release(kept, --kept->entries);
      state_manager_kept_pop(kept, &state);
      if (!state)
         return false;
   }
}

bool state_manager_push_kept(struct state_manager_rewind_state *rewind_st,
      const void *core, size_t core_size, int context)
{
   uint8_t *slot;
   bool ret;
   state_manager_t *kept = rewind_st->state;
   if (!kept || !kept->keeper
         || !(rewind_st->flags & STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING))
      return false;
   rewind_st->flags &= ~STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;
   if (!core || core_size > kept->blocksize
         || CONTENT_REWIND_CORE_OFFSET > kept->blocksize - core_size)
      return false;
   slot = (uint8_t*)state_manager_kept_next(kept);
   memcpy(slot + CONTENT_REWIND_CORE_OFFSET, core, core_size);
   kept->keeper->begin();
   ret  = content_wrap_state_rewind(slot, rewind_st->size, core_size, context);
   kept->keeper->end();
   if (!ret)
   {
      memset(slot, 0, 8);
      return false;
   }
   kept->entries++;
   return true;
}

void state_manager_release_kept(struct state_manager_rewind_state *rewind_st)
{
   if (rewind_st->state && rewind_st->state->keeper)
      state_manager_kept_clear(rewind_st->state);
}

void state_manager_event_init(
      struct state_manager_rewind_state *rewind_st,
      unsigned rewind_buffer_size)
{
   core_info_t *core_info = NULL;
   void *state            = NULL;

   if (!rewind_st)
      return;
   rewind_st->flags &= ~STATE_MGR_REWIND_ST_FLAG_INIT_PENDING;
   if (     (rewind_st->flags & STATE_MGR_REWIND_ST_FLAG_INIT_ATTEMPTED)
         || rewind_st->state)
      return;

   rewind_st->size               = 0;
   retro_atomic_store_release_int(&rewind_st->frame_reversed_atomic, 0);
   rewind_st->flags             &= ~(
                                   STATE_MGR_REWIND_ST_FLAG_FRAME_IS_REVERSED
                                 | STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_CHECKED
                                 | STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_PRESSED
                                    );

   /* We cannot initialise the rewind buffer
    * unless the core info struct for the current
    * core has been initialised (i.e. without this,
    * the savestate support level for the current
    * core is unknown) */
   if (!core_info_get_current_core(&core_info) || !core_info)
      return;

   rewind_st->flags |= STATE_MGR_REWIND_ST_FLAG_INIT_ATTEMPTED;

   if (!core_info_current_supports_rewind())
   {
      RARCH_ERR("[Rewind] %s.\n",
            msg_hash_to_str(MSG_REWIND_UNSUPPORTED));
      return;
   }

   if (audio_driver_has_callback())
   {
      RARCH_ERR("[Rewind] %s.\n",
            msg_hash_to_str(MSG_REWIND_INIT_FAILED_THREADED_AUDIO));
      return;
   }

   if (rewind_st->keeper)
      rewind_st->keeper->begin();
   rewind_st->size = content_get_serialized_size_rewind();
   if (rewind_st->keeper)
      rewind_st->keeper->end();

   if (!rewind_st->size)
   {
      RARCH_ERR("[Rewind] %s.\n",
            msg_hash_to_str(MSG_REWIND_INIT_FAILED));
      return;
   }

   RARCH_LOG("[Rewind] %s: %u MB\n",
         msg_hash_to_str(MSG_REWIND_INIT),
         (unsigned)(rewind_buffer_size / 1000000));

   rewind_st->state = rewind_st->keeper
         ? state_manager_new_kept(rewind_st->size, rewind_buffer_size,
               rewind_st->keeper)
         : state_manager_new(rewind_st->size, rewind_buffer_size);

   if (!rewind_st->state)
   {
      RARCH_WARN("[Rewind] %s.\n",
            msg_hash_to_str(MSG_REWIND_INIT_FAILED));
      return;
   }

   if (state_manager_push_where(rewind_st->state, &state)
         && state_manager_core_save(rewind_st, state))
      state_manager_push_do(rewind_st->state, false);
}

void state_manager_event_deinit(
      struct state_manager_rewind_state *rewind_st,
      struct retro_core_t *current_core)
{
   bool restore_callbacks = false;

   if (!rewind_st)
      return;

   restore_callbacks =
            (rewind_st->flags & STATE_MGR_REWIND_ST_FLAG_INIT_ATTEMPTED)
         && (rewind_st->state)
         && (current_core);

   if (rewind_st->state)
   {
      state_manager_free(rewind_st->state);
      free(rewind_st->state);
   }

   rewind_st->state  = NULL;
   rewind_st->live   = NULL;
   rewind_st->size   = 0;
   retro_atomic_store_release_int(&rewind_st->frame_reversed_atomic, 0);
   rewind_st->flags &= ~(
                          STATE_MGR_REWIND_ST_FLAG_FRAME_IS_REVERSED
                        | STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_CHECKED
                        | STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_PRESSED
                        | STATE_MGR_REWIND_ST_FLAG_INIT_ATTEMPTED
                        | STATE_MGR_REWIND_ST_FLAG_INIT_PENDING
                        | STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING
                        );

   /* Restore regular (non-rewind) core audio
    * callbacks if required */
   if (restore_callbacks)
   {
      if (current_core->retro_set_audio_sample)
         current_core->retro_set_audio_sample(audio_driver_sample);

      if (current_core->retro_set_audio_sample_batch)
         current_core->retro_set_audio_sample_batch(audio_driver_sample_batch);
   }
}

/**
 * check_rewind:
 * @pressed              : was rewind key pressed or held?
 *
 * Checks if rewind toggle/hold was being pressed and/or held.
 **/
bool state_manager_push_deferred_lend(
      struct state_manager_rewind_state *rewind_st,
      void *core, size_t core_size, struct state_manager_lease *lease)
{
   void *state         = NULL;
   const void *block;
   size_t block_size   = 0;

   if (     !rewind_st
         || !(rewind_st->flags & STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING))
      return false;
   rewind_st->flags &= ~STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;
   if (!rewind_st->state)
      return false;

   if (!state_manager_push_where(rewind_st->state, &state))
      return false;
   if (!state_manager_core_save(rewind_st, state))
   {
      if (retroarch_ctl(RARCH_CTL_BSV_MOVIE_IS_INITED, NULL))
         state_manager_push_do(rewind_st->state, true);
      return false;
   }
   /* The pushed block stays as it was written until the next push */
   state_manager_push_do(rewind_st->state, false);

   /* One that the core keeps has one owner */
   if (     !core
         || rewind_st->state->keeper
         || !(block = content_rewind_state_core(state, rewind_st->size,
               &block_size))
         || block_size != core_size)
      return false;
#if !STRICT_BUF_SIZE
   if (lease && lease->pool == rewind_st->state->pool)
   {
      struct state_manager_pool *pool = lease->pool;
      unsigned slot = (unsigned)(((uint8_t*)state - pool->blocks) / pool->stride);
      pool->holds[slot]++;
      pool->refs++;
      state_manager_lease_release(lease);
      lease->pool = pool;
      lease->slot = slot;
      lease->data = (void*)block;
      return true;
   }
#else
   (void)lease;
#endif
   memcpy(core, block, core_size);
   return true;
}

void *state_manager_live_acquire(
      struct state_manager_rewind_state *rewind_st,
      struct state_manager_lease *lease, size_t core_size, int context)
{
#if !STRICT_BUF_SIZE
   struct state_manager_pool *pool;
   bool acquired;
#endif

   rewind_st->live         = NULL;
   rewind_st->live_context = context;
   state_manager_lease_release(lease);
#if !STRICT_BUF_SIZE
   if (     !rewind_st->state
         || rewind_st->state->blocksize < CONTENT_REWIND_CORE_OFFSET
         || core_size > rewind_st->state->blocksize - CONTENT_REWIND_CORE_OFFSET
         || !(pool = state_manager_reserve_leases(rewind_st, 1, core_size)))
      return NULL;
   acquired = state_manager_lease_acquire(pool, lease, core_size);
   state_manager_pool_release(pool);
   if (acquired)
      return (uint8_t*)lease->data + CONTENT_REWIND_CORE_OFFSET;
#endif
   return NULL;
}

void state_manager_live_set(
      struct state_manager_rewind_state *rewind_st,
      struct state_manager_lease *lease, size_t core_size)
{
   if (!lease->pool)
      return;
   rewind_st->live      = lease;
   rewind_st->live_size = core_size;
}

/* Pushes the block run-ahead saved the core's state in: the block becomes
 * the ring's, and the ring's spare one is free for the next save. */
static bool state_manager_push_live(
      struct state_manager_rewind_state *rewind_st)
{
   void *ignored;
   struct state_manager_pool *pool;
   state_manager_t *state            = rewind_st->state;
   struct state_manager_lease *lease = rewind_st->live;

   rewind_st->live = NULL;
   if (     !lease
         || lease->pool != state->pool
         || !state_manager_push_where(state, &ignored)
         || !content_wrap_state_rewind(lease->data, rewind_st->size,
               rewind_st->live_size, rewind_st->live_context))
      return false;

   pool             = lease->pool;
   pool->holds[(state->nextblock - pool->blocks) / pool->stride]--;
   state->nextblock = (uint8_t*)lease->data;
   lease->pool      = NULL;
   lease->data      = NULL;
   state_manager_pool_release(pool);
   state_manager_push_do(state, false);
   return true;
}

bool state_manager_push_deferred(
      struct state_manager_rewind_state *rewind_st,
      void *core, size_t core_size)
{
   return state_manager_push_deferred_lend(rewind_st, core, core_size, NULL);
}

int state_manager_rewind_steps(
      struct state_manager_rewind_state *rewind_st,
      unsigned count)
{
   const void *buf = NULL;
   unsigned    n   = 0;

   if (!rewind_st || !rewind_st->state)
      return 0;

   /* each pop leaves the state it reached uncompressed in the block
    * @buf points at, so only the last is handed to the core */
   while (n < count && state_manager_pop(rewind_st->state, &buf))
      n++;

   if (!n)
      return 0;
   /* the states stepped over are gone from the buffer either way */
   if (!state_manager_core_load(rewind_st, buf))
      return -1;
   return (int)n;
}

bool state_manager_check_rewind(
      struct state_manager_rewind_state *rewind_st,
      struct retro_core_t *current_core,
      bool pressed,
      unsigned rewind_granularity, bool is_paused,
      char *s, size_t len, unsigned *time)
{
   bool ret          = false;
#ifdef HAVE_NETWORKING
   bool was_reversed = false;
#endif

   if (    !rewind_st
       || (!(rewind_st->flags & STATE_MGR_REWIND_ST_FLAG_INIT_ATTEMPTED)))
      return false;

   /* A push is left pending for the frame it was checked on only */
   rewind_st->flags &= ~STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;

   if (!(rewind_st->flags & STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_CHECKED))
   {
      rewind_st->flags |= STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_CHECKED;
      return false;
   }

   if (!rewind_st->state)
   {
      if ((pressed
          && (!(rewind_st->flags
                & STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_PRESSED)))
          && !core_info_current_supports_rewind())
      {
         const char *_msg = msg_hash_to_str(MSG_REWIND_UNSUPPORTED);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }

      if (pressed)
         rewind_st->flags |=  STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_PRESSED;
      else
         rewind_st->flags &= ~STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_PRESSED;
      return false;
   }

   if (rewind_st->flags & STATE_MGR_REWIND_ST_FLAG_FRAME_IS_REVERSED)
   {
#ifdef HAVE_NETWORKING
      was_reversed = true;
#endif
      audio_driver_frame_is_reverse();
      retro_atomic_store_release_int(&rewind_st->frame_reversed_atomic, 0);
      rewind_st->flags &= ~STATE_MGR_REWIND_ST_FLAG_FRAME_IS_REVERSED;
   }

   if (pressed)
   {
      const void *buf    = NULL;

      if (state_manager_pop(rewind_st->state, &buf))
      {
#ifdef HAVE_NETWORKING
         /* Make sure netplay isn't confused */
         if (!was_reversed
               && !netplay_driver_ctl(RARCH_NETPLAY_CTL_DESYNC_PUSH, NULL))
            return false;
#endif

         retro_atomic_store_release_int(
               &rewind_st->frame_reversed_atomic, 1);
         rewind_st->flags |= STATE_MGR_REWIND_ST_FLAG_FRAME_IS_REVERSED;

         audio_driver_setup_rewind();

         strlcpy(s, msg_hash_to_str(MSG_REWINDING), len);

         *time                  = is_paused ? 1 : 30;
         ret                    = true;

         state_manager_core_load(rewind_st, buf);

#ifdef HAVE_BSV_MOVIE
         bsv_movie_frame_rewind(input_state_get_ptr());
#endif
      }
      else
      {
#ifdef HAVE_BSV_MOVIE
         input_driver_state_t *input_st = input_state_get_ptr();
         /* Don't end reversing during playback or recording */
         if(BSV_MOVIE_IS_PLAYBACK_ON() || BSV_MOVIE_IS_RECORDING())
         {
            retro_atomic_store_release_int(
                  &rewind_st->frame_reversed_atomic, 1);
            rewind_st->flags |= STATE_MGR_REWIND_ST_FLAG_FRAME_IS_REVERSED;
            bsv_movie_frame_rewind(input_state_get_ptr());
         }
         else
#endif
            if (buf)
               state_manager_core_load(rewind_st, buf);

#ifdef HAVE_NETWORKING
         /* Tell netplay we're done */
         if (was_reversed)
            netplay_driver_ctl(RARCH_NETPLAY_CTL_DESYNC_POP, NULL);
#endif

         strlcpy(s,
               msg_hash_to_str(MSG_REWIND_REACHED_END),
               len);

         *time = 30;
         ret   = true;
      }
   }
   else
   {
      static unsigned cnt      = 0;

#ifdef HAVE_NETWORKING
      /* Tell netplay we're done */
      if (was_reversed)
         netplay_driver_ctl(RARCH_NETPLAY_CTL_DESYNC_POP, NULL);
#endif

      cnt = (cnt + 1) % (rewind_granularity ?
            rewind_granularity : 1); /* Avoid possible SIGFPE. */

      if (     !is_paused
            && ((cnt == 0) || retroarch_ctl(RARCH_CTL_BSV_MOVIE_IS_INITED, NULL)))
      {
         if (rewind_st->flags & STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH)
            rewind_st->flags |= STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;
         else if (!state_manager_push_live(rewind_st))
         {
            void *state = NULL;
            if (state_manager_push_where(rewind_st->state, &state)
                  && state_manager_core_save(rewind_st, state))
               state_manager_push_do(rewind_st->state, false);
            else if (retroarch_ctl(RARCH_CTL_BSV_MOVIE_IS_INITED, NULL))
               state_manager_push_do(rewind_st->state, true);
         }
      }
   }

   /* Update core audio callbacks */
   if (current_core)
   {
      bool reversed = (rewind_st->flags
            & STATE_MGR_REWIND_ST_FLAG_FRAME_IS_REVERSED) ? true : false;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      /* every console's sound goes to the mix, which plays backwards */
      if (core_session_up())
         reversed = false;
#endif
      if (current_core->retro_set_audio_sample)
         current_core->retro_set_audio_sample(reversed
               ? audio_driver_sample_rewind
               : audio_driver_sample);

      if (current_core->retro_set_audio_sample_batch)
         current_core->retro_set_audio_sample_batch(reversed
               ? audio_driver_sample_batch_rewind
               : audio_driver_sample_batch);
   }

   if (pressed)
      rewind_st->flags |=  STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_PRESSED;
   else
      rewind_st->flags &= ~STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_PRESSED;
   return ret;
}
