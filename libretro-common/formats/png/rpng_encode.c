/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rpng_encode.c).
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

/*
 * What it implements: PNG encoding from caller-supplied pixels through
 * the rpng encoder interface.
 *
 * What it does not implement: APNG encoding or image decoding.
 */

#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>

#include <libretro.h>
#include <encodings/crc32.h>
#include <streams/interface_stream.h>
#include <streams/trans_stream.h>
#include <gfx/scaler/pixconv.h>

/* SIMD acceleration: SSE2 on x86/x86-64, NEON on ARM.  Same gating as
 * the decoder in rpng.c: retro_environment.h spells MSVC's SSE2
 * targets as __SSE2__. */
#include <retro_environment.h>
#ifdef HAVE_SCREENSHOTS
#include <retro_atomic.h>
#endif
#include <retro_endianness.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#define RPNG_ENC_SSE2 1
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
#if !defined(VITA) && !defined(WEBOS) && !defined(HAVE_LIBNX)
#include <arm_neon.h>
#define RPNG_ENC_NEON 1
#endif
#endif

#if defined(RPNG_ENC_SSE2) && (defined(__i386__) || defined(__x86_64__) || defined(_M_X64) || defined(_M_IX86))
#if defined(_MSC_VER) && !defined(__clang__) && _MSC_VER >= 1920
#define RPNG_TARGET_SSSE3 __declspec(noinline)
#define RPNG_TARGET_AVX2 __declspec(noinline)
#define RPNG_TARGET_AVX512 __declspec(noinline)
#elif !defined(_MSC_VER) && !defined(__SCE__) && !defined(__ORBIS__) && \
      ((defined(__clang__) && __clang_major__ >= 6) || (!defined(__clang__) && defined(__GNUC__) && __GNUC__ >= 7))
#define RPNG_TARGET_SSSE3 __attribute__((target("ssse3")))
#define RPNG_TARGET_AVX2 __attribute__((target("avx2")))
#define RPNG_TARGET_AVX512 __attribute__((target("avx512f,avx512bw")))
#endif
#ifdef RPNG_TARGET_AVX2
#define RPNG_ENC_WIDE
#include <immintrin.h>
#include <features/features_cpu.h>
#endif
#endif

#include "rpng_internal.h"

#undef GOTO_END_ERROR
#define GOTO_END_ERROR() do { \
   fprintf(stderr, "[RPNG] Error in line %d.\n", __LINE__); \
   ret = false; \
   goto end; \
} while (0)

static const int PNG_ROUGH_HEADER  = 100;

static void dword_write_be(uint8_t *buf, uint32_t val)
{
   *buf++ = (uint8_t)(val >> 24);
   *buf++ = (uint8_t)(val >> 16);
   *buf++ = (uint8_t)(val >>  8);
   *buf++ = (uint8_t)(val >>  0);
}

/* Frame a chunk in place, including the CRC over type and payload. */
static void png_finish_chunk(uint8_t *raw, size_t size)
{
   dword_write_be(raw, (uint32_t)(size - 12));
   dword_write_be(raw + size - 4, encoding_crc32(0, raw + 4, size - 8));
}

static bool png_write_chunk(intfstream_t *intf_s, uint8_t *raw, size_t size)
{
   png_finish_chunk(raw, size);
   return intfstream_write(intf_s, raw, size) == (int64_t)size;
}

static bool png_write_ihdr_string(intfstream_t *intf_s, const struct png_ihdr *ihdr)
{
   uint8_t ihdr_raw[12 + 13];
   memcpy(ihdr_raw + 4, "IHDR", 4);
   ihdr_raw[16] =   ihdr->depth;       /* Depth */
   ihdr_raw[17] =   ihdr->color_type;
   ihdr_raw[18] =   ihdr->compression;
   ihdr_raw[19] =   ihdr->filter;
   ihdr_raw[20] =   ihdr->interlace;

   dword_write_be(ihdr_raw +  8, ihdr->width);
   dword_write_be(ihdr_raw + 12, ihdr->height);
   return png_write_chunk(intf_s, ihdr_raw, sizeof(ihdr_raw));
}

/* --- PNG 3rd-edition HDR colour-space chunks --------------------------
 * These are ancillary chunks placed after IHDR and before IDAT. They only
 * label the colour space / light levels; they never touch the pixel data.
 * Each is framed exactly like IHDR: [len(4)][type(4)][payload][crc(4)],
 * with the CRC computed over type+payload. */

static bool png_write_cicp_string(intfstream_t *intf_s,
      const struct rpng_hdr_metadata *hdr)
{
   /* 4-byte payload: primaries, transfer, matrix (0 for PNG), full range. */
   uint8_t raw[12 + 4];
   raw[4]  = 'c'; raw[5] = 'I'; raw[6] = 'C'; raw[7] = 'P';
   raw[8]  = hdr->colour_primaries;
   raw[9]  = hdr->transfer_function;
   raw[10] = hdr->matrix_coefficients;
   raw[11] = hdr->video_full_range_flag;
   return png_write_chunk(intf_s, raw, sizeof(raw));
}

static bool png_write_clli_string(intfstream_t *intf_s,
      const struct rpng_hdr_metadata *hdr)
{
   /* 8-byte payload: MaxCLL, MaxFALL, each a 4-byte unsigned integer in
    * units of 0.0001 cd/m^2 (i.e. cd/m^2 * 10000). */
   uint8_t raw[12 + 8];
   raw[4] = 'c'; raw[5] = 'L'; raw[6] = 'L'; raw[7] = 'I';
   dword_write_be(raw +  8, (uint32_t)(hdr->max_cll  * 10000.0f + 0.5f));
   dword_write_be(raw + 12, (uint32_t)(hdr->max_fall * 10000.0f + 0.5f));
   return png_write_chunk(intf_s, raw, sizeof(raw));
}

static void word_write_be(uint8_t *buf, uint16_t val)
{
   buf[0] = (uint8_t)(val >> 8);
   buf[1] = (uint8_t)(val >> 0);
}

static bool png_write_mdcv_string(intfstream_t *intf_s,
      const struct rpng_hdr_metadata *hdr)
{
   /* 24-byte payload: R,G,B chromaticity pairs then white point, each xy as
    * a 2-byte unsigned integer in units of 0.00002 (value * 50000); then max
    * and min luminance as 4-byte unsigned integers in units of 0.0001
    * cd/m^2 (value * 10000). */
   uint8_t raw[12 + 24];
   int c;
   raw[4] = 'm'; raw[5] = 'D'; raw[6] = 'C'; raw[7] = 'V';
   for (c = 0; c < 3; c++)
   {
      word_write_be(raw + 8 + c * 4 + 0,
            (uint16_t)(hdr->primary_chromaticity[c][0] * 50000.0f + 0.5f));
      word_write_be(raw + 8 + c * 4 + 2,
            (uint16_t)(hdr->primary_chromaticity[c][1] * 50000.0f + 0.5f));
   }
   word_write_be(raw + 20, (uint16_t)(hdr->white_point[0] * 50000.0f + 0.5f));
   word_write_be(raw + 22, (uint16_t)(hdr->white_point[1] * 50000.0f + 0.5f));
   dword_write_be(raw + 24, (uint32_t)(hdr->max_luminance * 10000.0f + 0.5f));
   dword_write_be(raw + 28, (uint32_t)(hdr->min_luminance * 10000.0f + 0.5f));
   return png_write_chunk(intf_s, raw, sizeof(raw));
}

static bool png_write_hdr_chunks(intfstream_t *intf_s,
      const struct rpng_hdr_metadata *hdr)
{
   if (!png_write_cicp_string(intf_s, hdr))
      return false;
   if (hdr->max_cll != 0.0f || hdr->max_fall != 0.0f)
      if (!png_write_clli_string(intf_s, hdr))
         return false;
   if (hdr->write_mdcv)
      if (!png_write_mdcv_string(intf_s, hdr))
         return false;
   return true;
}

static bool png_write_iend_string(intfstream_t* intf_s)
{
   static const uint8_t data[] = {
      0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60, 0x82
   };
   return intfstream_write(intf_s, data, sizeof(data)) == sizeof(data);
}

/* enum rpng_pixfmt lives in rpng.h so that the path-based convenience
 * adapters in file/rpng_file.c (and any external stream caller) can select
 * the format without this TU exposing anything path-related. */

static unsigned rpng_pixfmt_bpp(enum rpng_pixfmt fmt)
{
   switch (fmt)
   {
      case RPNG_PIXFMT_ARGB32:
      case RPNG_PIXFMT_RGBA32:
         return 4;
      case RPNG_PIXFMT_RGB48:
         return 6;
      case RPNG_PIXFMT_XRGB8888:
      case RPNG_PIXFMT_XBGR8888:
      case RPNG_PIXFMT_RGB565:
         /* 32/16-bit sources, but the PNG side is 8-bit RGB. */
      case RPNG_PIXFMT_BGR24:
      default:
         break;
   }
   return 3;
}

#if defined(RPNG_ENC_SSE2)
static INLINE __m128i rpng_swap_rb(__m128i v, __m128i keep)
{
   const __m128i rb = _mm_set1_epi32(0x00ff00ff);
   __m128i t = _mm_or_si128(_mm_slli_epi32(v, 16), _mm_srli_epi32(v, 16));
   return _mm_or_si128(_mm_and_si128(t, rb), _mm_and_si128(v, keep));
}
#endif

static void copy_argb_line(uint8_t *dst, const uint8_t *src, unsigned width)
{
   unsigned i = 0;
#if defined(RPNG_ENC_SSE2)
   for (; i + 4 <= width; i += 4)
      _mm_storeu_si128((__m128i*)(dst + (size_t)i * 4),
            rpng_swap_rb(_mm_loadu_si128((const __m128i*)(src + (size_t)i * 4)),
               _mm_set1_epi32((int)0xff00ff00)));
#elif defined(RPNG_ENC_NEON) && !defined(MSB_FIRST)
   for (; i + 16 <= width; i += 16)
   {
      uint8x16x4_t p = vld4q_u8((const uint8_t*)(src + (size_t)i * 4));
      uint8x16_t b = p.val[0];
      p.val[0] = p.val[2];
      p.val[2] = b;
      vst4q_u8(dst + (size_t)i * 4, p);
   }
#endif
   for (; i < width; i++)
   {
      uint32_t col, rgba;
      memcpy(&col, src + (size_t)i * 4, sizeof(col));
      rgba = retro_cpu_to_be32((col << 8) | (col >> 24));
      memcpy(dst + (size_t)i * 4, &rgba, sizeof(rgba));
   }
}

