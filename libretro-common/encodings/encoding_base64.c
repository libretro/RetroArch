/*
  https://github.com/superwills/NibbleAndAHalf
  base64.h -- Fast base64 encoding and decoding.
  version 1.0.0, April 17, 2013 143a
  Copyright (C) 2013 William Sherif
  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.
  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:
  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
  William Sherif
  will.sherif@gmail.com
  YWxsIHlvdXIgYmFzZSBhcmUgYmVsb25nIHRvIHVz


  Modified for RetroArch formatting, logging, and header files.
*/


#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <encodings/base64.h>

static const char* b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* maps A=>0,B=>1.. */
static const unsigned char unb64[]={
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,  62,   0,   0,   0,  63,  52,  53,
 54,  55,  56,  57,  58,  59,  60,  61,   0,   0,
  0,   0,   0,   0,   0,   0,   1,   2,   3,   4,
  5,   6,   7,   8,   9,  10,  11,  12,  13,  14,
 15,  16,  17,  18,  19,  20,  21,  22,  23,  24,
 25,   0,   0,   0,   0,   0,   0,  26,  27,  28,
 29,  30,  31,  32,  33,  34,  35,  36,  37,  38,
 39,  40,  41,  42,  43,  44,  45,  46,  47,  48,
 49,  50,  51,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
  0,   0,   0,   0,   0,   0,
}; /* This array has 256 elements */

#if defined(__SSSE3__) || defined(__AVX__) || (defined(_M_X64) && !defined(_M_ARM64EC)) || \
      ((defined(__x86_64__) || defined(__i386__)) && \
       (defined(__clang__) || __GNUC__ >= 5))
#include <immintrin.h>
#include <string.h>
#if defined(__SSSE3__) || defined(__AVX__)
#define B64_HAS_SSSE3() 1
#elif defined(_MSC_VER)
#include <intrin.h>
#define B64_HAS_SSSE3() base64_has_ssse3()
static int base64_has_ssse3(void)
{
   /* CPUID can dominate small PEM decodes under virtualization.
    * Publish a single aligned value on MSVC x64, even if several
    * threads probe concurrently. Zero means not yet queried. */
   static volatile long supported;
   long result = supported;
   if (!result)
   {
      int regs[4];
      __cpuid(regs, 1);
      result = (regs[2] & (1 << 9)) ? 1 : -1;
      _InterlockedExchange(&supported, result);
   }
   return result > 0;
}
#else
#define B64_HAS_SSSE3() __builtin_cpu_supports("ssse3")
#define B64_SSSE3 __attribute__((target("ssse3")))
#endif
#ifndef B64_SSSE3
#define B64_SSSE3
#endif
/* Shuffle each triple ABC into BA CB. The two 16-bit lanes now
 * contain overlapping pairs from which to extract four sextets. */
B64_SSSE3
static __m128i base64_encode_block(const unsigned char *src)
{
   const __m128i offsets = _mm_setr_epi8(
         65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0);
   __m128i bytes = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)src),
         _mm_setr_epi8(1,0,2,1,4,3,5,4,7,6,8,7,10,9,11,10));
   __m128i even = _mm_mulhi_epu16(_mm_and_si128(bytes,
            _mm_set1_epi32(0x0fc0fc00)), _mm_set1_epi32(0x04000040));
   __m128i odd = _mm_mullo_epi16(_mm_and_si128(bytes,
            _mm_set1_epi32(0x003f03f0)), _mm_set1_epi32(0x01000010));
   __m128i v = _mm_or_si128(even, odd);
   /* A-Z select 0, a-z select 1, and 0-9+/ select 2 through 13. */
   __m128i idx = _mm_sub_epi8(_mm_subs_epu8(v, _mm_set1_epi8(51)),
         _mm_cmpgt_epi8(v, _mm_set1_epi8(25)));
   return _mm_add_epi8(v, _mm_shuffle_epi8(offsets, idx));
}

