/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GFX_GL2_ICON_MIP_H
#define GFX_GL2_ICON_MIP_H

#include <stdint.h>
#include <string.h>

#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
#if defined(_MSC_VER) && !defined(__clang__) && _MSC_VER >= 1911
#define GL2_MIP_AVX2
#elif !defined(_MSC_VER) && ((defined(__clang__) && __clang_major__ >= 4) \
      || (defined(__GNUC__) && __GNUC__ >= 5))
#define GL2_MIP_AVX2 __attribute__((target("avx2")))
#endif
#endif

#ifdef GL2_MIP_AVX2
#include <immintrin.h>

/* Pair matching channels of adjacent pixels, then add the two rows.
 * Sums fit in ten bits. Adding 1 plus the quotient's low bit before
 * shifting by two rounds halfway values to even, as below. */
static GL2_MIP_AVX2 __m256i gl2_icon_mip_sum(const uint8_t *p, unsigned stride)
{
   const __m256i order = _mm256_setr_epi8(
         0,4,1,5,2,6,3,7,8,12,9,13,10,14,11,15,
         0,4,1,5,2,6,3,7,8,12,9,13,10,14,11,15);
   const __m256i ones = _mm256_set1_epi8(1);
   const __m256i one = _mm256_set1_epi16(1);
   __m256i a = _mm256_loadu_si256((const __m256i*)p);
   __m256i b = _mm256_loadu_si256((const __m256i*)(p + stride));
   __m256i sum = _mm256_add_epi16(
         _mm256_maddubs_epi16(_mm256_shuffle_epi8(a, order), ones),
         _mm256_maddubs_epi16(_mm256_shuffle_epi8(b, order), ones));
   /* The unsigned average supplies the +1 and first right shift. */
   __m256i odd = _mm256_and_si256(one, _mm256_srli_epi16(sum, 2));
   return _mm256_srli_epi16(_mm256_avg_epu16(sum, odd), 1);
}

/* Width is a multiple of 16. Read both halves before storing so later
 * levels can reuse the same buffer as their source. */
static GL2_MIP_AVX2 void gl2_icon_mip_avx2(uint8_t *dst, const uint8_t *src,
      unsigned size)
{
   unsigned x, y, stride = size * 4;
   for (y = 0; y < size; y += 2)
   {
      const uint8_t *row = src + y * stride;
      for (x = 0; x < stride; x += 64)
      {
         __m256i a = gl2_icon_mip_sum(row + x, stride);
         __m256i b = gl2_icon_mip_sum(row + x + 32, stride);
         __m256i out = _mm256_packus_epi16(a, b);
         _mm256_storeu_si256((__m256i*)dst, _mm256_permute4x64_epi64(out, 0xd8));
         dst += 32;
      }
   }
#if defined(_MSC_VER) && !defined(__clang__)
   _mm256_zeroupper();
#endif
}
#endif

/* One square RGBA8 or BGRA8 level, 2..256 texels across. The output
 * may start at src since it always trails the unread input. Channels
 * are independent and ties round to the nearest even value. */
static void gl2_icon_mip_downsample(uint8_t *dst, const uint8_t *src,
      unsigned size)
{
   unsigned x, y, stride = size * 4;
   if (size & 1)
   {
      /* A destination pixel covers three source texels on each
       * axis. Scale the overlap weights by half to keep them integral:
       * half - x, half, x + 1 sum to size. */
      unsigned half = size / 2, area = size * size;
      for (y = 0; y < half; y++)
      {
         for (x = 0; x < half; x++)
         {
            const uint8_t *p = src + y * 2 * stride + x * 8;
            unsigned c;
            for (c = 0; c < 4; c++)
            {
               unsigned j, sum = 0;
               for (j = 0; j < 3; j++)
               {
                  const uint8_t *r = p + j * stride + c;
                  unsigned weight = j == 0 ? half - y : j == 1 ? half : y + 1;
                  sum += weight * (r[0] * (half - x) + r[4] * half + r[8] * (x + 1));
               }
               *dst++ = (uint8_t)((sum + area / 2) / area);
            }
         }
      }
   }
   else
      for (y = 0; y < size; y += 2)
      {
         const uint8_t *row = src + y * stride;
         for (x = 0; x < stride; x += 8)
         {
            /* Two independent 16-bit lanes hold the sums. */
            const uint32_t mask = 0x00ff00ffu;
            const uint32_t one  = 0x00010001u;
            uint32_t a, b, c, d, lo, hi, pixel;
            memcpy(&a, row + x, 4);
            memcpy(&b, row + x + 4, 4);
            memcpy(&c, row + x + stride, 4);
            memcpy(&d, row + x + stride + 4, 4);
            lo = (a & mask) + (b & mask) + (c & mask) + (d & mask);
            hi = ((a >> 8) & mask) + ((b >> 8) & mask)
               + ((c >> 8) & mask) + ((d >> 8) & mask);
            lo += one + ((lo >> 2) & one);
            hi += one + ((hi >> 2) & one);
            pixel = ((lo >> 2) & mask) | (((hi >> 2) & mask) << 8);
            memcpy(dst, &pixel, 4);
            dst += 4;
         }
      }
}

#endif