#ifdef RPNG_ENC_WIDE
/* Each shuffle completes five pixels. The following store replaces
 * byte 15, so neither the load nor the store needs row padding. */
RPNG_TARGET_SSSE3
static void rpng_bgr24_ssse3(uint8_t *dst, const uint8_t *src, size_t len)
{
   const __m128i swap = _mm_setr_epi8(2,1,0, 5,4,3, 8,7,6,
         11,10,9, 14,13,12, -1);
   size_t i = 0;
   for (; i + 16 <= len; i += 15)
   {
      __m128i v = _mm_loadu_si128((const __m128i*)(src + i));
      _mm_storeu_si128((__m128i*)(dst + i), _mm_shuffle_epi8(v, swap));
   }
   for (; i < len; i += 3)
   {
      dst[i]     = src[i + 2];
      dst[i + 1] = src[i + 1];
      dst[i + 2] = src[i];
   }
}
#endif

/* B,G,R -> R,G,B: the outer two bytes of every pixel trade places.  This
 * ran a byte at a time ahead of filters that are all vectorised, and on
 * a 3840x2160 capture it was two thirds of the row work outside deflate.
 *
 * SSE2 has no byte shuffle, but none is needed.  A 16-byte load that
 * starts on a pixel boundary holds each byte's partner two places away,
 * in a pattern that repeats every three bytes: the red slot takes the
 * byte two to the right, the blue slot the byte two to the left, green
 * stays.  Two whole-register byte shifts and three fixed masks build the
 * swap.  The first four pixels (12 bytes) are then complete; the last
 * four bytes are a half-built fifth pixel that the next step's store -
 * 12 bytes on - overwrites, as does the scalar tail after the last
 * step.  NEON loads the three channels as planes and stores them back
 * crossed. */
static void copy_bgr24_line(uint8_t *dst, const uint8_t *src, unsigned width)
{
   size_t i   = 0;
   size_t len = (size_t)width * 3;
#if defined(RPNG_ENC_SSE2)
   {
      const __m128i m_r = _mm_setr_epi8(-1,0,0, -1,0,0, -1,0,0, -1,0,0, -1,0,0, -1);
      const __m128i m_g = _mm_setr_epi8(0,-1,0, 0,-1,0, 0,-1,0, 0,-1,0, 0,-1,0, 0);
      const __m128i m_b = _mm_setr_epi8(0,0,-1, 0,0,-1, 0,0,-1, 0,0,-1, 0,0,-1, 0);
      for (; i + 16 <= len; i += 12)
      {
         __m128i v = _mm_loadu_si128((const __m128i*)(src + i));
         _mm_storeu_si128((__m128i*)(dst + i), _mm_or_si128(
                  _mm_and_si128(v, m_g),
                  _mm_or_si128(_mm_and_si128(_mm_srli_si128(v, 2), m_r),
                               _mm_and_si128(_mm_slli_si128(v, 2), m_b))));
      }
   }
#elif defined(RPNG_ENC_NEON)
   for (; i + 48 <= len; i += 48)
   {
      uint8x16x3_t p = vld3q_u8(src + i);
      uint8x16_t   t = p.val[0];
      p.val[0]       = p.val[2];
      p.val[2]       = t;
      vst3q_u8(dst + i, p);
   }
#endif
   for (; i < len; i += 3)
   {
      dst[i + 2] = src[i    ];
      dst[i + 1] = src[i + 1];
      dst[i    ] = src[i + 2];
   }
}

/* The raw-framebuffer screenshot path - a core's own XRGB8888 or RGB565
 * frame, no readback - converts each row here, and like the BGR24 swap
 * both ran a pixel at a time ahead of vectorised filters.
 *
 * SSE2 builds each pixel as a 32-bit lane 0x00BBGGRR, which is R,G,B,0
 * in memory, and then closes the gaps: within each 64-bit half the odd
 * lane moves down a byte onto the even lane's zero, and the upper half
 * moves down to follow the lower one - four pixels in the first 12
 * bytes, the last four zero and rewritten by the next store or the
 * scalar tail.  NEON works on channel planes and stores them with vst3. */
#if defined(RPNG_ENC_SSE2)
static INLINE __m128i rpng_pack_rgb0x4(__m128i v)
{
   const __m128i lo = _mm_set_epi32(0, 0x00FFFFFF, 0, 0x00FFFFFF);
   const __m128i hi = _mm_set_epi32(0x0000FFFF, (int)0xFF000000,
                                    0x0000FFFF, (int)0xFF000000);
   __m128i e = _mm_or_si128(_mm_and_si128(v, lo),
                            _mm_and_si128(_mm_srli_epi64(v, 8), hi));
   return _mm_or_si128(_mm_move_epi64(e),
                       _mm_slli_si128(_mm_srli_si128(e, 8), 6));
}

/* Four R5G6B5 values in 32-bit lanes -> 0x00BBGGRR, replicating each
 * channel's top bits into its low ones as pixconv_rgb565_to_xbgr8888. */
static INLINE __m128i rpng_rgb565_to_rgb0x4(__m128i c)
{
   const __m128i m_b  = _mm_set1_epi32(0x001F);
   const __m128i m_r  = _mm_set1_epi32(0xF800);
   const __m128i m_g  = _mm_set1_epi32(0x07E0);
   const __m128i m_br = _mm_set1_epi32(0x070007);
   const __m128i m_gl = _mm_set1_epi32(0x000300);
   __m128i br = _mm_or_si128(_mm_slli_epi32(_mm_and_si128(c, m_b), 19),
                             _mm_srli_epi32(_mm_and_si128(c, m_r), 8));
   __m128i g  = _mm_slli_epi32(_mm_and_si128(c, m_g), 5);
   br = _mm_or_si128(br, _mm_and_si128(_mm_srli_epi32(br, 5), m_br));
   g  = _mm_or_si128(g,  _mm_and_si128(_mm_srli_epi32(g,  6), m_gl));
   return _mm_or_si128(br, g);
}
#endif

/* X8R8G8B8 -> PNG RGB.  The X byte is ignored. */
static void copy_xrgb8888_line(uint8_t *dst, const uint32_t *src,
      unsigned width)
{
   unsigned i = 0;
#if defined(RPNG_ENC_SSE2)
   {
      for (; i + 6 <= width; i += 4)
      {
         __m128i v = _mm_loadu_si128((const __m128i*)(src + i));
         _mm_storeu_si128((__m128i*)(dst + (size_t)i * 3),
               rpng_pack_rgb0x4(rpng_swap_rb(v, _mm_set1_epi32(0x0000ff00))));
      }
   }
#elif defined(RPNG_ENC_NEON) && !defined(__ARM_BIG_ENDIAN)
   for (; i + 16 <= width; i += 16)
   {
      uint8x16x4_t p = vld4q_u8((const uint8_t*)(src + i)); /* B,G,R,X */
      uint8x16x3_t q;
      q.val[0] = p.val[2];
      q.val[1] = p.val[1];
      q.val[2] = p.val[0];
      vst3q_u8(dst + (size_t)i * 3, q);
   }
#endif
   for (dst += (size_t)i * 3; i < width; i++)
   {
      uint32_t px = src[i];
      *dst++      = (uint8_t)(px >> 16); /* R */
      *dst++      = (uint8_t)(px >>  8); /* G */
      *dst++      = (uint8_t)(px >>  0); /* B */
   }
}

/* X8B8G8R8 (R,G,B,X in memory) -> PNG RGB.  Each 32-bit lane is
 * already 0xXXBBGGRR, so SSE2 drops the X byte and closes the gaps as
 * the XRGB8888 path does after its rotate; NEON stores the first three
 * of the four channel planes. */
static void copy_xbgr8888_line(uint8_t *dst, const uint32_t *src,
      unsigned width)
{
   unsigned i = 0;
#if defined(RPNG_ENC_SSE2)
   {
      const __m128i m_rgb = _mm_set1_epi32(0x00FFFFFF);
      for (; i + 6 <= width; i += 4)
      {
         __m128i v = _mm_loadu_si128((const __m128i*)(src + i));
         _mm_storeu_si128((__m128i*)(dst + (size_t)i * 3),
               rpng_pack_rgb0x4(_mm_and_si128(v, m_rgb)));
      }
   }
#elif defined(RPNG_ENC_NEON) && !defined(__ARM_BIG_ENDIAN)
   for (; i + 16 <= width; i += 16)
   {
      uint8x16x4_t p = vld4q_u8((const uint8_t*)(src + i)); /* R,G,B,X */
      uint8x16x3_t q;
      q.val[0] = p.val[0];
      q.val[1] = p.val[1];
      q.val[2] = p.val[2];
      vst3q_u8(dst + (size_t)i * 3, q);
   }
#endif
   {
      const uint8_t *s8 = (const uint8_t*)(src + i);
      for (dst += (size_t)i * 3; i < width; i++, s8 += 4)
      {
         *dst++ = s8[0]; /* R */
         *dst++ = s8[1]; /* G */
         *dst++ = s8[2]; /* B */
      }
   }
}

/* R5G6B5 -> PNG RGB, expanding channels exactly as the scaler's
 * conv_rgb565_bgr24 does so this path is pixel-identical to the
 * historical convert-then-encode path. */