B64_SSSE3
static size_t base64_encode_blocks(const unsigned char *src, char *dst,
      size_t len, int backwards)
{
   size_t i = 0;
   if (backwards)
   {
      dst += len / 3 * 4;
      /* The four extra bytes read are inside the expanded buffer. */
      while (len >= 12)
      {
         len -= 12;
         dst -= 16;
         _mm_storeu_si128((__m128i*)dst,
               base64_encode_block(src + len));
      }
      return len;
   }
   for (; len - i >= 16; i += 12, dst += 16)
      _mm_storeu_si128((__m128i*)dst, base64_encode_block(src + i));
   return i;
}

#if defined(__AVX2__)
#define B64_HAS_AVX2() 1
#define B64_AVX2_INLINE
#define B64_AVX2
#elif defined(__SCE__)
/* SCE Clang exposes only the intrinsics enabled for the console CPU. */
#elif !defined(_MSC_VER) || defined(__clang__)
#define B64_HAS_AVX2() __builtin_cpu_supports("avx2")
#define B64_AVX2_INLINE __attribute__((target("avx2")))
#define B64_AVX2 B64_AVX2_INLINE
#elif _MSC_VER >= 1920
#include <intrin.h>
/* Short AVX2 blocks can leave a longer scalar tail than SSSE3. */
#define B64_HAS_AVX2() base64_has_avx2()
#define B64_USE_AVX2(n) ((n) >= 512 && B64_HAS_AVX2())
#define B64_AVX2_INLINE __forceinline
#define B64_AVX2 __declspec(noinline)
static int base64_probe_avx2(void)
{
   int regs[4];
   __cpuid(regs, 1);
   if ((regs[2] & 0x18000000) != 0x18000000 || (_xgetbv(0) & 6) != 6)
      return 0;
   __cpuid(regs, 0);
   if (regs[0] < 7)
      return 0;
   __cpuidex(regs, 7, 0);
   return regs[1] & 32;
}

/* Cache both outcomes so repeated calls avoid serializing CPUID and
 * XGETBV, including on systems limited to SSSE3. */
static int base64_has_avx2(void)
{
   static volatile long supported;
   long result = supported;
   if (!result)
   {
      result = base64_probe_avx2() ? 1 : -1;
      _InterlockedExchange(&supported, result);
   }
   return result > 0;
}
#endif

#ifdef B64_HAS_AVX2
#ifndef B64_USE_AVX2
#define B64_USE_AVX2(n) B64_HAS_AVX2()
#endif
/* Two overlapping loads place twelve input bytes in each lane.
 * The last four bytes of the second load are ignored. */
B64_AVX2_INLINE
static __m256i base64_encode_avx2_block(const unsigned char *src)
{
   const __m256i offsets = _mm256_broadcastsi128_si256(_mm_setr_epi8(
         65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0));
   __m256i bytes = _mm256_shuffle_epi8(
         _mm256_inserti128_si256(_mm256_castsi128_si256(
               _mm_loadu_si128((const __m128i*)src)),
               _mm_loadu_si128((const __m128i*)(src + 12)), 1),
         _mm256_broadcastsi128_si256(_mm_setr_epi8(1,0,2,1,4,3,5,4,7,6,8,7,10,9,11,10)));
   __m256i even = _mm256_mulhi_epu16(_mm256_and_si256(bytes,
            _mm256_set1_epi32(0x0fc0fc00)), _mm256_set1_epi32(0x04000040));
   __m256i odd = _mm256_mullo_epi16(_mm256_and_si256(bytes,
            _mm256_set1_epi32(0x003f03f0)), _mm256_set1_epi32(0x01000010));
   __m256i v = _mm256_or_si256(even, odd);
   /* A-Z select 0, a-z select 1, and 0-9+/ select 2 through 13. */
   __m256i idx = _mm256_sub_epi8(_mm256_subs_epu8(v, _mm256_set1_epi8(51)),
         _mm256_cmpgt_epi8(v, _mm256_set1_epi8(25)));
   return _mm256_add_epi8(v, _mm256_shuffle_epi8(offsets, idx));
}

B64_AVX2
static size_t base64_encode_avx2_blocks(const unsigned char *src, char *dst,
      size_t len, int backwards)
{
   size_t i = 0;
   if (backwards)
   {
      dst += len / 3 * 4;
      /* The four extra bytes read are inside the expanded buffer. */
      while (len >= 24)
      {
         len -= 24;
         dst -= 32;
         _mm256_storeu_si256((__m256i*)dst,
               base64_encode_avx2_block(src + len));
      }
      return len;
   }
   for (; len - i >= 28; i += 24, dst += 32)
      _mm256_storeu_si256((__m256i*)dst, base64_encode_avx2_block(src + i));
   return i;
}
#endif