static void copy_rgb565_line(uint8_t *dst, const uint16_t *src,
      unsigned width)
{
   unsigned i = 0;
#if defined(RPNG_ENC_SSE2)
   {
      const __m128i z = _mm_setzero_si128();
      for (; i + 10 <= width; i += 8)
      {
         __m128i c = _mm_loadu_si128((const __m128i*)(src + i));
         uint8_t *d = dst + (size_t)i * 3;
         _mm_storeu_si128((__m128i*)d, rpng_pack_rgb0x4(
                  rpng_rgb565_to_rgb0x4(_mm_unpacklo_epi16(c, z))));
         _mm_storeu_si128((__m128i*)(d + 12), rpng_pack_rgb0x4(
                  rpng_rgb565_to_rgb0x4(_mm_unpackhi_epi16(c, z))));
      }
   }
#elif defined(RPNG_ENC_NEON)
   /* vsri keeps a byte's top bits and slides its own top bits in
    * below them: the same replication, one instruction a channel. */
   for (; i + 8 <= width; i += 8)
   {
      uint16x8_t  c = vld1q_u16(src + i);
      uint8x8_t   r = vshrn_n_u16(c, 8);                /* rrrrrggg */
      uint8x8_t   g = vshrn_n_u16(c, 3);                /* gggggg.. */
      uint8x8_t   b = vmovn_u16(vshlq_n_u16(c, 3));     /* bbbbb000 */
      uint8x8x3_t q;
      q.val[0] = vsri_n_u8(r, r, 5);
      q.val[1] = vsri_n_u8(g, g, 6);
      q.val[2] = vsri_n_u8(b, b, 5);
      vst3_u8(dst + (size_t)i * 3, q);
   }
#endif
   for (dst += (size_t)i * 3; i < width; i++)
   {
      uint32_t px = pixconv_rgb565_to_xrgb8888(src[i]);
      *dst++      = (uint8_t)(px >> 16);
      *dst++      = (uint8_t)(px >>  8);
      *dst++      = (uint8_t)(px);
   }
}

#ifdef RPNG_ENC_WIDE
/* Each shuffle drops the unused byte from four pixels per lane.
 * Close the lane gap and store exactly six words, even at row end. */
/* MSVC uses noinline on the dispatch boundary only. */
#ifndef _MSC_VER
RPNG_TARGET_AVX2
#endif
static INLINE void rpng_store_rgb8(uint8_t *dst, __m256i pixels, __m256i order)
{
   __m256i rgb = _mm256_shuffle_epi8(pixels, order);
   rgb = _mm256_permutevar8x32_epi32(rgb,
         _mm256_setr_epi32(0, 1, 2, 4, 5, 6, 0, 0));
   _mm256_maskstore_epi32((int*)(void*)dst,
         _mm256_setr_epi32(-1,-1,-1,-1,-1,-1,0,0), rgb);
}

RPNG_TARGET_AVX2
static void rpng_pack_8888_avx2(uint8_t *dst, const uint8_t *src,
      unsigned width, bool xbgr)
{
   __m128i mask = xbgr
      ? _mm_setr_epi8(0,1,2, 4,5,6, 8,9,10, 12,13,14, -1,-1,-1,-1)
      : _mm_setr_epi8(2,1,0, 6,5,4, 10,9,8, 14,13,12, -1,-1,-1,-1);
   __m256i order = _mm256_broadcastsi128_si256(mask);
   while (width >= 8)
   {
      rpng_store_rgb8(dst, _mm256_loadu_si256((const __m256i*)src), order);
      dst += 24;
      src += 32;
      width -= 8;
   }
   if (width)
   {
      if (xbgr)
         copy_xbgr8888_line(dst, (const uint32_t*)(const void*)src, width);
      else
         copy_xrgb8888_line(dst, (const uint32_t*)(const void*)src, width);
   }
}

RPNG_TARGET_AVX2
static void rpng_pack_565_avx2(uint8_t *dst, const uint8_t *src, unsigned width)
{
   __m256i order = _mm256_broadcastsi128_si256(
         _mm_setr_epi8(2,1,0, 6,5,4, 10,9,8, 14,13,12, -1,-1,-1,-1));
   while (width >= 8)
   {
      __m256i c = _mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i*)src));
      /* Align red and blue in separate bytes, then replicate their
       * high bits together. Green needs six-bit replication. */
      __m256i br = _mm256_and_si256(_mm256_or_si256(
               _mm256_slli_epi32(c, 8), _mm256_slli_epi32(c, 3)),
               _mm256_set1_epi32(0xf800f8));
      __m256i g = _mm256_and_si256(_mm256_slli_epi32(c, 5),
            _mm256_set1_epi32(0xfc00));
      br = _mm256_or_si256(br, _mm256_and_si256(
               _mm256_srli_epi32(br, 5), _mm256_set1_epi32(0x070007)));
      g = _mm256_or_si256(g, _mm256_and_si256(
               _mm256_srli_epi32(g, 6), _mm256_set1_epi32(0x300)));
      rpng_store_rgb8(dst, _mm256_or_si256(br, g), order);
      dst += 24;
      src += 16;
      width -= 8;
   }
   if (width)
      copy_rgb565_line(dst, (const uint16_t*)(const void*)src, width);
}
#endif

/* 16-bit-per-channel RGB. PNG stores 16-bit samples big-endian, so each
 * host-order R,G,B sample is written most-significant byte first. Input is
 * three uint16_t per pixel in R,G,B order (already the PNG channel order,
 * unlike the BGR 8-bit path). */
#ifndef MSB_FIRST
static void copy_rgb48_line(uint8_t *dst, const uint8_t *src, unsigned width)
{
   size_t i = 0, samples = (size_t)width * 3;
#if defined(RPNG_ENC_SSE2)
   for (; i + 8 <= samples; i += 8)
   {
      __m128i v = _mm_loadu_si128((const __m128i*)(src + 2 * i));
      _mm_storeu_si128((__m128i*)(dst + 2 * i),
            _mm_or_si128(_mm_slli_epi16(v, 8), _mm_srli_epi16(v, 8)));
   }
#elif defined(RPNG_ENC_NEON)
   for (; i + 8 <= samples; i += 8)
      vst1q_u8(dst + 2 * i, vrev16q_u8(vld1q_u8((const uint8_t*)(src + 2 * i))));
#endif
   for (; i < samples; i++)
   {
      uint16_t sample;
      memcpy(&sample, src + 2 * i, sizeof(sample));
      sample = retro_cpu_to_be16(sample);
      memcpy(dst + 2 * i, &sample, sizeof(sample));
   }
}
#endif

/* Forward filtering, fused with the sum-of-absolute-differences score
 * that picks between the results.
 *
 * The encode direction has no serial dependency - every predictor input
 * is a *raw* byte, not a byte this pass just produced - so unlike the
 * decoder these loops vectorise across the full register width.  Fusing
 * the score in removes four extra passes over the row: the old shape
 * wrote each filtered row and then read it back to score it.
 *
 * The score is sum(|(int8)b|), the standard minimum-sum-of-absolute-
 * differences heuristic.  |(int8)b| is min(b, 256 - b) on unsigned
 * bytes, which is one min and one subtract, and psadbw then accumulates
 * a whole register with no widening. */

#if defined(RPNG_ENC_SSE2)
static INLINE __m128i rpng_abs_i8(__m128i v)
{
   return _mm_min_epu8(v, _mm_sub_epi8(_mm_setzero_si128(), v));
}

static INLINE unsigned rpng_sad_final(__m128i acc)
{
   return (unsigned)_mm_cvtsi128_si32(acc)
        + (unsigned)_mm_cvtsi128_si32(_mm_srli_si128(acc, 8));
}

/* Paeth predictor over 16 unsigned bytes, without widening.
 *
 * pa = |b - c| and pb = |a - c| are plain byte absolute differences.
 * pc = |a + b - 2c| = |(b - c) + (a - c)| needs nine bits, but only
 * where both differences have the same sign, and there it is pa + pb -
 * no smaller than either, so saturating it at 255 cannot change how it
 * compares with pa or pb (both <= 255).  Where the signs differ it is
 * |pa - pb|, which fits.  (b == c or a == c makes both forms equal, so
 * the sign of a zero difference does not matter.)  The selection is
 * the scalar rpng_paeth_pred()'s: a unless pa > pb or pa > pc, then b
 * unless pb > pc.  Twice the lanes of the widened form it replaces,
 * and checked against the scalar predictor for all 2^24 inputs. */
static INLINE __m128i rpng_absdiff_u8(__m128i x, __m128i y)
{
   return _mm_or_si128(_mm_subs_epu8(x, y), _mm_subs_epu8(y, x));
}

static INLINE __m128i rpng_gt_u8(__m128i x, __m128i y)
{
   return _mm_xor_si128(_mm_cmpeq_epi8(_mm_subs_epu8(x, y),
            _mm_setzero_si128()), _mm_set1_epi8(-1));
}

static INLINE __m128i rpng_paeth_pred_epu8(__m128i a, __m128i b, __m128i c)
{
   const __m128i z = _mm_setzero_si128();
   __m128i pa     = rpng_absdiff_u8(b, c);
   __m128i pb     = rpng_absdiff_u8(a, c);
   /* 0xFF where b >= c and a >= c agree */
   __m128i same   = _mm_cmpeq_epi8(
         _mm_cmpeq_epi8(_mm_subs_epu8(c, b), z),
         _mm_cmpeq_epi8(_mm_subs_epu8(c, a), z));
   __m128i pc     = _mm_or_si128(
         _mm_and_si128(   same, _mm_adds_epu8(pa, pb)),
         _mm_andnot_si128(same, rpng_absdiff_u8(pa, pb)));
   __m128i not_a  = _mm_or_si128(rpng_gt_u8(pa, pb), rpng_gt_u8(pa, pc));
   __m128i pick_c = rpng_gt_u8(pb, pc);
   __m128i bc_sel = _mm_or_si128(_mm_andnot_si128(pick_c, b),
                                 _mm_and_si128(   pick_c, c));
   return           _mm_or_si128(_mm_andnot_si128(not_a,  a),
                                 _mm_and_si128(   not_a,  bc_sel));
}
#endif

#if defined(RPNG_ENC_NEON)
static INLINE uint8x16_t rpng_abs_i8(uint8x16_t v)
{
   return vminq_u8(v, vsubq_u8(vdupq_n_u8(0), v));
}

/* The byte-wide Paeth predictor; see the SSE2 version for why the
 * saturated pc is exact. */
static INLINE uint8x16_t rpng_paeth_pred_u8(
      uint8x16_t a, uint8x16_t b, uint8x16_t c)
{
   uint8x16_t pa     = vabdq_u8(b, c);
   uint8x16_t pb     = vabdq_u8(a, c);
   uint8x16_t same   = vceqq_u8(vcgeq_u8(b, c), vcgeq_u8(a, c));
   uint8x16_t pc     = vbslq_u8(same, vqaddq_u8(pa, pb), vabdq_u8(pa, pb));
   uint8x16_t not_a  = vorrq_u8(vcgtq_u8(pa, pb), vcgtq_u8(pa, pc));
   uint8x16_t pick_c = vcgtq_u8(pb, pc);
   uint8x16_t bc_sel = vbslq_u8(pick_c, c, b);
   return              vbslq_u8(not_a,  bc_sel, a);
}
#endif

/* |(int8)b| without a branch, for the scalar paths.  The conditional
 * form the old code used compiled to a branch that mispredicts on image
 * data as often as not. */
static INLINE unsigned rpng_abs8(uint8_t b)
{
   int v = (int)(int8_t)b;
   int m = v >> (sizeof(int) * 8 - 1);
   return (unsigned)((v + m) ^ m);
}

static INLINE int rpng_paeth_pred(int a, int b, int c)
{
   int pa   = b - c;
   int pb   = a - c;
   int pc   = pa + pb;
   int apa  = pa < 0 ? -pa : pa;
   int apb  = pb < 0 ? -pb : pb;
   int apc  = pc < 0 ? -pc : pc;
   int nota = -(int)((apa > apb) | (apa > apc));
   int pick = -(int)(apb > apc);
   int bc   = (b & ~pick) | (c & pick);
   return (a & ~nota) | (bc & nota);
}

static unsigned filter_up(uint8_t *target, const uint8_t *line,
      const uint8_t *prev, unsigned width, unsigned bpp)
{
   size_t i = 0, len = (size_t)width * bpp;
   unsigned cnt = 0;
#if defined(RPNG_ENC_SSE2)
   {
      __m128i acc = _mm_setzero_si128();
      for (; i + 16 <= len; i += 16)
      {
         __m128i v = _mm_sub_epi8(
               _mm_loadu_si128((const __m128i*)(line + i)),
               _mm_loadu_si128((const __m128i*)(prev + i)));
         _mm_storeu_si128((__m128i*)(target + i), v);
         acc = _mm_add_epi64(acc,
               _mm_sad_epu8(rpng_abs_i8(v), _mm_setzero_si128()));
      }
      cnt = rpng_sad_final(acc);
   }
#elif defined(RPNG_ENC_NEON)
   {
      uint32x4_t acc = vdupq_n_u32(0);
      for (; i + 16 <= len; i += 16)
      {
         uint8x16_t v = vsubq_u8(vld1q_u8(line + i), vld1q_u8(prev + i));
         vst1q_u8(target + i, v);
         acc = vpadalq_u16(acc, vpaddlq_u8(rpng_abs_i8(v)));
      }
      cnt = vgetq_lane_u32(acc, 0) + vgetq_lane_u32(acc, 1)
          + vgetq_lane_u32(acc, 2) + vgetq_lane_u32(acc, 3);
   }
#endif
   for (; i < len; i++)
   {
      target[i] = (uint8_t)(line[i] - prev[i]);
      cnt      += rpng_abs8(target[i]);
   }
   return cnt;
}

static unsigned filter_sub(uint8_t *target, const uint8_t *line,
      unsigned width, unsigned bpp, unsigned *none)
{
   size_t i, len = (size_t)width * bpp;
   unsigned raw, cnt = 0;
   for (i = 0; i < bpp && i < len; i++)
   {
      target[i] = line[i];
      cnt      += rpng_abs8(target[i]);
   }
   raw = cnt;
#if defined(RPNG_ENC_SSE2)
   {
      __m128i plain = _mm_setzero_si128();
      __m128i acc = _mm_setzero_si128();
      for (; i + 16 <= len; i += 16)
      {
         __m128i x = _mm_loadu_si128((const __m128i*)(line + i));
         __m128i v = _mm_sub_epi8(x,
               _mm_loadu_si128((const __m128i*)(line + i - bpp)));
         plain = _mm_add_epi64(plain,
               _mm_sad_epu8(rpng_abs_i8(x), _mm_setzero_si128()));
         _mm_storeu_si128((__m128i*)(target + i), v);
         acc = _mm_add_epi64(acc,
               _mm_sad_epu8(rpng_abs_i8(v), _mm_setzero_si128()));
      }
      raw += rpng_sad_final(plain);
      cnt += rpng_sad_final(acc);
   }
#elif defined(RPNG_ENC_NEON)
   {
      uint32x4_t plain = vdupq_n_u32(0);
      uint32x4_t acc = vdupq_n_u32(0);
      for (; i + 16 <= len; i += 16)
      {
         uint8x16_t x = vld1q_u8(line + i);
         uint8x16_t v = vsubq_u8(x, vld1q_u8(line + i - bpp));
         plain = vpadalq_u16(plain, vpaddlq_u8(rpng_abs_i8(x)));
         vst1q_u8(target + i, v);
         acc = vpadalq_u16(acc, vpaddlq_u8(rpng_abs_i8(v)));
      }
      raw += vgetq_lane_u32(plain, 0) + vgetq_lane_u32(plain, 1)
           + vgetq_lane_u32(plain, 2) + vgetq_lane_u32(plain, 3);
      cnt += vgetq_lane_u32(acc, 0) + vgetq_lane_u32(acc, 1)
           + vgetq_lane_u32(acc, 2) + vgetq_lane_u32(acc, 3);
   }
#endif
   for (; i < len; i++)
   {
      raw += rpng_abs8(line[i]);
      target[i] = (uint8_t)(line[i] - line[i - bpp]);
      cnt      += rpng_abs8(target[i]);
   }
   *none = raw;
   return cnt;
}

static INLINE unsigned filter_avg(uint8_t *target, const uint8_t *line,
      const uint8_t *prev, unsigned width, unsigned bpp)
{
   size_t i, len = (size_t)width * bpp;
   unsigned cnt = 0;
   if (!prev)
   {
      /* First row: the upper neighbour is zero. */
      for (i = 0; i < len; i++)
      {
         unsigned left = i < bpp ? 0 : line[i - bpp];
         target[i] = (uint8_t)(line[i] - (left >> 1));
         cnt += rpng_abs8(target[i]);
      }
      return cnt;
   }
   for (i = 0; i < bpp && i < len; i++)
   {
      target[i] = (uint8_t)(line[i] - (prev[i] >> 1));
      cnt      += rpng_abs8(target[i]);
   }
#if defined(RPNG_ENC_SSE2)
   {
      /* floor((l + p) / 2) == pavgb(l, p) - ((l ^ p) & 1), pavgb being
       * the rounding-up form. */
      const __m128i one = _mm_set1_epi8(1);
      __m128i acc = _mm_setzero_si128();
      for (; i + 16 <= len; i += 16)
      {
         __m128i l = _mm_loadu_si128((const __m128i*)(line + i - bpp));
         __m128i p = _mm_loadu_si128((const __m128i*)(prev + i));
         __m128i m = _mm_sub_epi8(_mm_avg_epu8(l, p),
               _mm_and_si128(_mm_xor_si128(l, p), one));
         __m128i v = _mm_sub_epi8(
               _mm_loadu_si128((const __m128i*)(line + i)), m);
         _mm_storeu_si128((__m128i*)(target + i), v);
         acc = _mm_add_epi64(acc,
               _mm_sad_epu8(rpng_abs_i8(v), _mm_setzero_si128()));
      }
      cnt += rpng_sad_final(acc);
   }
#elif defined(RPNG_ENC_NEON)
   {
      /* vhaddq_u8 is already the flooring halving add. */
      uint32x4_t acc = vdupq_n_u32(0);
      for (; i + 16 <= len; i += 16)
      {
         uint8x16_t m = vhaddq_u8(vld1q_u8(line + i - bpp), vld1q_u8(prev + i));
         uint8x16_t v = vsubq_u8(vld1q_u8(line + i), m);
         vst1q_u8(target + i, v);
         acc = vpadalq_u16(acc, vpaddlq_u8(rpng_abs_i8(v)));
      }
      cnt += vgetq_lane_u32(acc, 0) + vgetq_lane_u32(acc, 1)
           + vgetq_lane_u32(acc, 2) + vgetq_lane_u32(acc, 3);
   }
#endif
   for (; i < len; i++)
   {
      target[i] = (uint8_t)(line[i] - ((line[i - bpp] + prev[i]) >> 1));
      cnt      += rpng_abs8(target[i]);
   }
   return cnt;
}

typedef struct rpng_scores
{
   unsigned none, sub, up, avg;
} rpng_scores_t;

#ifdef RPNG_ENC_WIDE
RPNG_TARGET_AVX2
static unsigned rpng_sum256(__m256i acc)
{
   return rpng_sad_final(_mm_add_epi64(_mm256_castsi256_si128(acc),
            _mm256_extracti128_si256(acc, 1)));
}

RPNG_TARGET_AVX512
static unsigned rpng_sum512(__m512i acc)
{
   return (unsigned)_mm512_reduce_add_epi64(acc);
}

/* Score all four simple predictors in one pass. Keep Sub and Up in
 * the two scratch slots. Average only needs storing if it wins. */
RPNG_TARGET_AVX2
static void rpng_score_avx2(rpng_scores_t *scores, uint8_t *sub,
      uint8_t *up, const uint8_t *line, const uint8_t *prev,
      size_t end, unsigned bpp)
{
   size_t i;
   const __m256i z = _mm256_setzero_si256();
   const __m256i one = _mm256_set1_epi8(1);
   __m256i sn = z, ss = z, su = z, sa = z;
   for (i = bpp; i < end; i += 32)
   {
      __m256i x = _mm256_loadu_si256((const __m256i*)(line + i));
      __m256i l = _mm256_loadu_si256((const __m256i*)(line + i - bpp));
      __m256i p = _mm256_loadu_si256((const __m256i*)(prev + i));
      __m256i s = _mm256_sub_epi8(x, l);
      __m256i u = _mm256_sub_epi8(x, p);
      __m256i a = _mm256_add_epi8(_mm256_sub_epi8(x, _mm256_avg_epu8(l, p)),
            _mm256_and_si256(_mm256_xor_si256(l, p), one));
      _mm256_storeu_si256((__m256i*)(sub + i), s);
      _mm256_storeu_si256((__m256i*)(up + i), u);
      sn = _mm256_add_epi64(sn, _mm256_sad_epu8(_mm256_abs_epi8(x), z));
      ss = _mm256_add_epi64(ss, _mm256_sad_epu8(_mm256_abs_epi8(s), z));
      su = _mm256_add_epi64(su, _mm256_sad_epu8(_mm256_abs_epi8(u), z));
      sa = _mm256_add_epi64(sa, _mm256_sad_epu8(_mm256_abs_epi8(a), z));
   }
   scores->none = rpng_sum256(sn);
   scores->sub = rpng_sum256(ss);
   scores->up = rpng_sum256(su);
   scores->avg = rpng_sum256(sa);
}