#endif

char* base64(const void* binaryData, int len, int *flen)
{
   size_t groups;
   char *res;
   if (!flen || len < 0)
      return NULL;
   groups = ((size_t)len + 2) / 3;
   if (groups > INT_MAX / 4)
      return NULL;
   *flen = (int)(groups * 4);
   res = (char*)malloc((size_t)*flen + 1);
   if (res)
      base64_into(res, (size_t)*flen + 1, binaryData, (size_t)len);
   return res;
}

size_t base64_into(char *res, size_t capacity, const void *binaryData, size_t len)
{
   const unsigned char *bin = (const unsigned char*)binaryData;
   size_t byteNo, rc = 0;
   size_t tail = len % 3;
   size_t groups = len / 3 + (tail != 0);
   if (!res || !capacity || groups > (capacity - 1) / 4)
      return (size_t)-1;

   byteNo = 0;
#ifdef B64_HAS_SSSE3
   if (len >= 256 && B64_HAS_SSSE3())
   {
#ifdef B64_HAS_AVX2
      if (B64_USE_AVX2(len))
         byteNo = base64_encode_avx2_blocks(bin, res, len, 0);
      else
#endif
         byteNo = base64_encode_blocks(bin, res, len, 0);
      rc = byteNo / 3 * 4;
   }
#endif
   for (; byteNo < len - tail; byteNo += 3)
   {
      unsigned char BYTE0            = bin[byteNo];
      unsigned char BYTE1            = bin[byteNo+1];
      unsigned char BYTE2            = bin[byteNo+2];

      res[rc++] = b64[BYTE0 >> 2];
      res[rc++] = b64[((0x3&BYTE0)<<4) + (BYTE1 >> 4)];
      res[rc++] = b64[((0x0f&BYTE1)<<2) + (BYTE2>>6)];
      res[rc++] = b64[0x3f&BYTE2];
   }
  
   if (tail == 1)
   {
      res[rc++] = b64[bin[byteNo] >> 2];
      res[rc++] = b64[(0x3&bin[byteNo])<<4];
      res[rc++] = '=';
      res[rc++] = '=';
   }
   else if (tail == 2)
   {
      res[rc++] = b64[bin[byteNo] >> 2];
      res[rc++] = b64[((0x3&bin[byteNo])<<4) + (bin[byteNo+1] >> 4)];
      res[rc++] = b64[(0x0f&bin[byteNo+1])<<2];
      res[rc++] = '=';
   }
  
   res[rc] = 0;
   return rc;
}

/* Work back from the padded group. Each group is fully loaded before
 * its four output bytes can overwrite any of its three inputs. */
size_t base64_inplace(unsigned char *buffer, size_t len, size_t capacity)
{
   size_t tail = len % 3;
   size_t groups = len / 3 + (tail != 0);
   size_t out;
   if (!buffer || !capacity || groups > (capacity - 1) / 4)
      return (size_t)-1;
   out = 4 * groups;
   buffer[out] = 0;
   if (tail)
   {
      unsigned bits;
      len -= tail;
      out -= 4;
      bits = (unsigned)buffer[len] << 8;
      if (tail == 2)
         bits |= buffer[len + 1];
      buffer[out]     = b64[bits >> 10];
      buffer[out + 1] = b64[(bits >> 4) & 63];
      buffer[out + 2] = tail == 2 ? b64[(bits & 15) << 2] : '=';
      buffer[out + 3] = '=';
   }
#ifdef B64_HAS_SSSE3
   /* The 256 and 257 byte cases leave 255 bytes after padding. */
   if (len >= 255 && B64_HAS_SSSE3())
   {
#ifdef B64_HAS_AVX2
      if (B64_HAS_AVX2())
         len = base64_encode_avx2_blocks(buffer, (char*)buffer, len, 1);
      else
#endif
         len = base64_encode_blocks(buffer, (char*)buffer, len, 1);
      out = len / 3 * 4;
   }
#endif
   while (len)
   {
      uint32_t bits;
      len -= 3;
      out -= 4;
      bits = ((uint32_t)buffer[len] << 16)
           | ((uint32_t)buffer[len + 1] << 8) | buffer[len + 2];
      buffer[out]     = b64[bits >> 18];
      buffer[out + 1] = b64[(bits >> 12) & 63];
      buffer[out + 2] = b64[(bits >> 6) & 63];
      buffer[out + 3] = b64[bits & 63];
   }
   return groups * 4;
}