RPNG_TARGET_AVX512
static void rpng_score_avx512(rpng_scores_t *scores, uint8_t *sub,
      uint8_t *up, const uint8_t *line, const uint8_t *prev,
      size_t end, unsigned bpp)
{
   size_t i;
   const __m512i z = _mm512_setzero_si512();
   const __m512i one = _mm512_set1_epi8(1);
   __m512i sn = z, ss = z, su = z, sa = z;
   for (i = bpp; i < end; i += 64)
   {
      __m512i x = _mm512_loadu_si512((line + i));
      __m512i l = _mm512_loadu_si512((line + i - bpp));
      __m512i p = _mm512_loadu_si512((prev + i));
      __m512i s = _mm512_sub_epi8(x, l);
      __m512i u = _mm512_sub_epi8(x, p);
      __m512i a = _mm512_add_epi8(_mm512_sub_epi8(x, _mm512_avg_epu8(l, p)),
            _mm512_and_si512(_mm512_xor_si512(l, p), one));
      _mm512_storeu_si512((sub + i), s);
      _mm512_storeu_si512((up + i), u);
      sn = _mm512_add_epi64(sn, _mm512_sad_epu8(_mm512_abs_epi8(x), z));
      ss = _mm512_add_epi64(ss, _mm512_sad_epu8(_mm512_abs_epi8(s), z));
      su = _mm512_add_epi64(su, _mm512_sad_epu8(_mm512_abs_epi8(u), z));
      sa = _mm512_add_epi64(sa, _mm512_sad_epu8(_mm512_abs_epi8(a), z));
   }
   scores->none = rpng_sum512(sn);
   scores->sub = rpng_sum512(ss);
   scores->up = rpng_sum512(su);
   scores->avg = rpng_sum512(sa);
}

static void rpng_score_pixels(rpng_scores_t *scores, uint8_t *sub,
      uint8_t *up, const uint8_t *line, const uint8_t *prev,
      size_t i, size_t end, unsigned bpp)
{
   for (; i < end; i++)
   {
      unsigned l = i < bpp ? 0 : line[i - bpp];
      sub[i] = (uint8_t)(line[i] - l);
      up[i]  = (uint8_t)(line[i] - prev[i]);
      scores->none += rpng_abs8(line[i]);
      scores->sub  += rpng_abs8(sub[i]);
      scores->up   += rpng_abs8(up[i]);
      scores->avg  += rpng_abs8((uint8_t)(line[i] - ((l + prev[i]) >> 1)));
   }
}

/* Paeth chooses a on ties, then b, then c. The upper-left c can
 * win only between a and b. There its distance is |pa - pb|, so
 * all three distances fit in bytes without widening. Each kernel
 * handles full vectors after the first pixel. */
RPNG_TARGET_AVX2
static unsigned rpng_paeth_avx2(uint8_t *dst, const uint8_t *row,
      const uint8_t *prev, size_t end, unsigned bpp)
{
   size_t i;
   const __m256i z = _mm256_setzero_si256();
   __m256i acc = z;
   for (i = bpp; i < end; i += 32)
   {
      __m256i a = _mm256_loadu_si256((const __m256i*)(row + i - bpp));
      __m256i b = _mm256_loadu_si256((const __m256i*)(prev + i));
      __m256i c = _mm256_loadu_si256((const __m256i*)(prev + i - bpp));
      __m256i pa = _mm256_sub_epi8(_mm256_max_epu8(b, c), _mm256_min_epu8(b, c));
      __m256i pb = _mm256_sub_epi8(_mm256_max_epu8(a, c), _mm256_min_epu8(a, c));
      __m256i lo = _mm256_min_epu8(pa, pb);
      __m256i pc = _mm256_sub_epi8(_mm256_max_epu8(pa, pb), lo);
      __m256i ab = _mm256_blendv_epi8(b, a, _mm256_cmpeq_epi8(lo, pa));
      __m256i between = _mm256_xor_si256(
            _mm256_cmpeq_epi8(_mm256_min_epu8(a, c), c),
            _mm256_cmpeq_epi8(_mm256_min_epu8(b, c), c));
      __m256i wins = _mm256_andnot_si256(
            _mm256_cmpeq_epi8(_mm256_min_epu8(lo, pc), lo), between);
      __m256i pred = _mm256_blendv_epi8(ab, c, wins);
      __m256i v = _mm256_sub_epi8(
            _mm256_loadu_si256((const __m256i*)(row + i)), pred);
      _mm256_storeu_si256((__m256i*)(dst + i), v);
      acc = _mm256_add_epi64(acc, _mm256_sad_epu8(_mm256_abs_epi8(v), z));
   }
   return rpng_sum256(acc);
}

RPNG_TARGET_AVX512
static unsigned rpng_paeth_avx512(uint8_t *dst, const uint8_t *row,
      const uint8_t *prev, size_t end, unsigned bpp)
{
   size_t i;
   const __m512i z = _mm512_setzero_si512();
   __m512i acc = z;
   for (i = bpp; i < end; i += 64)
   {
      __m512i a = _mm512_loadu_si512(row + i - bpp);
      __m512i b = _mm512_loadu_si512(prev + i);
      __m512i c = _mm512_loadu_si512(prev + i - bpp);
      __m512i pa = _mm512_sub_epi8(_mm512_max_epu8(b, c), _mm512_min_epu8(b, c));
      __m512i pb = _mm512_sub_epi8(_mm512_max_epu8(a, c), _mm512_min_epu8(a, c));
      __m512i lo = _mm512_min_epu8(pa, pb);
      __m512i pc = _mm512_sub_epi8(_mm512_max_epu8(pa, pb), lo);
      __mmask64 between = _mm512_cmpge_epu8_mask(a, c) ^ _mm512_cmpge_epu8_mask(b, c);
      __m512i ab = _mm512_mask_blend_epi8(_mm512_cmple_epu8_mask(pa, pb), b, a);
      __m512i pred = _mm512_mask_mov_epi8(ab, between & _mm512_cmplt_epu8_mask(pc, lo), c);
      __m512i v = _mm512_sub_epi8(_mm512_loadu_si512(row + i), pred);
      _mm512_storeu_si512(dst + i, v);
      acc = _mm512_add_epi64(acc, _mm512_sad_epu8(_mm512_abs_epi8(v), z));
   }
   return rpng_sum512(acc);
}
#endif

static unsigned filter_paeth(uint8_t *target,
      const uint8_t *line, const uint8_t *prev,
      unsigned width, unsigned bpp, unsigned wide, unsigned best)
{
   size_t i, len = (size_t)width * bpp;
   unsigned cnt = 0;
   for (i = 0; i < bpp && i < len; i++)
   {
      target[i] = (uint8_t)(line[i] - prev[i]);  /* paeth(0, b, 0) == b */
      cnt      += rpng_abs8(target[i]);
   }
   /* Paeth must strictly beat the incumbent. Only prune when the
    * complete SAD cannot wrap. */
   if (len <= UINT_MAX / 128 && cnt >= best)
      return cnt;
#ifdef RPNG_ENC_WIDE
   if (wide)
   {
      size_t end = i + ((len - i) & ~(size_t)(wide - 1));
      cnt += wide == 64
         ? rpng_paeth_avx512(target, line, prev, end, bpp)
         : rpng_paeth_avx2(target, line, prev, end, bpp);
      i = end;
   }
#else
   (void)wide;
#endif
#if defined(RPNG_ENC_SSE2)
   {
      const __m128i z = _mm_setzero_si128();
      __m128i acc = _mm_setzero_si128();
      for (; i + 16 <= len; i += 16)
      {
         __m128i pr = rpng_paeth_pred_epu8(
               _mm_loadu_si128((const __m128i*)(line + i - bpp)),
               _mm_loadu_si128((const __m128i*)(prev + i)),
               _mm_loadu_si128((const __m128i*)(prev + i - bpp)));
         __m128i v  = _mm_sub_epi8(
               _mm_loadu_si128((const __m128i*)(line + i)), pr);
         _mm_storeu_si128((__m128i*)(target + i), v);
         acc = _mm_add_epi64(acc, _mm_sad_epu8(rpng_abs_i8(v), z));
      }
      cnt += rpng_sad_final(acc);
   }
#elif defined(RPNG_ENC_NEON)
   {
      uint32x4_t acc = vdupq_n_u32(0);
      for (; i + 16 <= len; i += 16)
      {
         uint8x16_t pr = rpng_paeth_pred_u8(vld1q_u8(line + i - bpp),
               vld1q_u8(prev + i), vld1q_u8(prev + i - bpp));
         uint8x16_t v  = vsubq_u8(vld1q_u8(line + i), pr);
         vst1q_u8(target + i, v);
         acc = vpadalq_u16(acc, vpaddlq_u8(rpng_abs_i8(v)));
      }
      cnt += vgetq_lane_u32(acc, 0) + vgetq_lane_u32(acc, 1)
           + vgetq_lane_u32(acc, 2) + vgetq_lane_u32(acc, 3);
   }
#endif
   for (; i < len; i++)
   {
      target[i] = (uint8_t)(line[i] - rpng_paeth_pred(
               line[i - bpp], prev[i], prev[i - bpp]));
      cnt      += rpng_abs8(target[i]);
   }
   return cnt;
}

/* Size of the per-chunk deflate output buffer.  A screenshot-sized
 * encode will fill this many times over and produce multiple IDAT
 * chunks; smaller than zlib's default window (32 KiB) to keep
 * peak memory low while large enough to amortise chunk-header
 * overhead (12 bytes per IDAT). */
#define IDAT_CHUNK_SIZE 16384

/* The encoder between steps: everything the row loop carries. */
struct rpng_encoder
{
   const struct trans_stream_backend *backend;
   void *stream;
   intfstream_t *intf_s;
   const uint8_t *data;      /* next row, or first row for thumbnails */
   uint64_t x_step, y_step;  /* 16 fractional bits, zero for 1:1 */
   uint8_t *rgba_line;
   uint8_t *prev_encoded;
   uint8_t *filtered[2];
   /* IDAT in final memory or in stream staging storage:
    *   [0..4):        length field (filled in at flush time)
    *   [4..8):        "IDAT"
    *   [8..8+IDAT_CHUNK_SIZE): deflate output, followed by CRC */
   uint8_t *chunk_buf;
   uint8_t *memory;
   size_t capacity;
   size_t workspace_size;
   size_t chunk_limit;
   size_t line_len;
   unsigned filter_bytes;
   bool shuffle_bgr;
   bool pack_avx2;
   bool previous_zero;
   bool zero_residual;
   size_t source_bytes;
   bool complete;
   /* How many bytes deflate has produced into the current chunk_buf
    * since the last set_out.  Reset by rpng_start_chunk. */
   size_t chunk_fill;
   signed pitch;
   unsigned width;
   unsigned height;
   unsigned bpp;
   unsigned row;             /* rows encoded so far */
   enum rpng_pixfmt fmt;
};

void rpng_encode_free(rpng_encoder_t *e)
{
   if (!e)
      return;
   if (e->backend && e->stream && e->backend->stream_free)
      e->backend->stream_free(e->stream);
   free(e);
}

/* Share one idle workspace across screenshots, file and memory saves.
 * Active encoders are exclusively owned. Standalone library builds
 * without the screenshot shutdown hook retain nothing. */
#if defined(HAVE_SCREENSHOTS) && defined(RETRO_ATOMIC_HAS_PTR)
static retro_atomic_ptr_t rpng_idle;
#endif

void rpng_encode_recycle(rpng_encoder_t *e)
{
#if defined(HAVE_SCREENSHOTS) && defined(RETRO_ATOMIC_HAS_PTR)
   if (e && e->complete)
      e = (rpng_encoder_t*)retro_atomic_exchange_ptr(&rpng_idle, e);
#endif
   rpng_encode_free(e);
}

void rpng_encode_cache_free(void)
{
#if defined(HAVE_SCREENSHOTS) && defined(RETRO_ATOMIC_HAS_PTR)
   rpng_encode_free((rpng_encoder_t*)retro_atomic_exchange_ptr(&rpng_idle, NULL));
#endif
}

/* Memory encodes reserve the chunk header in the final buffer. Keep
 * the same IDAT boundaries as file encodes, bounding the last span
 * by the bytes still available in the memory stream. */
static bool rpng_start_chunk(rpng_encoder_t *e)
{
   e->chunk_fill = 0;
   e->chunk_limit = IDAT_CHUNK_SIZE;
   if (e->memory)
   {
      int64_t at = intfstream_get_ptr(e->intf_s);
      size_t left;
      if (at < 0 || (uint64_t)at >= e->capacity)
         return false;
      left = e->capacity - (size_t)at;
      if (left <= 8)
         return false;
      if (e->chunk_limit > left - 8)
         e->chunk_limit = left - 8;
      e->chunk_buf = e->memory + (size_t)at;
   }
   e->backend->set_out(e->stream, e->chunk_buf + 8, (uint32_t)e->chunk_limit);
   return true;
}

static bool rpng_flush_chunk(rpng_encoder_t *e, bool more)
{
   if (e->chunk_fill)
   {
      size_t len = e->chunk_fill + 12;
      memcpy(e->chunk_buf + 4, "IDAT", 4);
      if (e->memory)
      {
         /* A full final IDAT may leave exactly enough for IEND.
          * Check CRC space only when there is data to commit. */
         if (e->capacity - (size_t)(e->chunk_buf - e->memory) < len)
            return false;
         png_finish_chunk(e->chunk_buf, len);
         if (intfstream_seek(e->intf_s, (int64_t)len, SEEK_CUR) < 0)
            return false;
      }
      else if (!png_write_chunk(e->intf_s, e->chunk_buf, len))
         return false;
   }
   return !more || rpng_start_chunk(e);
}

rpng_encoder_t *rpng_encode_restart(rpng_encoder_t *e, const uint8_t *data,
      intfstream_t *intf_s, unsigned src_width, unsigned src_height,
      signed pitch, enum rpng_pixfmt fmt, unsigned width, unsigned height,
      const struct rpng_hdr_metadata *hdr)
{
   struct png_ihdr ihdr = {0};
   bool ret             = true;
   unsigned bpp = rpng_pixfmt_bpp(fmt);
   size_t capacity, line_len, row_stride, rows, fixed;
   uint8_t *memory;
   size_t workspace_size = 0;
   void *stream = NULL;
   bool scale = src_width != width || src_height != height;

   if (scale && (hdr || width > src_width || height > src_height
         || (fmt != RPNG_PIXFMT_BGR24 && fmt != RPNG_PIXFMT_RGB565
            && fmt != RPNG_PIXFMT_XRGB8888)))
      GOTO_END_ERROR();

   /* The deflater accepts a 32-bit byte count including the tag. */
   if (!intf_s || !data || !width || !height || width > (UINT32_MAX - 1) / bpp)
      GOTO_END_ERROR();
   memory = intfstream_writable_memory(intf_s, &capacity);
   line_len = (size_t)width * bpp;

   /* Byte permutations commute with all five filters. Borrow those
    * source rows as predictors and reorder only the winning residual.
    * Only scaling or changes of pixel size need converted rows. */
   rows = scale || fmt == RPNG_PIXFMT_RGB565 || fmt == RPNG_PIXFMT_XRGB8888
         || fmt == RPNG_PIXFMT_XBGR8888 ? (height == 1 ? 3 : 4) : 2;
   fixed = sizeof(*e) + 64 + (memory ? 0 : IDAT_CHUNK_SIZE + 12);
   if (line_len > ((size_t)-1 - fixed) / rows - 64)
      GOTO_END_ERROR();
   row_stride = ((line_len + 64) / 64) * 64;
   fixed += rows * row_stride;

   /* A successful final flush leaves the compressor idle. Discard
    * unfinished streams, whose window can still hold pending input. */
#if defined(HAVE_SCREENSHOTS) && defined(RETRO_ATOMIC_HAS_PTR)
   if (!e)
      e = (rpng_encoder_t*)retro_atomic_exchange_ptr(&rpng_idle, NULL);
#endif
   if (e && !e->complete)
   {
      rpng_encode_free(e);
      e = NULL;
   }
   if (e)
   {
      workspace_size = e->workspace_size;
      stream = e->stream;
   }
   if (workspace_size < fixed)
   {
      rpng_encoder_t *next = (rpng_encoder_t*)malloc(fixed);
      if (!next)
         GOTO_END_ERROR();
      free(e);
      e = next;
      workspace_size = fixed;
   }
   /* Rebuild all pointers, including when switching between file
    * staging and direct memory output or changing pixel format. */
   memset(e, 0, sizeof(*e));
   e->stream = stream;
   e->workspace_size = workspace_size;
   if (scale)
   {
      e->x_step = ((uint64_t)src_width << 16) / width;
      e->y_step = ((uint64_t)src_height << 16) / height;
   }
   e->filtered[0] = (uint8_t*)(e + 1) + 64;
   e->filtered[1] = e->filtered[0] + row_stride;
   if (rows > 2)
      e->rgba_line = e->filtered[1] + row_stride;
   if (rows == 4)
      e->prev_encoded = e->rgba_line + row_stride;
   if (!memory)
      e->chunk_buf = e->filtered[0] + rows * row_stride;
   e->memory   = memory;
   e->capacity = capacity;
   e->intf_s   = intf_s;
   e->data     = data;
   e->width    = width;
   e->height   = height;
   e->pitch    = pitch;
   e->fmt      = fmt;
   e->bpp      = bpp;
   e->source_bytes = fmt == RPNG_PIXFMT_RGB565 ? (size_t)width * 2
         : (fmt == RPNG_PIXFMT_XRGB8888 || fmt == RPNG_PIXFMT_XBGR8888)
         ? (size_t)width * 4 : line_len;
   e->line_len = line_len;
#ifdef RPNG_ENC_WIDE
   if (e->line_len >= 256 && height > 1)
   {
      uint64_t features = cpu_features_get();
      e->pack_avx2 = (features & RETRO_SIMD_AVX2) != 0;
      e->shuffle_bgr = (features & RETRO_SIMD_SSSE3) != 0;
      if (e->line_len >= 4096 && (features & RETRO_SIMD_AVX512))
         e->filter_bytes = 64;
      else if (features & RETRO_SIMD_AVX2)
         e->filter_bytes = 32;
   }
#endif
   e->backend  = trans_stream_get_zlib_deflate_backend();

   if (intfstream_write(intf_s, png_magic, sizeof(png_magic)) != sizeof(png_magic))
      GOTO_END_ERROR();

   ihdr.width      = width;
   ihdr.height     = height;
   /* bpp is bytes per pixel: 6 = 16-bit RGB, 4 = 8-bit RGBA, 3 = 8-bit RGB. */
   ihdr.depth      = (e->bpp == 6) ? 16 : 8;
   ihdr.color_type = (e->bpp == sizeof(uint32_t)) ? 6 : 2; /* RGBA or RGB */
   if (!png_write_ihdr_string(intf_s, &ihdr))
      GOTO_END_ERROR();

   /* HDR colour-space chunks (cICP / cLLI / mDCV) belong after IHDR and
    * before IDAT. Only written when the caller supplied metadata. */
   if (hdr)
      if (!png_write_hdr_chunks(intf_s, hdr))
         GOTO_END_ERROR();

   if (!e->stream)
      e->stream = e->backend->stream_new();

   /* Both deflate backends default to level 9, which is the wrong
    * trade for a screenshot: it is a foreground action the user waits
    * on, and on the content emulator screenshots actually contain the
    * top levels buy nothing.  Measured at 1920x1080 and 3840x2160,
    * BGR24, against libpng at its own default for scale:
    *
    *                  libpng        level 6        level 9
    *   2D pixel art    59 ms/0.23    67 ms/0.23    591 ms/0.23
    *   pixel art 4K   242 ms/0.88   272 ms/0.88   2221 ms/0.86
    *   smooth ramp    460 ms/1.00   432 ms/1.00   2649 ms/0.92
    *   3D scene       707 ms/2.82   458 ms/3.13    448 ms/3.13
    *   3D scene 4K   2929 ms/11.26 1843 ms/12.49  1830 ms/12.49
    *   menu frame      48 ms/0.01    56 ms/0.01     70 ms/0.01
    *
    * Level 9's deep chain search collapses on the repetitive content -
    * flat runs, upscaled pixel art, smooth ramps - which is most of
    * what gets captured, and returns 0-8% for 6-9x the time.  Where it
    * does earn its keep, on noisy 3D output, level 6 matches it
    * exactly.  Worst case here is 80 KB against 2.2 seconds.
    *
    * 6 is also zlib's and libpng's own default, so a screenshot is no
    * longer larger or slower than what every other PNG writer emits. */
   if (e->stream)
      e->backend->define(e->stream, "level", 6);

   /* The filtered match strategy is deliberately not requested here.
    * It does close the size gap against libpng on noisy 3D output -
    * 3.13 MB down to 2.82 MB at 1080p, matching libpng exactly - but at
    * level 6 it costs 390 ms to 647 ms for it, because Z_FILTERED
    * discards matches of five bytes or fewer *after* the level-6 match
    * finder has walked a 128-deep hash chain to find them.  The search
    * is thrown away, not skipped.
    *
    * That cost is not inherent.  Level 4, whose chain is 16 deep,
    * reaches the same 2.81 MB in 447 ms - within noise of the 436 ms
    * the default strategy takes at level 6.  But level 4 gives up 18%
    * on smooth content (1.00 MB to 1.18 MB on a gradient), so the two
    * settings have to be chosen together and there is no cell that wins
    * on both axes for every shape:
    *
    *                     3D scene      gradient    pixel art   menu
    *   6 + default       436 ms/3.13   456 ms/1.00  52 ms/0.23  38 ms/0.01
    *   6 + filtered      721 ms/2.82   466 ms/1.00  51 ms/0.23  48 ms/0.01
    *   5 + filtered      659 ms/2.82   231 ms/1.09  46 ms/0.23  38 ms/0.01
    *   4 + filtered      447 ms/2.81   150 ms/1.18  45 ms/0.23  37 ms/0.01
    *   libpng default    812 ms/2.82   511 ms/1.00  87 ms/0.23  72 ms/0.01
    *
    * The only shape arguing for the higher level is the gradient, and
    * that test image is a pure mathematical ramp - the least like a real
    * screenshot of the set, since real fades carry dithering that puts
    * them nearer the 3D row.  Deciding a size-for-time trade on it is
    * not sound.  Default strategy is the state that gives nothing away:
    * fastest everywhere, and still ahead of libpng on time for every
    * shape, at the cost of 11% on noisy 3D output.
    *
    * Both backends implement the strategy property, so turning it on -
    * with a level chosen alongside it, against real captures rather than
    * synthetic ones - is a one-line change whenever that measurement
    * exists. */
   if (!e->stream)
      GOTO_END_ERROR();

   if (!rpng_start_chunk(e))
      GOTO_END_ERROR();

end:
   if (!ret)
   {
      rpng_encode_free(e);
      return NULL;
   }
   return e;
}