#ifdef B64_HAS_SSSE3
/* Decode complete quartets only. Match unb64 even for non-alphabet
 * bytes, which this permissive API maps to zero. */
B64_SSSE3
static __inline int base64_decode_lane(const unsigned char *src,
      unsigned char *dst, int strict)
{
   /* Each low nibble selects a mask of allowed high nibbles.
    * For example, 0x54 allows '+', 'K', 'k' for low nibble 11. */
   const __m128i allowed = _mm_setr_epi8(
         -88,-8,-8,-8,-8,-8,-8,-8,-8,-8,-16,84,80,80,80,84);
   const __m128i bits = _mm_setr_epi8(
         0,0,4,8,16,32,64,-128,0,0,0,0,0,0,0,0);
   const __m128i offsets = _mm_setr_epi8(
         0,16,19,4,-65,-65,-71,-71,0,0,0,0,0,0,0,0);
   const __m128i order = _mm_setr_epi8(
         2,1,0,6,5,4,10,9,8,14,13,12,-1,-1,-1,-1);
   const __m128i mask = _mm_set1_epi8(15);
   __m128i x = _mm_loadu_si128((const __m128i*)src);
   __m128i hi = _mm_and_si128(_mm_srli_epi16(x, 4), mask);
   __m128i lo = _mm_and_si128(x, mask);
   __m128i valid = _mm_and_si128(_mm_shuffle_epi8(allowed, lo),
         _mm_shuffle_epi8(bits, hi));
   /* '/' uses offset 16 instead of the '+' offset 19. */
   __m128i index = _mm_add_epi8(hi, _mm_cmpeq_epi8(x, _mm_set1_epi8('/')));
   __m128i invalid = _mm_cmpeq_epi8(valid, _mm_setzero_si128());
   __m128i sextets = _mm_andnot_si128(invalid,
         _mm_add_epi8(x, _mm_shuffle_epi8(offsets, index)));
   __m128i pairs = _mm_maddubs_epi16(sextets, _mm_set1_epi16(0x0140));
   __m128i words = _mm_madd_epi16(pairs, _mm_set1_epi32(0x00011000));
   __m128i packed = _mm_shuffle_epi8(words, order);
   if (strict && _mm_movemask_epi8(invalid))
      return 0;
   memcpy(dst, &packed, 12);
   return 1;
}

B64_SSSE3
static int base64_decode_blocks(const unsigned char *src, unsigned char *dst,
      int len)
{
   int i;
   for (i = 0; i <= len - 16; i += 16)
   {
      base64_decode_lane(src + i, dst, 0);
      dst += 12;
   }
   return i;
}