rpng_encoder_t *rpng_encode_begin(const uint8_t *data,
      intfstream_t *intf_s, unsigned width, unsigned height, signed pitch,
      enum rpng_pixfmt fmt, const struct rpng_hdr_metadata *hdr)
{
   return rpng_encode_restart(NULL, data, intf_s, width, height,
         pitch, fmt, width, height, hdr);
}

rpng_encoder_t *rpng_encode_begin_thumbnail(const uint8_t *data,
      intfstream_t *intf_s, unsigned src_width, unsigned src_height,
      signed pitch, enum rpng_pixfmt fmt, unsigned width, unsigned height)
{
   if (fmt != RPNG_PIXFMT_BGR24 && fmt != RPNG_PIXFMT_RGB565
         && fmt != RPNG_PIXFMT_XRGB8888)
      return NULL;
   return rpng_encode_restart(NULL, data, intf_s, src_width, src_height,
         pitch, fmt, width, height, NULL);
}

/* Match the screenshot point scaler's pixel centres. The PNG filters
 * need only the current and previous RGB rows, even across yields. */
static void rpng_thumbnail_row(rpng_encoder_t *e)
{
   uint64_t pos = e->x_step >> 1;
   uint64_t y = (e->y_step >> 1) + e->row * e->y_step;
   const uint8_t *src = e->data + (ptrdiff_t)(y >> 16) * e->pitch;
   uint8_t *dst = e->rgba_line;
   unsigned x;

   for (x = 0; x < e->width; x++, pos += e->x_step, dst += 3)
   {
      size_t col = (size_t)(pos >> 16);
      if (e->fmt == RPNG_PIXFMT_BGR24)
      {
         dst[0] = src[3 * col + 2];
         dst[1] = src[3 * col + 1];
         dst[2] = src[3 * col];
      }
      else
      {
         uint32_t rgb;
         if (e->fmt == RPNG_PIXFMT_RGB565)
         {
            uint16_t pixel;
            memcpy(&pixel, src + 2 * col, sizeof(pixel));
            rgb = pixconv_rgb565_to_xrgb8888(pixel);
         }
         else
            memcpy(&rgb, src + 4 * col, sizeof(rgb));
         dst[0] = (uint8_t)(rgb >> 16);
         dst[1] = (uint8_t)(rgb >> 8);
         dst[2] = (uint8_t)rgb;
      }
   }
}

/* Consume one borrowed span before returning. Full IDAT chunks can
 * split a span, including exactly at the end of its last byte. */
static bool rpng_feed(rpng_encoder_t *e, const uint8_t *src, uint32_t len)
{
   uint32_t rd, wn;
   enum trans_stream_error err = TRANS_STREAM_ERROR_NONE;
   e->backend->set_in(e->stream, src, len);
   for (;;)
   {
      bool ok = e->backend->trans(e->stream, false, &rd, &wn, &err);
      e->chunk_fill += wn;

      if (!ok && err != TRANS_STREAM_ERROR_BUFFER_FULL)
         return false;
      /* A successful call can also consume the last output byte. */
      if ((!ok || e->chunk_fill == e->chunk_limit) && !rpng_flush_chunk(e, true))
         return false;
      if (ok)
         break;
   }
   return true;
}

/* One row: convert, filter, feed deflate, flushing full chunks. */
static bool rpng_encode_row(rpng_encoder_t *e)
{
   uint8_t filter;
   unsigned score;
   unsigned min_sad;
   uint8_t *chosen_filtered;
   rpng_scores_t scores;
   bool fused = false;
   unsigned slot = 0;
   const uint8_t *line = e->rgba_line;
   const uint8_t *prev = e->row ? e->prev_encoded : NULL;
   bool ret                    = true;
   unsigned width              = e->width;
   unsigned bpp                = e->bpp;
   size_t line_len             = e->line_len;
   const uint8_t *data         = e->data;

   /* Compare only active source bytes before conversion. The existing
    * predictor stays valid across the entire run. */
   bool repeated = e->row && !e->x_step && line_len <= UINT_MAX / 128
         && !memcmp(data, data - e->pitch, e->source_bytes);

   if (repeated)
      line = e->rgba_line ? prev : data;
   else if (e->x_step)
      rpng_thumbnail_row(e);
   else switch (e->fmt)
   {
      case RPNG_PIXFMT_ARGB32:
      case RPNG_PIXFMT_BGR24:
      case RPNG_PIXFMT_RGB48:
      case RPNG_PIXFMT_RGBA32:
      default:
         line = data;
         if (e->row)
            prev = data - e->pitch;
         break;
      case RPNG_PIXFMT_XRGB8888:
      case RPNG_PIXFMT_XBGR8888:
#ifdef RPNG_ENC_WIDE
         if (e->pack_avx2)
         {
            rpng_pack_8888_avx2(e->rgba_line, data, width,
                  e->fmt == RPNG_PIXFMT_XBGR8888);
            break;
         }
#endif
         if (e->fmt == RPNG_PIXFMT_XBGR8888)
            copy_xbgr8888_line(e->rgba_line, (const uint32_t*)(const void*)data, width);
         else
            copy_xrgb8888_line(e->rgba_line, (const uint32_t*)(const void*)data, width);
         break;
      case RPNG_PIXFMT_RGB565:
#ifdef RPNG_ENC_WIDE
         if (e->pack_avx2)
            rpng_pack_565_avx2(e->rgba_line, data, width);
         else
#endif
            copy_rgb565_line(e->rgba_line, (const uint16_t*)(const void*)data, width);
         break;
   }

   /* Identical rows have zero Up residuals. Only an all-zero row
    * can tie with None or Sub. Keep the original feed boundaries
    * for None, and avoid using this shortcut if scores can wrap. */
   if (repeated || (e->x_step && prev && line_len <= UINT_MAX / 128
         && !memcmp(line, prev, line_len)))
   {
      filter = e->previous_zero ? 0 : 2;
      chosen_filtered = filter ? e->filtered[0] : NULL;
      if (chosen_filtered && !e->zero_residual)
      {
         memset(chosen_filtered, 0, line_len);
         e->zero_residual = true;
      }
      goto feed_row;
   }

   e->zero_residual = false;
   /* Keep Sub and Up in separate slots until their scores are known.
    * Strict comparisons preserve PNG filter order on ties. */
   filter = 0;
#ifdef RPNG_ENC_WIDE
   if (prev && e->filter_bytes)
   {
      size_t end = bpp + ((line_len - bpp) & ~(size_t)(e->filter_bytes - 1));
      if (e->filter_bytes == 64)
         rpng_score_avx512(&scores, e->filtered[0], e->filtered[1],
               line, prev, end, bpp);
      else
         rpng_score_avx2(&scores, e->filtered[0], e->filtered[1],
               line, prev, end, bpp);
      rpng_score_pixels(&scores, e->filtered[0], e->filtered[1],
            line, prev, 0, bpp, bpp);
      rpng_score_pixels(&scores, e->filtered[0], e->filtered[1],
            line, prev, end, line_len, bpp);
      fused = true;
   }
   else
#endif
   {
      scores.sub  = filter_sub(e->filtered[0], line, width, bpp, &scores.none);
      /* On row zero Up ties None and Paeth ties Sub. */
      scores.up   = prev ? filter_up(e->filtered[1], line, prev, width, bpp)
                         : scores.none;
   }
   e->previous_zero = scores.none == 0;
   min_sad = scores.none;
   chosen_filtered = NULL;
   if (scores.sub < min_sad)
   {
      min_sad = scores.sub;
      filter = 1;
      chosen_filtered = e->filtered[0];
      slot = 1;
   }
   if (scores.up < min_sad)
   {
      min_sad = scores.up;
      filter = 2;
      chosen_filtered = e->filtered[1];
      slot = 0;
   }
   if (min_sad)
   {
      if (!fused)
         scores.avg = filter_avg(e->filtered[slot], line, prev, width, bpp);
      if (scores.avg < min_sad)
      {
         min_sad = scores.avg;
         filter = 3;
         chosen_filtered = e->filtered[slot];
         slot ^= 1;
      }
   }
   if (prev && min_sad)
   {
      score = filter_paeth(e->filtered[slot], line, prev, width, bpp,
            e->filter_bytes, min_sad);
      if (score < min_sad)
      {
         filter = 4;
         chosen_filtered = e->filtered[slot];
      }
   }
   if (fused && filter == 3)
      filter_avg(chosen_filtered, line, prev, width, bpp);
   /* The other filter slot is dead. Use it for the wire byte order,
    * retaining the original deflate feed boundaries. Repeated rows
    * jump past this since zero residuals need no permutation. */
   if (!e->rgba_line && e->fmt != RPNG_PIXFMT_RGBA32
#ifdef MSB_FIRST
         && e->fmt != RPNG_PIXFMT_RGB48
#endif
      )
   {
      uint8_t *dst = e->filtered[chosen_filtered == e->filtered[0]];
      const uint8_t *src = chosen_filtered ? chosen_filtered : line;
      if (e->fmt == RPNG_PIXFMT_ARGB32)
         copy_argb_line(dst, src, width);
#ifndef MSB_FIRST
      else if (e->fmt == RPNG_PIXFMT_RGB48)
         copy_rgb48_line(dst, src, width);
#endif
      else
      {
#ifdef RPNG_ENC_WIDE
         if (e->shuffle_bgr)
            rpng_bgr24_ssse3(dst, src, line_len);
         else
#endif
            copy_bgr24_line(dst, src, width);
      }
      if (chosen_filtered)
         chosen_filtered = dst;
      else
         line = dst;
   }
feed_row:
   if (chosen_filtered)
   {
      chosen_filtered[-1] = filter;
      if (!rpng_feed(e, chosen_filtered - 1, (uint32_t)(line_len + 1)))
         GOTO_END_ERROR();
   }
   else
   {
      /* None: keep identical input boundaries for borrowed RGBA and
       * converted rows. The deflater can choose different matches
       * when the same bytes arrive in different spans. */
      if (!rpng_feed(e, &filter, 1) || !rpng_feed(e, line, (uint32_t)line_len))
         GOTO_END_ERROR();
   }

   /* This row becomes the next row's predictor.  Swapping the two
    * buffers replaces a second full-row copy; both were allocated
    * the same way, so either can serve as either. */
   if (e->rgba_line && !repeated)
   {
      uint8_t *tmp    = e->prev_encoded;
      e->prev_encoded = e->rgba_line;
      e->rgba_line    = tmp;
   }
   if (++e->row < e->height && !e->x_step)
      e->data += e->pitch;

end:
   return ret;
}