#ifdef B64_HAS_AVX2
B64_AVX2
static int base64_decode_avx2(const unsigned char *src, unsigned char *dst,
      int len)
{
   /* Each low nibble selects a mask of allowed high nibbles.
    * For example, 0x54 allows '+', 'K', 'k' for low nibble 11. */
   const __m256i allowed = _mm256_broadcastsi128_si256(_mm_setr_epi8(
         -88,-8,-8,-8,-8,-8,-8,-8,-8,-8,-16,84,80,80,80,84));
   const __m256i bits = _mm256_broadcastsi128_si256(_mm_setr_epi8(
         0,0,4,8,16,32,64,-128,0,0,0,0,0,0,0,0));
   const __m256i offsets = _mm256_broadcastsi128_si256(_mm_setr_epi8(
         0,16,19,4,-65,-65,-71,-71,0,0,0,0,0,0,0,0));
   const __m256i order = _mm256_broadcastsi128_si256(_mm_setr_epi8(
         2,1,0,6,5,4,10,9,8,14,13,12,-1,-1,-1,-1));
   const __m256i mask = _mm256_set1_epi8(15);
   int i;
   for (i = 0; i <= len - 32; i += 32)
   {
      __m256i x = _mm256_loadu_si256((const __m256i*)(src + i));
      __m256i hi = _mm256_and_si256(_mm256_srli_epi16(x, 4), mask);
      __m256i lo = _mm256_and_si256(x, mask);
      __m256i valid = _mm256_and_si256(_mm256_shuffle_epi8(allowed, lo),
            _mm256_shuffle_epi8(bits, hi));
      /* '/' uses offset 16 instead of the '+' offset 19. */
      __m256i index = _mm256_add_epi8(hi, _mm256_cmpeq_epi8(x, _mm256_set1_epi8('/')));
      __m256i sextets = _mm256_andnot_si256(_mm256_cmpeq_epi8(valid, _mm256_setzero_si256()),
            _mm256_add_epi8(x, _mm256_shuffle_epi8(offsets, index)));
      __m256i pairs = _mm256_maddubs_epi16(sextets, _mm256_set1_epi16(0x0140));
      __m256i words = _mm256_madd_epi16(pairs, _mm256_set1_epi32(0x00011000));
      __m256i packed = _mm256_shuffle_epi8(words, order);
      /* Exact stores keep both allocated and in-place tails untouched. */
      __m128i tail = _mm256_extracti128_si256(packed, 1);
      _mm_storeu_si128((__m128i*)dst, _mm256_castsi256_si128(packed));
      memcpy(dst + 12, &tail, 12);
      dst += 24;
   }
   return i;
}
#endif
#endif

static unsigned char *base64_decode_padded(const char *ascii, int len,
      int *flen, unsigned char *bin)
{
   int charNo;
   const unsigned char *safeAsciiPtr = (const unsigned char*) ascii;
   int cb                            = 0;
   int pad                           = 0;

   /* Valid base64 has length that is a non-zero multiple of 4.
    * Shorter or misaligned inputs are malformed and have historically
    * caused 1-byte heap overflows when pad > 0 (e.g. "AB="). */
   if (len < 4 || (len & 3) != 0)
   {
      *flen = 0;
      return 0;
   }

   if (safeAsciiPtr[len-1]=='=')
      ++pad;
   if (safeAsciiPtr[len-2]=='=')
      ++pad;
  
   *flen = (len / 4) * 3 - pad;
   if (!bin && !(bin = (unsigned char*)malloc(*flen)))
      return 0;
  
   charNo = 0;
#ifdef B64_HAS_SSSE3
   if (len >= 256 && B64_HAS_SSSE3())
   {
#ifdef B64_HAS_AVX2
      if (B64_USE_AVX2(len))
         charNo = base64_decode_avx2(safeAsciiPtr, bin, len - pad);
      else
#endif
         charNo = base64_decode_blocks(safeAsciiPtr, bin, len - pad);
      cb     = (charNo / 4) * 3;
   }
#endif
   for (; charNo <= len-4-pad; charNo+=4)
   {
      int A = unb64[safeAsciiPtr[charNo]];
      int B = unb64[safeAsciiPtr[charNo+1]];
      int C = unb64[safeAsciiPtr[charNo+2]];
      int D = unb64[safeAsciiPtr[charNo+3]];
    
      bin[cb++] = (A<<2) | (B>>4);
      bin[cb++] = (B<<4) | (C>>2);
      bin[cb++] = (C<<6) | (D);
   }
  
   if (pad==1)
   {
      int A = unb64[safeAsciiPtr[charNo]];
      int B = unb64[safeAsciiPtr[charNo+1]];
      int C = unb64[safeAsciiPtr[charNo+2]];
    
      bin[cb++] = (A<<2) | (B>>4);
      bin[cb++] = (B<<4) | (C>>2);
   }
   else if (pad==2)
   {
      int A = unb64[safeAsciiPtr[charNo]];
      int B = unb64[safeAsciiPtr[charNo+1]];
    
      bin[cb++] = (A<<2) | (B>>4);
   }
  
   return bin;
}

unsigned char* unbase64(const char* ascii, int len, int *flen)
{
   return base64_decode_padded(ascii, len, flen, NULL);
}