/* All rows consumed.  Drain deflate with Z_FINISH, emitting IDATs
 * on BUFFER_FULL, final partial on NONE (Z_STREAM_END); then IEND. */
static bool rpng_encode_finish(rpng_encoder_t *e)
{
   bool ret                    = true;
   enum trans_stream_error err = TRANS_STREAM_ERROR_NONE;

   e->backend->set_in(e->stream, NULL, 0);
   for (;;)
   {
      uint32_t rd = 0, wn = 0;
      bool ok = e->backend->trans(e->stream, true, &rd, &wn, &err);
      e->chunk_fill += wn;

      if (!ok && err != TRANS_STREAM_ERROR_BUFFER_FULL)
         GOTO_END_ERROR();
      if (ok && err != TRANS_STREAM_ERROR_AGAIN)
      {
         if (!rpng_flush_chunk(e, false))
            GOTO_END_ERROR();
         break;
      }
      if (!rpng_flush_chunk(e, true))
         GOTO_END_ERROR();
   }

   if (!png_write_iend_string(e->intf_s))
      GOTO_END_ERROR();

end:
   return ret;
}

int rpng_encode_step(rpng_encoder_t *e,
      bool (*within)(void *userdata), void *userdata)
{
   unsigned done = 0;
   if (!e)
      return -1;
   /* Asked before every row; the first row of a step runs whatever the
    * answer, so a step always gets somewhere. */
   while (e->row < e->height)
   {
      if (within && !within(userdata) && done)
         return 0;
      if (!rpng_encode_row(e))
         return -1;
      done++;
   }
   e->complete = rpng_encode_finish(e);
   return e->complete ? 1 : -1;
}

bool rpng_save_image_stream_fmt(const uint8_t *data,
      intfstream_t* intf_s, unsigned width, unsigned height, signed pitch,
      enum rpng_pixfmt fmt, const struct rpng_hdr_metadata *hdr)
{
   int r;
   rpng_encoder_t *e = rpng_encode_begin(data, intf_s,
         width, height, pitch, fmt, hdr);
   if (!e)
      return false;
   r = rpng_encode_step(e, NULL, NULL);
   rpng_encode_recycle(e);
   return r == 1;
}

/* Bytes-per-pixel entry point kept for callers outside this file, which
 * predate the format enum.  bpp is unambiguous for every format it could
 * already express; RGBA32 is reachable only through the fmt worker or
 * rpng_save_image_rgba(). */
bool rpng_save_image_stream(const uint8_t *data, intfstream_t* intf_s,
      unsigned width, unsigned height, signed pitch, unsigned bpp,
      const struct rpng_hdr_metadata *hdr)
{
   enum rpng_pixfmt fmt;

   switch (bpp)
   {
      case 4:
         fmt = RPNG_PIXFMT_ARGB32;
         break;
      case 6:
         fmt = RPNG_PIXFMT_RGB48;
         break;
      case 3:
         fmt = RPNG_PIXFMT_BGR24;
         break;
      default:
         return false;
   }

   return rpng_save_image_stream_fmt(data, intf_s, width, height,
         pitch, fmt, hdr);
}

/* The path-based convenience wrappers (rpng_save_image_argb / bgr24 /
 * rgba / rgb48_hdr) live in file/rpng_file.c: this TU is a pure encoder and
 * never opens a path.  Memory-backed intfstreams (used by the *_string
 * entry points below) are the only streams it creates itself. */


static uint8_t *rpng_encode_memory(const uint8_t *data,
      unsigned width, unsigned height, signed pitch, enum rpng_pixfmt fmt,
      const struct rpng_hdr_metadata *hdr, uint64_t *bytes,
      size_t prefix, size_t *allocated)
{
   size_t bpp = rpng_pixfmt_bpp(fmt);
   size_t raw, capacity;
   /* cICP, cLLI and mDCV take up to 72 bytes. */
   size_t overhead = PNG_ROUGH_HEADER + (hdr ? 72 : 0);
   uint8_t *buf, *trimmed;
   intfstream_t *stream;
   rpng_encoder_t *e;
   int64_t written = 0;
   if (allocated)
      *allocated = 0;
   if (!bytes)
      return NULL;
   *bytes = 0;
   if (!data || !width || !height || width > ((size_t)-1 / height - 1) / bpp)
      return NULL;
   raw = ((size_t)width * bpp + 1) * height;
   if (raw > (size_t)-1 - raw / 10 - overhead)
      return NULL;
   capacity = raw + raw / 10 + overhead;
   if (prefix > (size_t)-1 - capacity
         || !(buf = (uint8_t*)malloc(prefix + capacity)))
      return NULL;
   stream = intfstream_open_memory(buf + prefix, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, capacity);
   if (stream)
   {
      e = rpng_encode_begin(data, stream, width, height, pitch, fmt, hdr);
      if (e && rpng_encode_step(e, NULL, NULL) == 1)
         written = intfstream_get_ptr(stream);
      rpng_encode_recycle(e);
      intfstream_close(stream);
      free(stream);
   }
   if (written <= 0)
   {
      free(buf);
      return NULL;
   }
   *bytes = (uint64_t)written;
   if (allocated)
   {
      *allocated = prefix + capacity;
      return buf;
   }
   /* Avoid a potentially moving shrink for less than a cache line. */
   if (capacity - (size_t)written < 64)
      return buf;
   trimmed = (uint8_t*)realloc(buf, (size_t)written);
   return trimmed ? trimmed : buf;
}

uint8_t* rpng_save_image_bgr24_hdr_string(const uint8_t *data,
      unsigned width, unsigned height, signed pitch,
      const struct rpng_hdr_metadata *hdr, uint64_t* bytes)
{
   return rpng_encode_memory(data, width, height, pitch,
         RPNG_PIXFMT_BGR24, hdr, bytes, 0, NULL);
}

uint8_t* rpng_save_image_xrgb_string(const uint32_t *pixels, unsigned width,
      unsigned height, bool xbgr, uint64_t *bytes)
{
   return rpng_encode_memory((const uint8_t*)pixels, width, height, width * 4,
         xbgr ? RPNG_PIXFMT_XBGR8888 : RPNG_PIXFMT_XRGB8888, NULL, bytes, 0, NULL);
}

uint8_t* rpng_save_image_bgr24_prefixed(const uint8_t *data,
      unsigned width, unsigned height, signed pitch, size_t prefix,
      uint64_t *bytes, size_t *allocated)
{
   if (!allocated)
      return NULL;
   return rpng_encode_memory(data, width, height, pitch,
         RPNG_PIXFMT_BGR24, NULL, bytes, prefix, allocated);
}

uint8_t* rpng_save_image_bgr24_string(const uint8_t *data,
      unsigned width, unsigned height, signed pitch, uint64_t* bytes)
{
   return rpng_save_image_bgr24_hdr_string(data, width, height, pitch,
         NULL, bytes);
}

uint8_t* rpng_save_image_rgb48_hdr_string(const uint16_t *data,
      unsigned width, unsigned height, signed pitch,
      const struct rpng_hdr_metadata *hdr, uint64_t* bytes)
{
   return rpng_encode_memory((const uint8_t*)data, width, height, pitch,
         RPNG_PIXFMT_RGB48, hdr, bytes, 0, NULL);
}