size_t unbase64_inplace(char *ascii, size_t len)
{
   int decoded;
   if (!ascii || len > INT_MAX
         || !base64_decode_padded(ascii, (int)len, &decoded, (unsigned char*)ascii))
      return 0;
   return (size_t)decoded;
}

/* unbase64_into(): 0-63 a sextet, 64 whitespace (skipped), 128 '=' or
 * a character outside the alphabet (the end of the run). */
static const unsigned char unb64_into[256] = {
  128,128,128,128,128,128,128,128,128, 64, 64,128,128, 64,128,128,
  128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
   64,128,128,128,128,128,128,128,128,128,128, 62,128,128,128, 63,
   52, 53, 54, 55, 56, 57, 58, 59, 60, 61,128,128,128,128,128,128,
  128,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14,
   15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25,128,128,128,128,128,
  128, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
   41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51,128,128,128,128,128,
  128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
  128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
  128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
  128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
  128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
  128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
  128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
  128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,
};

static __inline int base64_decode_quartet(const unsigned char *in,
      unsigned char *o)
{
   unsigned a = unb64_into[in[0]], b = unb64_into[in[1]];
   unsigned c = unb64_into[in[2]], d = unb64_into[in[3]];
   if ((a | b | c | d) >= 64)
      return 0;
   o[0] = (unsigned char)((a << 2) | (b >> 4));
   o[1] = (unsigned char)((b << 4) | (c >> 2));
   o[2] = (unsigned char)((c << 6) | d);
   return 1;
}

static size_t base64_decode_tail(const unsigned char *in,
      const unsigned char *end, unsigned char *o, unsigned char *out)
{
   unsigned long        acc = 0;
   unsigned             n   = 0;

   /* Each group of three is written after its fourth character is
    * read, so with @out at or before @ascii the writes stay behind
    * the reads. */
   while (in < end)
   {
      unsigned v;
      /* Decode uninterrupted runs a quartet at a time. Resume the
       * scalar parser at the first quartet containing a separator. */
      if (!n)
      {
         while (end - in >= 4)
         {
            if (!base64_decode_quartet(in, o))
               break;
            o += 3;
            in += 4;
         }
         if (in == end)
            break;
      }
      v = unb64_into[*in];
      if (v & 128)
         break;
      in++;
      if (v & 64)
         continue;
      acc = (acc << 6) | v;
      if (++n == 4)
      {
         o[0] = (unsigned char)(acc >> 16);
         o[1] = (unsigned char)(acc >> 8);
         o[2] = (unsigned char)acc;
         o   += 3;
         acc  = 0;
         n    = 0;
      }
   }
   if (in < end && *in != '=')
      return (size_t)-1;
   switch (n)
   {
      case 1:
         return (size_t)-1;
      case 2:
         *o++ = (unsigned char)(acc >> 4);
         break;
      case 3:
         o[0] = (unsigned char)(acc >> 10);
         o[1] = (unsigned char)(acc >> 2);
         o   += 2;
         break;
   }
   return (size_t)(o - out);
}

#ifdef B64_HAS_SSSE3
/* PEM lines normally contain 64 characters. Skip separators only
 * between complete quartets. The scalar tail handles padding,
 * whitespace within quartets and errors. */
B64_SSSE3
static size_t base64_decode_pem(const unsigned char *in,
      const unsigned char *end, unsigned char *out)
{
   unsigned char *o = out;
   while (end - in >= 16)
   {
      if (!base64_decode_lane(in, o, 1))
      {
         /* Finish partial lines, e.g. 76-column wrapping. */
         while (end - in >= 4 && base64_decode_quartet(in, o))
         {
            in += 4;
            o += 3;
         }
         if (in == end || unb64_into[*in] != 64)
            break;
         do
            in++;
         while (in < end && unb64_into[*in] == 64);
         continue;
      }
      in += 16;
      o += 12;
   }
   return base64_decode_tail(in, end, o, out);
}
#endif

size_t unbase64_into(const char *ascii, size_t len, unsigned char *out)
{
   const unsigned char *in  = (const unsigned char*)ascii;
   const unsigned char *end = in + len;
#ifdef B64_HAS_SSSE3
   if (len >= 256 && B64_HAS_SSSE3())
      return base64_decode_pem(in, end, out);
#endif
   return base64_decode_tail(in, end, out, out);
}
