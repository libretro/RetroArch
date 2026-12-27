/* Copyright  (C) 2010-2024 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (encoding_deflate.c).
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


#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>
#include <compat/intrinsics.h>
/* Byte-order source of truth for the word-compare first-difference logic
 * in rd_longest_match().  Do NOT sniff platform macros locally: newlib
 * and bionic define _BIG_ENDIAN as a byte-order *constant* on every
 * target, so testing defined(_BIG_ENDIAN) misfires on little-endian
 * platforms (and a bare MSB_FIRST define leaks into every later file in
 * single-TU griffin builds, tripping the LSB_FIRST/MSB_FIRST
 * consistency check in retro_endianness.h). */
#include <retro_endianness.h>
#include <encodings/crc32.h>
#include <encodings/deflate.h>

/* ---------------- adler32 (RFC 1950), shared by both halves --------------
 *
 * Both the inflate and the deflate side of this file need adler32 over a
 * byte range, so the kernel lives here rather than being written twice.
 *
 * The textbook loop is
 *
 *    for each byte:  a += *buf++;  b += a;
 *
 * whose b += a carries a serial dependency across every single byte.  Over
 * a block of N bytes the same result is
 *
 *    a' = a + SUM(x[j])
 *    b' = b + N*a + SUM((N-j)*x[j])
 *
 * two independent reductions with constant weights, which is the form that
 * vectorises.  Accumulating across blocks rather than per block keeps even
 * the N*a term out of the loop: with vs1 the running SUM of bytes, vps the
 * running SUM of vs1 sampled before each block, and vs2 the running SUM of
 * the per-block weighted sums, after K blocks of 16
 *
 *    a' = a + SUM(vs1)
 *    b' = b + 16*K*a + 16*SUM(vps) + SUM(vs2)
 *
 * so the loop body is three vector adds and no cross-iteration scalar work
 * at all.
 *
 * This is written by hand rather than left to the auto-vectoriser, which
 * cannot be relied on for it: GCC takes the shape in one of the two
 * adler32 sites in this file and declines the byte-identical other one
 * ("loop nest containing two or more consecutive inner loops cannot be
 * vectorized"), and clang declines both at -O2 and -O3.  Doing it
 * explicitly also buys what the vectoriser will not reach for - psadbw
 * for the unweighted sum, where the generic form pays an unpack and a
 * pmaddwd instead.
 *
 * RD_ADLER_NMAX is the classic 5552 - the largest run for which b cannot
 * overflow 32 bits - and every intermediate above stays inside it too.
 * Worst case is 5552 bytes of 0xff seeded at the largest legal adler
 * (a = b = 65520), which is 347 blocks of 16:
 *
 *    16*SUM(vps)  0xE994_8100   (the binding term)
 *    16*K*a         363767040
 *    SUM(vs2)        12033960
 *    b                  65520
 *    -------------------------
 *    total        0xFFFB_C598   of 0xFFFF_FFFF, 277095 to spare
 *
 * so do not raise NMAX.  ktest covers exactly this input. */

#define RD_ADLER_MODULUS 65521u
#define RD_ADLER_NMAX    5552u   /* 347 blocks of 16 */

#if defined(__SSE2__) || (defined(_MSC_VER) && (defined(_M_X64) \
   || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)))
#include <emmintrin.h>
#define RD_MATCH_SSE2 1
#define RD_ADLER_SIMD 1

static INLINE uint32_t rd_adler_hsum(__m128i v)
{
   v = _mm_add_epi32(v, _mm_shuffle_epi32(v, _MM_SHUFFLE(1, 0, 3, 2)));
   v = _mm_add_epi32(v, _mm_shuffle_epi32(v, _MM_SHUFFLE(2, 3, 0, 1)));
   return (uint32_t)_mm_cvtsi128_si32(v);
}

/* Consume `blocks` whole 16-byte blocks. */
static void rd_adler_blocks(uint32_t *pa, uint32_t *pb,
      const uint8_t *buf, size_t blocks)
{
   const __m128i zero = _mm_setzero_si128();
   const __m128i wlo  = _mm_setr_epi16(16, 15, 14, 13, 12, 11, 10, 9);
   const __m128i whi  = _mm_setr_epi16( 8,  7,  6,  5,  4,  3,  2, 1);
   __m128i vs1        = zero;
   __m128i vps        = zero;
   __m128i vs2        = zero;
   uint32_t a         = *pa;
   uint32_t b         = *pb;
   size_t n           = blocks;

   while (n--)
   {
      __m128i v = _mm_loadu_si128((const __m128i*)buf);
      /* sampled before the update, so vps ends up holding
       * SUM over blocks i of (SUM of bytes in blocks < i) */
      vps = _mm_add_epi32(vps, vs1);
      /* psadbw: two 64-bit sums of 8 bytes each, no unpack needed */
      vs1 = _mm_add_epi32(vs1, _mm_sad_epu8(v, zero));
      vs2 = _mm_add_epi32(vs2,
            _mm_add_epi32(
               _mm_madd_epi16(_mm_unpacklo_epi8(v, zero), wlo),
               _mm_madd_epi16(_mm_unpackhi_epi8(v, zero), whi)));
      buf += 16;
   }

   *pb = b + (uint32_t)(blocks << 4) * a
           + (rd_adler_hsum(vps) << 4)
           +  rd_adler_hsum(vs2);
   *pa = a + rd_adler_hsum(vs1);
}

/* Wider blocks, chosen at runtime: AVX2's 32 octets and AVX-512's 64, the
 * weighted sum by pmaddubsw - each pair of octets times weights of 64 at
 * most is under 32767 - and pmaddwd. The sums that make b only part it
 * up differently, so NMAX holds as it is. AVX-512 on x86-64 only, as the
 * other AVX-512 paths are; clang for PlayStation and clang-cl declare
 * the intrinsics only where the whole build has them. */
#  if defined(__clang__) && (defined(__SCE__) || defined(_MSC_VER))
#    if defined(__AVX2__)
#      define RD_ADLER_AVX2 1
#    endif
#    if defined(__AVX512BW__) && (defined(__x86_64__) || defined(_M_X64))
#      define RD_ADLER_AVX512 1
#    endif
#    define RD_TARGET(t)
#  elif defined(_MSC_VER)
#    if _MSC_VER >= 1700
#      define RD_ADLER_AVX2 1
#    endif
#    if _MSC_VER >= 1911 && defined(_M_X64)
#      define RD_ADLER_AVX512 1
#    endif
#    define RD_TARGET(t)
#  elif (defined(__clang__) && __clang_major__ >= 4) \
     || (!defined(__clang__) && defined(__GNUC__) && __GNUC__ >= 5)
#    define RD_ADLER_AVX2 1
#    if defined(__x86_64__)
#      define RD_ADLER_AVX512 1
#    endif
#    define RD_TARGET(t) __attribute__((target(t)))
#  endif

#  if defined(RD_ADLER_AVX2)
#  include <immintrin.h>
#  include <features/features_cpu.h>

RD_TARGET("avx2")
static void rd_adler_blocks32(uint32_t *pa, uint32_t *pb,
      const uint8_t *buf, size_t blocks)
{
   const __m256i zero = _mm256_setzero_si256();
   const __m256i w    = _mm256_setr_epi8(32, 31, 30, 29, 28, 27, 26, 25,
         24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9,
         8, 7, 6, 5, 4, 3, 2, 1);
   const __m256i ones = _mm256_set1_epi16(1);
   __m256i vs1        = zero;
   __m256i vps        = zero;
   __m256i vs2        = zero;
   uint32_t a         = *pa;
   uint32_t b         = *pb;
   size_t n           = blocks;

   while (n--)
   {
      __m256i v = _mm256_loadu_si256((const __m256i*)buf);
      vps = _mm256_add_epi32(vps, vs1);
      vs1 = _mm256_add_epi32(vs1, _mm256_sad_epu8(v, zero));
      vs2 = _mm256_add_epi32(vs2,
            _mm256_madd_epi16(_mm256_maddubs_epi16(v, w), ones));
      buf += 32;
   }

   *pb = b + (uint32_t)(blocks << 5) * a
           + (rd_adler_hsum(_mm_add_epi32(_mm256_castsi256_si128(vps),
                 _mm256_extracti128_si256(vps, 1))) << 5)
           +  rd_adler_hsum(_mm_add_epi32(_mm256_castsi256_si128(vs2),
                 _mm256_extracti128_si256(vs2, 1)));
   *pa = a + rd_adler_hsum(_mm_add_epi32(_mm256_castsi256_si128(vs1),
                 _mm256_extracti128_si256(vs1, 1)));
}

#  if defined(RD_ADLER_AVX512)
RD_TARGET("avx512f,avx512bw")
static void rd_adler_blocks64(uint32_t *pa, uint32_t *pb,
      const uint8_t *buf, size_t blocks)
{
   const __m512i zero = _mm512_setzero_si512();
   const __m512i w    = _mm512_set_epi8(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
         12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27,
         28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43,
         44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59,
         60, 61, 62, 63, 64);
   const __m512i ones = _mm512_set1_epi16(1);
   __m512i vs1        = zero;
   __m512i vps        = zero;
   __m512i vs2        = zero;
   uint32_t a         = *pa;
   uint32_t b         = *pb;
   size_t n           = blocks;

   while (n--)
   {
      __m512i v = _mm512_loadu_si512((const void*)buf);
      vps = _mm512_add_epi32(vps, vs1);
      vs1 = _mm512_add_epi32(vs1, _mm512_sad_epu8(v, zero));
      vs2 = _mm512_add_epi32(vs2,
            _mm512_madd_epi16(_mm512_maddubs_epi16(v, w), ones));
      buf += 64;
   }

   *pb = b + (uint32_t)(blocks << 6) * a
           + ((uint32_t)_mm512_reduce_add_epi32(vps) << 6)
           +  (uint32_t)_mm512_reduce_add_epi32(vs2);
   *pa = a + (uint32_t)_mm512_reduce_add_epi32(vs1);
}
#  endif

/* The widest blocks this CPU and its OS take: 64, 32 or 16 */
static unsigned rd_adler_widest(void)
{
   uint64_t simd = cpu_features_get();
#    if defined(RD_ADLER_AVX512)
   if (simd & RETRO_SIMD_AVX512)
      return 64;
#    endif
   return (simd & RETRO_SIMD_AVX2) ? 32 : 16;
}
#  endif

#elif defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(HAVE_NEON)
#include <arm_neon.h>
#define RD_ADLER_SIMD 1

static INLINE uint32_t rd_adler_hsum(uint32x4_t v)
{
   uint32x2_t s = vadd_u32(vget_low_u32(v), vget_high_u32(v));
   s            = vpadd_u32(s, s);
   return vget_lane_u32(s, 0);
}

static void rd_adler_blocks(uint32_t *pa, uint32_t *pb,
      const uint8_t *buf, size_t blocks)
{
   static const uint8_t w[16] = {
      16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1
   };
   const uint8x16_t vw = vld1q_u8(w);
   uint32x4_t vs1      = vdupq_n_u32(0);
   uint32x4_t vps      = vdupq_n_u32(0);
   uint32x4_t vs2      = vdupq_n_u32(0);
   uint32_t a          = *pa;
   uint32_t b          = *pb;
   size_t n            = blocks;

   while (n--)
   {
      uint8x16_t v = vld1q_u8(buf);
      uint16x8_t p;
      vps = vaddq_u32(vps, vs1);
      vs1 = vpadalq_u16(vs1, vpaddlq_u8(v));
      /* lane j holds w[j]*x[j] + w[j+8]*x[j+8] <= 6120, so the u16
       * product vector cannot overflow before it is widened */
      p   = vmull_u8(vget_low_u8(v),  vget_low_u8(vw));
      p   = vmlal_u8(p, vget_high_u8(v), vget_high_u8(vw));
      vs2 = vpadalq_u16(vs2, p);
      buf += 16;
   }

   *pb = b + (uint32_t)(blocks << 4) * a
           + (rd_adler_hsum(vps) << 4)
           +  rd_adler_hsum(vs2);
   *pa = a + rd_adler_hsum(vs1);
}

#else   /* no SIMD: same decomposition, 32 bytes at a time.
         *
         * In its own function rather than inline in rd_adler_run: inline,
         * the group loop and the byte tail read as two consecutive inner
         * loops, a nest GCC's vectoriser refuses outright, so it would be
         * emitted scalar on targets whose intrinsics are simply not
         * covered above.  Correct either way. */
#define RD_ADLER_BLOCK 32

static void rd_adler_blocks(uint32_t *pa, uint32_t *pb,
      const uint8_t *buf, size_t blocks)
{
   uint32_t a = *pa;
   uint32_t b = *pb;
   while (blocks--)
   {
      uint32_t sum  = 0;
      uint32_t wsum = 0;
      unsigned j;
      for (j = 0; j < 32; j++)
      {
         sum  += buf[j];
         wsum += (uint32_t)(32 - j) * buf[j];
      }
      b   += 32 * a + wsum;
      a   += sum;
      buf += 32;
   }
   *pa = a;
   *pb = b;
}
#endif

#ifndef RD_ADLER_BLOCK
#define RD_ADLER_BLOCK 16
#endif

/* Fold up to RD_ADLER_NMAX bytes into (a, b) with no reduction inside:
 * the widest blocks first, then 16 at a time, then a byte at a time. */
static void rd_adler_run(uint32_t *pa, uint32_t *pb,
      const uint8_t *buf, size_t n, unsigned wide)
{
   uint32_t a = *pa;
   uint32_t b = *pb;
#if defined(RD_ADLER_AVX2)
   if (wide > 16 && n >= wide)
   {
      size_t blocks = n / wide;
#  if defined(RD_ADLER_AVX512)
      if (wide == 64)
         rd_adler_blocks64(&a, &b, buf, blocks);
      else
#  endif
         rd_adler_blocks32(&a, &b, buf, blocks);
      buf += blocks * wide;
      n   -= blocks * wide;
   }
#else
   (void)wide;
#endif
   if (n >= RD_ADLER_BLOCK)
   {
      size_t blocks = n / RD_ADLER_BLOCK;
      size_t got    = blocks * RD_ADLER_BLOCK;
      rd_adler_blocks(&a, &b, buf, blocks);
      buf += got;
      n   -= got;
   }
   while (n--)
   {
      a += *buf++;
      b += a;
   }
   *pa = a;
   *pb = b;
}

static uint32_t rd_adler32_on(uint32_t adler, const uint8_t *buf,
      size_t len, unsigned wide)
{
   uint32_t a = adler & 0xffff;
   uint32_t b = (adler >> 16) & 0xffff;
   while (len)
   {
      size_t n = len > RD_ADLER_NMAX ? RD_ADLER_NMAX : len;
      len -= n;
      rd_adler_run(&a, &b, buf, n, wide);
      buf += n;
      a %= RD_ADLER_MODULUS;
      b %= RD_ADLER_MODULUS;
   }
   return (b << 16) | a;
}

static uint32_t rd_adler32_update(uint32_t adler,
      const uint8_t *buf, size_t len)
{
#if defined(RD_ADLER_AVX2)
   /* below two of the wide blocks the 16-octet ones do as well */
   if (len >= 128)
      return rd_adler32_on(adler, buf, len, rd_adler_widest());
#endif
   return rd_adler32_on(adler, buf, len, 16);
}

uint32_t encoding_adler32(uint32_t adler, const uint8_t *buf, size_t len)
{
   return rd_adler32_update(adler, buf, len);
}

/* Test entry point for tools/encodings/adler32_test.c: the kernel above is
 * static, and driving it only through rinflate/rdeflate would exercise
 * whatever lengths and alignments a stream happens to produce rather than
 * the ones that matter (block boundaries, the NMAX bound, the worst-case
 * seed).  Not declared in any header - the tool declares it itself. */
uint32_t rd_probe_adler32(uint32_t adler, const uint8_t *buf, size_t len)
{
   return rd_adler32_update(adler, buf, len);
}

/* The widest blocks this CPU takes, and the same as rd_probe_adler32()
 * through blocks of @wide octets, 16, 32 or 64, no wider than that */
unsigned rd_probe_adler32_widest(void)
{
#if defined(RD_ADLER_AVX2)
   return rd_adler_widest();
#else
   return 16;
#endif
}

uint32_t rd_probe_adler32_on(uint32_t adler, const uint8_t *buf, size_t len,
      unsigned wide)
{
   return rd_adler32_on(adler, buf, len, wide);
}

/* ===================== inflate (RFC 1951 / RFC 1950) ===================== */
/* Clean-room RFC 1951 (DEFLATE) / RFC 1950 (zlib) inflate.
 * Non-blocking, resumable: suspends when input is exhausted or output is
 * full and resumes on the next call, in the style of image_transfer. */

/* Container selection, following zlib's window_bits convention:
 *   < 0        raw deflate, no header or checksum
 *   0 .. 15    zlib wrapper (2-byte header + adler32)
 *   16 .. 31   gzip wrapper (RFC 1952 header + crc32/isize)
 *   32 .. 47   auto-detect zlib or gzip from the first byte
 * The last two are what callers porting from zlib pass as 31 and 47. */
enum
{
   RINF_WRAP_RAW = 0,
   RINF_WRAP_ZLIB,
   RINF_WRAP_GZIP,
   RINF_WRAP_AUTO
};

static int rinf_wrap_from_bits(int window_bits)
{
   if (window_bits < 0)   return RINF_WRAP_RAW;
   if (window_bits <= 15) return RINF_WRAP_ZLIB;
   if (window_bits <= 31) return RINF_WRAP_GZIP;
   return RINF_WRAP_AUTO;
}

/* Decoder state-machine phases. */
enum rinf_phase
{
   RINF_HDR_SNIFF = -1, /* auto-detect: peek one byte, pick zlib or gzip   */
   RINF_ZHEADER = 0, /* consume 2-byte zlib header (wrapped mode)          */
   RINF_GZHEADER,    /* consume the 10-byte gzip fixed header              */
   RINF_GZ_EXTRA,    /* FEXTRA: XLEN then that many bytes                  */
   RINF_GZ_NAME,     /* FNAME: NUL-terminated                              */
   RINF_GZ_COMMENT,  /* FCOMMENT: NUL-terminated                           */
   RINF_GZ_HCRC,     /* FHCRC: 2 bytes over the header, skipped            */
   RINF_GZCRC,       /* consume/verify crc32 + isize trailer               */
   RINF_BLOCK_HDR,   /* read BFINAL + BTYPE                                */
   RINF_STORED_LEN,  /* stored block: read LEN/NLEN                        */
   RINF_STORED_DATA, /* stored block: copy literal bytes                  */
   RINF_DYN_TABLE,   /* dynamic block: read/build the huffman tables      */
   RINF_BLOCK_DATA,  /* huffman block: decode symbols                     */
   RINF_ADLER,       /* consume/verify adler32 trailer (wrapped mode)     */
   RINF_DONE
};

static enum rinf_phase rinf_end_phase(int wrap)
{
   if (wrap == RINF_WRAP_ZLIB) return RINF_ADLER;
   if (wrap == RINF_WRAP_GZIP) return RINF_GZCRC;
   return RINF_DONE;
}

static enum rinf_phase rinf_start_phase(int wrap)
{
   switch (wrap)
   {
      case RINF_WRAP_ZLIB: return RINF_ZHEADER;
      case RINF_WRAP_GZIP: return RINF_GZHEADER;
      case RINF_WRAP_AUTO: return RINF_HDR_SNIFF;
      default:             break;
   }
   return RINF_BLOCK_HDR;
}


/* A canonical-huffman decode table.  We use a two-level scheme: a direct
 * lookup on the low FAST_BITS bits, and for codes longer than FAST_BITS a
 * small linear/step search via the canonical first-code arrays. */
/* 11 bits: the dynamic litlen tables photographic PNG streams build
 * put most of their code mass at 8-11 bits, which a 9-bit table sent
 * to the canonical slow path. Distance codes have a smaller alphabet
 * and rarely need the full literal lookup width. */
#define RINF_FAST_BITS 11
/* Output a pass of the fast loop may write: 48 one-bit literals, then
 * a match of 258 bytes copied in steps of 16 (272) */
#define RINF_OUT_RESERVE (48 + 272)
#define RINF_DIST_BITS  9
#define RINF_CL_BITS    7
#define RINF_MAX_BITS  15

struct rinf_huff
{
   /* Canonical decode for the slow path. */
   uint16_t offset[RINF_MAX_BITS + 1];  /* code minus canonical symbol index */
   uint16_t maxcode[RINF_MAX_BITS + 1]; /* exclusive upper bound for length */
};

struct rinflate
{
   enum rinf_phase phase;

   /* current input window */
   const uint8_t *in;
   size_t         in_size;
   size_t         in_pos;

   /* current output window */
   uint8_t       *out;
   size_t         out_size;
   size_t         out_pos;

   /* bit buffer (LSB-first per DEFLATE) */
   uint64_t       bitbuf;   /* 64-bit: one refill covers a whole
                             * length/distance symbol group           */
   int            bitcnt;
   uint32_t       prior_ring;  /* history in the preceding wrap, or zero */

   /* 32KB sliding window for back-references: the last bytes produced,
    * ending with out[0..wcur) of the current output buffer */
   uint8_t       *window;  /* allocated only when history is needed     */
   uint32_t       whave;   /* how many bytes are valid in the ring       */
   uint32_t       wnext;   /* next write position in the ring            */
   uint32_t       wprior;  /* of those, how many precede out[0]          */
   uint32_t       wcur;    /* out[0..wcur) is already in the ring        */

   /* Container: RINF_WRAP_RAW / RINF_WRAP_ZLIB / RINF_WRAP_GZIP.  Kept as
    * `wrapped' meaning "has a checksummed wrapper" wherever the value
    * only decides trailer-or-not. */
   int            wrap;
   int            wrapped; /* wrap != RINF_WRAP_RAW                      */
   int            stop_at_block; /* report each block boundary            */
   int            block_ready;   /* boundary reached, not yet reported    */
   int            first_block_reported;
   int            skip_bits;     /* bits to discard at stream start       */
   int            bfinal;  /* current block is the last                  */
   int            btype;

   /* stored-block bookkeeping */
   uint32_t       stored_len;

   /* huffman tables for the current dynamic/fixed block */
   /* Both decoders use the same lookup. Bits 0-3 hold the code
    * length (zero selects canonical decoding), 4-8 the total bits,
    * 9 and 10 the literal and end flags, 11-15 the length or distance
    * index, and 16-31 the literal or base value. */
   uint32_t len_fast[1 << RINF_FAST_BITS];
   uint32_t dist_fast[1 << RINF_DIST_BITS];
   struct rinf_huff lencode;
   struct rinf_huff distcode;
   /* Canonical symbol order, sized for each alphabet. The code-length
    * alphabet borrows len_value while reading a dynamic header. */
   uint16_t len_value[288];
   uint16_t dist_value[32];
   /* lencode/distcode currently hold the RFC 1951 fixed tables. */
   int              fixed_loaded;
   int              have_tables;

   /* dynamic-table construction scratch, persisted across suspends */
   int            hlit, hdist, hclen;
   uint8_t        lengths[288 + 32];
   int            lengths_have;
   int            clcode_built;

   /* symbol decode scratch (persist a pending copy across suspends) */
   uint32_t       copy_len;
   uint32_t       copy_dist;
   int            copy_active;

   /* explicit sub-state for the length/distance decode so we can suspend
    * between any two steps and resume without re-consuming bits */
   int            ld_step;     /* 0=decode len sym,1=len extra,2=dist sym,3=dist extra */
   int            ld_lensym;   /* decoded length symbol (257..285) - 257     */
   uint32_t       ld_length;   /* assembled length                          */
   int            ld_distsym;  /* decoded distance symbol                   */
   uint8_t        pending_lit; /* a literal awaiting output room            */
   uint8_t        borrowed_window;
   int            have_pending_lit;

   uint32_t       adler;      /* running adler32 of the output           */
   uint32_t       adler_read; /* trailer value read so far               */
   int            adler_have;

   /* gzip container (RINF_WRAP_GZIP) */
   uint32_t       crc;        /* running crc32 of the output             */
   uint32_t       total_out;  /* mod 2^32, for the ISIZE check           */
   uint32_t       gz_flg;     /* FLG byte from the header                */
   uint32_t       gz_count;   /* bytes still to skip in the current field*/
   int            gz_step;    /* sub-step within a header field          */

   size_t         defer_window; /* final size of an intact binding, or zero */
   int            error;
   uint32_t       output_ring; /* borrowed output capacity, or zero      */
};

/* --- bit reader helpers (LSB-first) --- */
/* Ensure at least n bits are available; returns 0 if input ran out. */
static int rinf_need(struct rinflate *s, int n)
{
   while (s->bitcnt < n)
   {
      if (s->in_pos >= s->in_size)
         return 0;
      s->bitbuf |= (uint64_t)s->in[s->in_pos++] << s->bitcnt;
      s->bitcnt += 8;
   }
   return 1;
}
static uint32_t rinf_getbits(struct rinflate *s, int n)
{
   uint32_t v = s->bitbuf & ((1u << n) - 1);
   s->bitbuf >>= n;
   s->bitcnt  -= n;
   return v;
}

/* The code-length alphabet has its own compact lookup. */
enum
{
   RINF_TABLE_CL = 0,
   RINF_TABLE_LEN,
   RINF_TABLE_DIST
};

/* Packed fast entries: layout in the struct note. */
#define RINF_PF_LIT  (1u << 9)
#define RINF_PF_EOB  (1u << 10)

/* length/distance base + extra-bit tables */
static const uint16_t rinf_len_base[29] = {
   3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,
   67,83,99,115,131,163,195,227,258 };
static const uint8_t rinf_len_extra[29] = {
   0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const uint16_t rinf_dist_base[30] = {
   1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
   1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const uint8_t rinf_dist_extra[30] = {
   0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

/* The bits of a byte in the other order */
static const uint8_t rinf_rev8[256] = {
   0x00,0x80,0x40,0xc0,0x20,0xa0,0x60,0xe0,0x10,0x90,0x50,0xd0,0x30,0xb0,0x70,0xf0,
   0x08,0x88,0x48,0xc8,0x28,0xa8,0x68,0xe8,0x18,0x98,0x58,0xd8,0x38,0xb8,0x78,0xf8,
   0x04,0x84,0x44,0xc4,0x24,0xa4,0x64,0xe4,0x14,0x94,0x54,0xd4,0x34,0xb4,0x74,0xf4,
   0x0c,0x8c,0x4c,0xcc,0x2c,0xac,0x6c,0xec,0x1c,0x9c,0x5c,0xdc,0x3c,0xbc,0x7c,0xfc,
   0x02,0x82,0x42,0xc2,0x22,0xa2,0x62,0xe2,0x12,0x92,0x52,0xd2,0x32,0xb2,0x72,0xf2,
   0x0a,0x8a,0x4a,0xca,0x2a,0xaa,0x6a,0xea,0x1a,0x9a,0x5a,0xda,0x3a,0xba,0x7a,0xfa,
   0x06,0x86,0x46,0xc6,0x26,0xa6,0x66,0xe6,0x16,0x96,0x56,0xd6,0x36,0xb6,0x76,0xf6,
   0x0e,0x8e,0x4e,0xce,0x2e,0xae,0x6e,0xee,0x1e,0x9e,0x5e,0xde,0x3e,0xbe,0x7e,0xfe,
   0x01,0x81,0x41,0xc1,0x21,0xa1,0x61,0xe1,0x11,0x91,0x51,0xd1,0x31,0xb1,0x71,0xf1,
   0x09,0x89,0x49,0xc9,0x29,0xa9,0x69,0xe9,0x19,0x99,0x59,0xd9,0x39,0xb9,0x79,0xf9,
   0x05,0x85,0x45,0xc5,0x25,0xa5,0x65,0xe5,0x15,0x95,0x55,0xd5,0x35,0xb5,0x75,0xf5,
   0x0d,0x8d,0x4d,0xcd,0x2d,0xad,0x6d,0xed,0x1d,0x9d,0x5d,0xdd,0x3d,0xbd,0x7d,0xfd,
   0x03,0x83,0x43,0xc3,0x23,0xa3,0x63,0xe3,0x13,0x93,0x53,0xd3,0x33,0xb3,0x73,0xf3,
   0x0b,0x8b,0x4b,0xcb,0x2b,0xab,0x6b,0xeb,0x1b,0x9b,0x5b,0xdb,0x3b,0xbb,0x7b,0xfb,
   0x07,0x87,0x47,0xc7,0x27,0xa7,0x67,0xe7,0x17,0x97,0x57,0xd7,0x37,0xb7,0x77,0xf7,
   0x0f,0x8f,0x4f,0xcf,0x2f,0xaf,0x6f,0xef,0x1f,0x9f,0x5f,0xdf,0x3f,0xbf,0x7f,0xff
};

/* Builds a table from its code lengths: the canonical arrays for the
 * slow path and a shared packed lookup. A short code writes
 * every index it covers, and a long code writes the one index its
 * first FAST_BITS bits name (0, the slow-path mark), so between them
 * every index a complete code set can reach is written; what a stale
 * entry at an index no code reaches would decode never arrives, as
 * the bits there are not a code. An incomplete set (one code, the
 * degenerate distance tables zlib accepts) leaves indexes a hostile
 * stream could reach, so those are cleared. */
/* The packed fast entry for symbol i, coded in len <= RINF_FAST_BITS
 * bits; see rinflate.len_fast. */
static INLINE uint32_t rinf_pfast_entry(int table, int i, int len)
{
   if (table == RINF_TABLE_LEN)
   {
      if (i < 256)
         return (uint32_t)len | RINF_PF_LIT | ((uint32_t)i << 16);
      if (i == 256)
         return (uint32_t)len | RINF_PF_EOB;
      if (i - 257 < 29)
         /* Bits [4:8] hold the code-plus-extra TOTAL, not the
          * extra count: the critical-path shift that advances
          * to the next code then uses the field directly, and
          * the extra count for the value mask falls off the
          * path as total - len. */
         return (uint32_t)len
              | ((uint32_t)(i - 257) << 11)
              | ((uint32_t)(len + rinf_len_extra[i - 257]) << 4)
              | ((uint32_t)rinf_len_base[i - 257] << 16);
   }
   if (table == RINF_TABLE_DIST)
   {
      if (i < 30)
         return (uint32_t)len
              | ((uint32_t)i << 11)
              | ((uint32_t)(len + rinf_dist_extra[i]) << 4)
              | ((uint32_t)rinf_dist_base[i] << 16);
   }
   /* Reserved symbols take the canonical path. Both callers reject
    * lengths 286-287 and distances 30-31 before indexing the bases. */
   return 0;
}

static int rinf_build(struct rinflate *s, const uint8_t *lengths, int num,
      int table)
{
   struct rinf_huff *h = table == RINF_TABLE_DIST
         ? &s->distcode : &s->lencode;
   uint16_t *value = table == RINF_TABLE_DIST
         ? s->dist_value : s->len_value;
   uint32_t *pfast = table == RINF_TABLE_DIST
         ? s->dist_fast : s->len_fast;
   const int fast_bits = table == RINF_TABLE_DIST
         ? RINF_DIST_BITS : (table == RINF_TABLE_CL ? RINF_CL_BITS : RINF_FAST_BITS);
   const int max_bits = table == RINF_TABLE_CL ? RINF_CL_BITS : RINF_MAX_BITS;
   const uint32_t limit = 1u << (max_bits + 1);
   int i, k;
   uint32_t code;
   int next_sym[RINF_MAX_BITS + 1];
   int sizes[RINF_MAX_BITS + 1];

   for (i = 0; i <= max_bits; i++)
      sizes[i] = 0;
   for (i = 0; i < num; i++)
   {
      if (lengths[i] > max_bits)
         return 0;
      sizes[lengths[i]]++;
   }

   code = 0;
   k    = 0;
   for (i = 1; i <= max_bits; i++)
   {
      /* Within a length, code and symbol index advance together. */
      next_sym[i]   = k;
      h->offset[i]  = (uint16_t)(code - k);
      code         += sizes[i];
      h->maxcode[i] = (uint16_t)code;
      code        <<= 1;
      k            += sizes[i];
   }

   /* Each level doubles the preceding code count, so an oversubscribed
    * level stays oversubscribed. Check the full-width count after the
    * final shift, before using any of the narrowed table entries. */
   if (code > limit)
      return 0;
   if (code < limit)
   {
      /* Incomplete trees need zero entries for unused prefixes. */
      memset(pfast, 0, ((size_t)1 << fast_bits) * sizeof(pfast[0]));
   }

   /* After sorting, next_sym[len] is the exclusive end of this
    * length's range and the start of the next one. */
   for (i = 0; i < num; i++)
   {
      int len = lengths[i];
      if (len)
         value[next_sym[len]++] = (uint16_t)i;
   }

   /* Code-length codes fit in seven bits. Pack the total bit count
    * alongside the code length so a repeat can be consumed at once. */
   if (table == RINF_TABLE_CL)
   {
      static const uint8_t extra[19] = {
         0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,3,7
      };
      for (i = 0; i < k; i++)
      {
         int len = lengths[value[i]];
         int c   = h->offset[len] + i;
         int rev = rinf_rev8[c] >> (8 - len);
         uint32_t sym = value[i];
         uint32_t entry = (sym << 16) | ((len + extra[sym]) << 4) | len;
         for (; rev < (1 << RINF_CL_BITS); rev += 1 << len)
            pfast[rev] = entry;
      }
      return 1;
   }

   /* Populate the fast tables by doubling, as libdeflate does.  A code
    * of length len owns every entry whose low len bits are its bits in
    * reading order - one entry in a table of 2^len, then a repeat
    * every 2^len.  So the codes are placed length by length, each into
    * a table exactly 2^len entries long, and the table is doubled by
    * copying its lower half up before moving to the next length: the
    * copy lays down every repeat of every shorter code at once.  This
    * used to be a strided store loop over the whole 2^fast_bits
    * table for every code, which on smooth image data - many short
    * blocks, three tables each - was a tenth of a PNG decode.
    *
    * The result is entry for entry what the strided fill produced.  In
    * a complete code each entry at the final size belongs to exactly
    * one code: a short one, placed at its own level and then only ever
    * copied, or a long one, whose prefix entry is zeroed below; so
    * whatever a slot held from the previous block before its code
    * reached it is always overwritten.  An incomplete code was zeroed
    * whole above and the copies keep its gaps zero. */
   {
      int cur = 1;   /* entries the table currently spans */
      int len, pos = 0;
      for (len = 1; len <= fast_bits; len++)
      {
         /* Only shorter codes need to be replicated. */
         if (pos)
            memcpy(pfast + cur, pfast, (size_t)cur * sizeof(pfast[0]));
         cur <<= 1;
         for (; pos < next_sym[len]; pos++)
         {
            int sym = value[pos];
            int c   = h->offset[len] + pos;
            /* the 'len' bits of c in reading order */
            int rev = ((rinf_rev8[c & 0xff] << 8) | rinf_rev8[(c >> 8) & 0xff])
                    >> (16 - len);
            pfast[rev] = rinf_pfast_entry(table, sym, len);
         }
      }
      /* All k symbols fit if none remain after the last fast level. */
      if (pos == k)
         return 1;
      /* Codes longer than the table: their prefix entry says "slow
       * path". */
      for (len = fast_bits + 1; len <= RINF_MAX_BITS; len++)
      {
         for (; pos < next_sym[len]; pos++)
         {
            int c   = h->offset[len] + pos;
            int rev = (((rinf_rev8[c & 0xff] << 8) | rinf_rev8[(c >> 8) & 0xff])
                    >> (16 - len)) & ((1 << fast_bits) - 1);
            pfast[rev] = 0;
         }
      }
   }
   return 1;
}

static INLINE void rinf_refill(struct rinflate *s)
{
   /* Refill the bit buffer as full as it will go in a single pass, so
    * the common case needs no further input reads. */
   while (s->bitcnt <= 56 && s->in_pos < s->in_size)
   {
      s->bitbuf |= (uint64_t)s->in[s->in_pos++] << s->bitcnt;
      s->bitcnt += 8;
   }
}

/* Decode one symbol; returns -1 if not enough bits are buffered yet
 * (caller should suspend), otherwise the symbol. */
static int rinf_decode(struct rinflate *s, struct rinf_huff *h)
{
   int len, sym;
   uint32_t rev, cur, f;

   rinf_refill(s);
   f = h == &s->distcode
         ? s->dist_fast[s->bitbuf & ((1u << RINF_DIST_BITS) - 1)]
         : s->len_fast[s->bitbuf & ((1u << RINF_FAST_BITS) - 1)];
   if (f)
   {
      len = f & 15;
      if (len <= s->bitcnt)
      {
         s->bitbuf >>= len;
         s->bitcnt  -= len;
         if (f & RINF_PF_LIT)
            return f >> 16;
         if (f & RINF_PF_EOB)
            return 256;
         sym = (f >> 11) & 31;
         return h == &s->distcode ? sym : 257 + sym;
      }
      return -1; /* short code but not enough bits buffered yet */
   }

   /* slow path: codes longer than the lookup width */
   rev = 0;
   for (len = 1; len <= RINF_MAX_BITS; len++)
   {
      if (s->bitcnt < len)
      {
         if (!rinf_need(s, len))
            return -1;
      }
      rev = (rev << 1) | ((s->bitbuf >> (len - 1)) & 1);
      cur = rev;
      if (cur < h->maxcode[len])
      {
         sym = cur - h->offset[len];
         s->bitbuf >>= len;
         s->bitcnt  -= len;
         return h == &s->distcode ? s->dist_value[sym] : s->len_value[sym];
      }
   }
   s->error = 1;
   return -2;
}


/* order of code-length code lengths (RFC 1951 3.2.7) */
static const uint8_t rinf_clc_order[19] = {
   16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };

/* fixed huffman tables (RFC 1951 3.2.6) */
/* The fixed tables are the same two tables every time - RFC 1951 states
 * their code lengths outright - so a stream that emits a run of fixed
 * blocks was rebuilding identical content per block.  One PNG in a
 * libretro core's asset set drove 28 of them, and each rebuild is two
 * rinf_build calls, the most expensive thing in the decoder outside the
 * symbol loop.  Skip it when lencode/distcode already hold them; a
 * dynamic block clears the flag when it builds over them. */
static void rinf_fixed_tables(struct rinflate *s)
{
   uint8_t ll[288], dd[30];
   int i;

   if (s->fixed_loaded)
   {
      s->have_tables = 1;
      return;
   }
   for (i = 0;   i < 144; i++)
      ll[i] = 8;
   for (i = 144; i < 256; i++)
      ll[i] = 9;
   for (i = 256; i < 280; i++)
      ll[i] = 7;
   for (i = 280; i < 288; i++)
      ll[i] = 8;
   for (i = 0;   i < 30;  i++)
      dd[i] = 5;
   rinf_build(s, ll, 288, RINF_TABLE_LEN);
   rinf_build(s, dd, 30, RINF_TABLE_DIST);
   s->have_tables  = 1;
   s->fixed_loaded = 1;
}

/* emit a byte to the output + window, updating adler */
static int rinf_emit(struct rinflate *s, uint8_t b)
{
   if (s->out_pos >= s->out_size)
      return 0; /* output full - suspend */
   s->out[s->out_pos++] = b;
   return 1;
}

/* Stored blocks are byte aligned. Drain only payload bytes, leaving
 * any prefetched next block header in the accumulator. */
static unsigned rinf_stored_prefix(uint8_t *dst, size_t room,
      uint64_t *bits, unsigned count, uint32_t *left)
{
   uint64_t word = retro_cpu_to_le64(*bits);
   unsigned n = count >> 3;
   if (n > *left)
      n = *left;
   if (n > room)
      n = (unsigned)room;
   memcpy(dst, &word, n);
   *bits = n == 8 ? 0 : *bits >> (n * 8);
   *left -= n;
   return n;
}

/* Expand an LZ match whose source is already in this output span.
 * Every copied period is also a source for the next copy. Doubling
 * the span keeps each memcpy disjoint even for short distances. */
static INLINE void rinf_copy_match(uint8_t *dst, size_t dist, size_t len)
{
   const uint8_t *src = dst - dist;
   if (dist == 1)
   {
      memset(dst, *src, len);
      return;
   }
   while (len > dist)
   {
      memcpy(dst, src, dist);
      dst  += dist;
      len  -= dist;
      dist += dist;
   }
   memcpy(dst, src, len);
}

/* Read a contiguous run of history, wrapping at most once. */
static INLINE void rinf_copy_history(uint8_t *dst, const uint8_t *ring,
      uint32_t size, uint32_t index, size_t len)
{
   size_t first = size - index;
   if (len > first)
   {
      memcpy(dst, ring + index, first);
      dst += first;
      len -= first;
      index = 0;
   }
   memcpy(dst, ring + index, len);
}

/* A one-shot decode resolves every match in the bound output.
 * Allocate history only for a dictionary or a suspended stream,
 * and keep it across resets for callers that reuse the inflater. */
static int rinf_window_reserve(struct rinflate *s)
{
   if (!s->window)
      s->window = (uint8_t*)malloc(32768);
   return s->window != NULL;
}

/* Append the output produced since the last commit, out[wcur..out_pos),
 * to the ring window, so back-references into it still resolve once the
 * caller binds another output buffer.  Called once per process()
 * invocation rather than per byte; a caller may keep one buffer bound
 * across many calls, so only the new bytes go in. */
static int rinf_window_commit(struct rinflate *s)
{
   size_t n = s->out_pos - s->wcur;
   const uint8_t *src;
   if (n == 0)
      return 1;
   if (!rinf_window_reserve(s))
      return 0;
   /* A complete replacement has no surviving prefix. Start at zero
    * even if the previous commit or dictionary ended mid-window. */
   if (n >= 32768)
   {
      memcpy(s->window, s->out + (s->out_pos - 32768), 32768);
      s->wnext  = 0;
      s->whave  = 32768;
      s->wcur   = (uint32_t)s->out_pos;
      s->wprior = 0;
      return 1;
   }

   src = s->out + s->wcur;
   {
      size_t first = 32768 - s->wnext;
      if (n <= first)
         memcpy(s->window + s->wnext, src, n);
      else
      {
         memcpy(s->window + s->wnext, src, first);
         memcpy(s->window, src + first, n - first);
      }
   }
   s->wnext = (s->wnext + (uint32_t)n) & 32767;
   s->whave += (uint32_t)n;
   if (s->whave > 32768) s->whave = 32768;
   s->wcur   = (uint32_t)s->out_pos;
   s->wprior = (s->whave > s->wcur) ? s->whave - s->wcur : 0;
   return 1;
}

void *rinflate_alloc_with_tail(size_t bytes, void **tail)
{
   struct rinflate *s;
   if (bytes > (size_t)-1 - sizeof(*s))
      return NULL;
   s = (struct rinflate*)malloc(sizeof(*s) + bytes);
   if (!s)
      return NULL;
   s->window = NULL;
   s->borrowed_window = 0;
   if (tail)
      *tail = s + 1;
   return s;
}

void *rinflate_new(int window_bits)
{
   void *s = rinflate_alloc_with_tail(0, NULL);
   rinflate_reset(s, window_bits);
   return s;
}

void rinflate_free(void *data)
{
   struct rinflate *s = (struct rinflate*)data;
   if (s && !s->borrowed_window)
      free(s->window);
   free(s);
}

void rinflate_reset(void *data, int window_bits)
{
   struct rinflate *s = (struct rinflate*)data;
   if (!s)
      return;

   if (s->borrowed_window)
   {
      s->window = NULL;
      s->borrowed_window = 0;
   }

   /* Initialize new and reused streams alike, without clearing the
    * 32 KiB back-reference window or the Huffman tables.
    *
    * The window is safe to leave dirty because wprior is cleared here:
    * a back-reference is only resolved out of the ring after a bounds
    * check against out_pos + wprior, so with wprior 0 no stale byte is
    * reachable, exactly as for a fresh instance whose window happens
    * to be zeroed. The tables are safe because have_tables and
    * fixed_loaded are cleared, so any stream must rebuild them before
    * a symbol is decoded, and rinf_build writes every entry a code of
    * its own can reach. Dynamic headers initialize the used
    * prefix of lengths before building each table.
    *
    * Everything else is set to the same value calloc would have
    * produced. Fields are listed rather than memset in bulk so that
    * adding one to the struct without touching this function is a
    * compile-time-visible omission rather than a silent stale value. */
   s->wrap             = rinf_wrap_from_bits(window_bits);
   s->wrapped          = (s->wrap != RINF_WRAP_RAW);
   s->phase            = rinf_start_phase(s->wrap);
   s->crc              = encoding_crc32(0, NULL, 0);
   s->total_out        = 0;
   s->gz_flg           = 0;
   s->gz_count         = 0;
   s->gz_step          = 0;

   s->in               = NULL;
   s->in_size          = 0;
   s->in_pos           = 0;
   s->out              = NULL;
   s->out_size         = 0;
   s->out_pos          = 0;

   s->bitbuf           = 0;
   s->bitcnt           = 0;

   s->whave            = 0;
   s->wnext            = 0;
   s->prior_ring       = 0;
   s->output_ring      = 0;
   s->defer_window     = 0;
   s->wprior           = 0;
   s->wcur             = 0;

   s->bfinal           = 0;
   s->btype            = 0;
   s->stop_at_block    = 0;
   s->first_block_reported = 0;
   s->block_ready      = 0;
   s->skip_bits        = 0;
   s->stored_len       = 0;

   s->fixed_loaded     = 0;
   s->have_tables      = 0;

   s->hlit             = 0;
   s->hdist            = 0;
   s->hclen            = 0;
   s->lengths_have     = 0;
   s->clcode_built     = 0;

   s->copy_len         = 0;
   s->copy_dist        = 0;
   s->copy_active      = 0;

   s->ld_step          = 0;
   s->ld_lensym        = 0;
   s->ld_length        = 0;
   s->ld_distsym       = 0;
   s->pending_lit      = 0;
   s->have_pending_lit = 0;

   s->adler            = 1;
   s->adler_read       = 0;
   s->adler_have       = 0;

   s->error            = 0;
}

void rinflate_set_in(void *data, const uint8_t *in, size_t size)
{
   struct rinflate *s = (struct rinflate*)data;
   s->in = in; s->in_size = size; s->in_pos = 0;
}

int rinflate_use_output_history(void *data, uint32_t size)
{
   struct rinflate *s = (struct rinflate*)data;
   if (!s || !s->out || s->out_pos || s->whave || !size
         || size != s->out_size)
      return 0;
   s->output_ring = size;
   return 1;
}

int rinflate_use_output_ring(void *data, uint32_t size)
{
   return size >= 65536 && rinflate_use_output_history(data, size);
}

int rinflate_borrow_window(void *data)
{
   struct rinflate *s = (struct rinflate*)data;
   if (!s || s->window || !s->out || s->out_size < 32768 || s->out_pos
         || s->whave || s->output_ring || s->defer_window)
      return 0;
   s->window = s->out;
   s->borrowed_window = 1;
   s->out = NULL;
   s->out_size = 0;
   return 1;
}

int rinflate_finish_in_ring(void *data, uint32_t size)
{
   struct rinflate *s = (struct rinflate*)data;
   if (!s || size < 65536 || !s->out || s->out_pos || s->out_size > size
         || s->defer_window || s->output_ring)
      return 0;
   /* Back-references still use the owned window until the first
    * wrap. No new history needs copying into it. */
   s->output_ring = size;
   return 1;
}

int rinflate_release_ring(void *data)
{
   struct rinflate *s = (struct rinflate*)data;
   if (!s || !s->output_ring || !s->out_pos || s->out_pos != s->out_size)
      return 0;
   /* A short last fill leaves the start of the history at the
    * far end of the ring. Append the new prefix in commit below. */
   if (s->prior_ring && s->out_pos < 32768)
   {
      size_t keep = 32768 - s->out_pos;
      if (!rinf_window_reserve(s))
         return 0;
      memcpy(s->window, s->out + (s->prior_ring - keep), keep);
      s->wnext = (uint32_t)keep;
      s->whave = (uint32_t)keep;
   }
   if (!rinf_window_commit(s))
      return 0;
   s->prior_ring = s->output_ring = 0;
   return 1;
}

int rinflate_defer_window_until(void *data, size_t final_size)
{
   struct rinflate *s = (struct rinflate*)data;
   if (!s || !s->out || s->out_pos || s->output_ring
         || !final_size || final_size < s->out_size)
      return 0;
   s->defer_window = final_size;
   return 1;
}

int rinflate_defer_window(void *data)
{
   struct rinflate *s = (struct rinflate*)data;
   return s && rinflate_defer_window_until(s, s->out_size);
}

void rinflate_set_out(void *data, uint8_t *out, size_t size)
{
   struct rinflate *s = (struct rinflate*)data;
   if (s->defer_window && s->out_pos != s->wcur)
   {
      s->error = 1;
      return;
   }
   s->defer_window = 0;
   if (s->output_ring)
   {
      /* Only a full-size ring keeps its old 32 KiB tail clear of
       * speculative stores while new output replaces the history. */
      if (s->output_ring < 65536 || out != s->out || s->out_pos != s->output_ring
            || size > s->output_ring)
      {
         s->error = 1;
         return;
      }
      s->whave = 32768;
      s->prior_ring = s->output_ring;
   }
   s->out = out; s->out_size = size; s->out_pos = 0;
   /* Everything produced so far is in the ring and precedes out[0] */
   s->wcur   = 0;
   s->wprior = s->whave;
}

void rinflate_extend_out(void *data, size_t size)
{
   struct rinflate *s = (struct rinflate*)data;
   if (s->output_ring && size > s->output_ring)
      s->error = 1;
   else if (size >= s->out_pos)
      s->out_size = size;
}

/* Prime the back-reference window with the tail of @dict, for resuming
 * raw-deflate decode mid-stream (indexed random access into gzip
 * members: the index stores the 32KB of plaintext preceding each entry
 * point, and decode restarts at a block boundary with that history).
 * Matches zlib inflateSetDictionary() semantics for the raw case: only
 * the last 32768 bytes matter, and the call replaces any history. */
void rinflate_set_dictionary(void *data, const uint8_t *dict, size_t len)
{
   struct rinflate *s = (struct rinflate *)data;
   if (!s || !dict)
      return;
   if (s->output_ring)
   {
      s->error = 1;
      return;
   }
   if (len > 32768)
   {
      dict += len - 32768;
      len   = 32768;
   }
   if (len)
   {
      if (!rinf_window_reserve(s))
      {
         /* This void API reports failure on the next process call. */
         s->error = 1;
         return;
      }
      memcpy(s->window, dict, len);
   }
   s->whave  = (uint32_t)len;
   s->wnext  = (uint32_t)(len & 32767);
   s->wcur   = 0;
   s->wprior = (uint32_t)len;
}

/* zran-style indexed access primitives: report deflate block
 * boundaries, tell the exact input bit position, and start a resumed
 * stream part-way into its first byte. Together with
 * rinflate_set_dictionary these are the whole toolkit an index
 * builder/extractor needs. */
void rinflate_set_stop_at_block(void *data, int stop)
{
   struct rinflate *s = (struct rinflate *)data;
   if (s)
      s->stop_at_block = stop;
}

uint64_t rinflate_tell_bits(const void *data)
{
   const struct rinflate *s = (const struct rinflate *)data;
   if (!s)
      return 0;
   return (uint64_t)s->in_pos * 8 - (uint64_t)s->bitcnt;
}

void rinflate_set_start_bit(void *data, int bits)
{
   struct rinflate *s = (struct rinflate *)data;
   if (s)
      s->skip_bits = bits & 7;
}

int rinflate_process(void *data, size_t *read, size_t *wrote)
{
   struct rinflate *s = (struct rinflate*)data;
   size_t in_start  = s->in_pos;
   size_t out_start = s->out_pos;
   size_t fold_start = s->out_pos;   /* adler fold cursor (wrapped mode)   */
   int status = RDEFLATE_PROCESS_NEXT;

   if (s->error)
      goto error;
   if (s->skip_bits)
   {
      if (!rinf_need(s, s->skip_bits))
         goto suspend;
      rinf_getbits(s, s->skip_bits);
      s->skip_bits = 0;
   }

   for (;;)
   {
      switch (s->phase)
      {
         case RINF_HDR_SNIFF:
            /* zlib's 47 means "work it out from the stream".  A gzip
             * member always starts 1f 8b; a zlib header never can,
             * because its low nibble must be 8 and 0x1f gives 15. */
            if (!rinf_need(s, 8)) goto suspend;
            s->wrap  = ((s->bitbuf & 0xff) == 0x1f)
                     ? RINF_WRAP_GZIP : RINF_WRAP_ZLIB;
            s->phase = rinf_start_phase(s->wrap);
            break;

         case RINF_GZHEADER:
            /* ID1 ID2 CM FLG MTIME[4] XFL OS, in two steps so that
             * input ending inside the header resumes where it was */
            if (s->gz_step == 0)
            {
               uint32_t id1, id2, cm;
               if (!rinf_need(s, 32)) goto suspend;
               id1         = rinf_getbits(s, 8);
               id2         = rinf_getbits(s, 8);
               cm          = rinf_getbits(s, 8);
               s->gz_flg   = rinf_getbits(s, 8);
               if (id1 != 0x1f || id2 != 0x8b) { s->error = 1; goto error; }
               if (cm != 8)              { s->error = 1; goto error; }
               /* bits 5-7 are reserved and must be zero */
               if (s->gz_flg & 0xe0)     { s->error = 1; goto error; }
               s->gz_step  = 1;
               s->gz_count = 6;
            }
            while (s->gz_count)   /* MTIME[4], XFL, OS */
            {
               if (!rinf_need(s, 8)) goto suspend;
               rinf_getbits(s, 8);
               s->gz_count--;
            }
            s->gz_step  = 0;
            s->phase    = RINF_GZ_EXTRA;
            break;

         case RINF_GZ_EXTRA:
            if (!(s->gz_flg & 0x04)) { s->phase = RINF_GZ_NAME; break; }
            if (s->gz_step == 0)
            {
               if (!rinf_need(s, 16)) goto suspend;
               s->gz_count = rinf_getbits(s, 8);
               s->gz_count |= rinf_getbits(s, 8) << 8;  /* XLEN, LE */
               s->gz_step  = 1;
            }
            while (s->gz_count)
            {
               if (!rinf_need(s, 8)) goto suspend;
               rinf_getbits(s, 8);
               s->gz_count--;
            }
            s->gz_step = 0;
            s->phase   = RINF_GZ_NAME;
            break;

         case RINF_GZ_NAME:
            if (!(s->gz_flg & 0x08)) { s->phase = RINF_GZ_COMMENT; break; }
            for (;;)
            {
               if (!rinf_need(s, 8)) goto suspend;
               if (rinf_getbits(s, 8) == 0) break;
            }
            s->phase = RINF_GZ_COMMENT;
            break;

         case RINF_GZ_COMMENT:
            if (!(s->gz_flg & 0x10)) { s->phase = RINF_GZ_HCRC; break; }
            for (;;)
            {
               if (!rinf_need(s, 8)) goto suspend;
               if (rinf_getbits(s, 8) == 0) break;
            }
            s->phase = RINF_GZ_HCRC;
            break;

         case RINF_GZ_HCRC:
            /* Header crc16, if present.  Consumed, not verified: a
             * mismatch here says nothing the crc32 over the data will
             * not say more reliably a moment later. */
            if (s->gz_flg & 0x02)
            {
               if (!rinf_need(s, 16)) goto suspend;
               rinf_getbits(s, 8);
               rinf_getbits(s, 8);
            }
            s->phase = RINF_BLOCK_HDR;
            break;

         case RINF_GZCRC:
            /* fold any output produced in this call before comparing */
            if (s->out_pos > fold_start)
            {
               s->crc = encoding_crc32(s->crc,
                     s->out + fold_start, s->out_pos - fold_start);
               s->total_out += (uint32_t)(s->out_pos - fold_start);
               fold_start = s->out_pos;
            }
            /* align to byte, then CRC32 and ISIZE, both little-endian */
            s->bitbuf >>= (s->bitcnt & 7);
            s->bitcnt  -= (s->bitcnt & 7);
            while (s->adler_have < 8)
            {
               if (!rinf_need(s, 8)) goto suspend;
               s->adler_read |= rinf_getbits(s, 8) << ((s->adler_have & 3) * 8);
               s->adler_have++;
               if (s->adler_have == 4)
               {
                  if (s->adler_read != s->crc) { s->error = 1; goto error; }
                  s->adler_read = 0;
               }
            }
            if (s->adler_read != s->total_out) { s->error = 1; goto error; }
            s->phase = RINF_DONE;
            break;

         case RINF_ZHEADER:
            if (!rinf_need(s, 16)) goto suspend;
            {
               uint32_t cmf = rinf_getbits(s, 8);
               uint32_t flg = rinf_getbits(s, 8);
               uint32_t hdr = (cmf << 8) | flg;
               if ((cmf & 0x0f) != 8) { s->error = 1; goto error; }
               if (hdr % 31 != 0)     { s->error = 1; goto error; }
               if (flg & 0x20)        { s->error = 1; goto error; } /* preset dict unsupported */
            }
            s->phase = RINF_BLOCK_HDR;
            break;

         case RINF_BLOCK_HDR:
            if (s->stop_at_block && !s->first_block_reported)
            {
               s->first_block_reported = 1;
               status = RDEFLATE_PROCESS_BLOCK;
               goto done;
            }
            if (s->block_ready)
            {
               s->block_ready = 0;
               status = RDEFLATE_PROCESS_BLOCK;
               goto done;
            }
            if (!rinf_need(s, 3)) goto suspend;
            s->bfinal = rinf_getbits(s, 1);
            s->btype  = rinf_getbits(s, 2);
            if (s->btype == 0)
            {
               /* stored: skip to byte boundary */
               s->bitbuf >>= (s->bitcnt & 7);
               s->bitcnt  -= (s->bitcnt & 7);
               s->phase = RINF_STORED_LEN;
            }
            else if (s->btype == 1)
            {
               rinf_fixed_tables(s);
               s->copy_active = 0;
               s->phase = RINF_BLOCK_DATA;
            }
            else if (s->btype == 2)
            {
               s->lengths_have = 0;
               s->hlit = s->hdist = s->hclen = -1;
               s->phase = RINF_DYN_TABLE;
            }
            else { s->error = 1; goto error; }
            break;

         case RINF_STORED_LEN:
            if (!rinf_need(s, 32)) goto suspend;
            {
               uint32_t len  = rinf_getbits(s, 16);
               uint32_t nlen = rinf_getbits(s, 16);
               if ((len ^ 0xffff) != nlen) { s->error = 1; goto error; }
               s->stored_len = len;
            }
            s->phase = RINF_STORED_DATA;
            break;

         case RINF_STORED_DATA:
            /* Keep prefetched bytes in the accumulator until output
             * is available, including across suspension. */
            if (s->stored_len && s->bitcnt >= 8)
            {
               unsigned n;
               if (s->out_pos == s->out_size)
                  goto suspend;
               n = rinf_stored_prefix(s->out + s->out_pos,
                     s->out_size - s->out_pos, &s->bitbuf,
                     (unsigned)s->bitcnt, &s->stored_len);
               s->out_pos += n;
               s->bitcnt -= (int)(n * 8);
               if (s->stored_len && s->bitcnt >= 8)
                  goto suspend;
            }
            if (s->stored_len > 0)
            {
               size_t avail_in  = s->in_size  - s->in_pos;
               size_t avail_out = s->out_size - s->out_pos;
               size_t n         = s->stored_len;
               /* The fast loop's refill leaves the next input bytes
                * above bitcnt too; the input cursor passes them here
                * without the buffer, so they go. */
               s->bitbuf = 0;
               if (n > avail_in)  n = avail_in;
               if (n > avail_out) n = avail_out;
               if (n)
               {
                  memcpy(s->out + s->out_pos, s->in + s->in_pos, n);
                  s->in_pos     += n;
                  s->out_pos    += n;
                  s->stored_len -= (uint32_t)n;
               }
               if (s->stored_len > 0)
                  goto suspend;   /* input or output exhausted */
            }
            s->phase = s->bfinal ? rinf_end_phase(s->wrap)
                                 : RINF_BLOCK_HDR;
            if (!s->bfinal && s->stop_at_block)
               s->block_ready = 1;
            break;

         case RINF_DYN_TABLE:
            if (s->hlit < 0)
            {
               if (!rinf_need(s, 14)) goto suspend;
               s->hlit  = rinf_getbits(s, 5) + 257;
               s->hdist = rinf_getbits(s, 5) + 1;
               s->hclen = rinf_getbits(s, 4) + 4;
               s->clcode_built = 0;
            }
            if (!s->clcode_built)
            {
               uint64_t bits;
               int i, count = 3 * s->hclen;
               /* At most 19 three-bit lengths fit in the bit buffer,
                * even with seven bits left over from the last byte.
                * Reuse lengths until the lookup is ready. */
               if (!rinf_need(s, count)) goto suspend;
               bits = s->bitbuf;
               s->bitbuf >>= count;
               s->bitcnt  -= count;
               memset(s->lengths, 0, 19);
               for (i = 0; i < s->hclen; i++)
               {
                  s->lengths[rinf_clc_order[i]] = (uint8_t)(bits & 7);
                  bits >>= 3;
               }
               if (!rinf_build(s, s->lengths, 19, RINF_TABLE_CL))
                  { s->error = 1; goto error; }
               s->clcode_built = 1;
            }
            /* Code-length codes fit entirely in the seven-bit lookup.
             * Leave a repeat and its extra bits in the bit buffer until
             * both are available, even across input slices. */
            while (s->lengths_have < s->hlit + s->hdist)
            {
               uint32_t entry;
               int total, sym;
               if (s->bitcnt < RINF_CL_BITS + 7)
                  rinf_refill(s);
               entry = s->len_fast[s->bitbuf & ((1u << RINF_CL_BITS) - 1)];
               total = (entry >> 4) & 31;
               if (total > s->bitcnt)
                  goto suspend;
               if (!total)
               {
                  if (s->bitcnt < RINF_CL_BITS) goto suspend;
                  s->error = 1;
                  goto error;
               }
               sym = entry >> 16;
               if (sym < 16)
                  s->lengths[s->lengths_have++] = (uint8_t)sym;
               else
               {
                  int bits = entry & 15;
                  int repeat = (sym == 18 ? 11 : 3)
                        + ((s->bitbuf >> bits) & ((1u << (total - bits)) - 1));
                  int val = 0;
                  if (sym == 16)
                  {
                     if (!s->lengths_have) { s->error = 1; goto error; }
                     val = s->lengths[s->lengths_have - 1];
                  }
                  if (s->lengths_have + repeat > s->hlit + s->hdist)
                     { s->error = 1; goto error; }
                  memset(s->lengths + s->lengths_have, val, repeat);
                  s->lengths_have += repeat;
               }
               s->bitbuf >>= total;
               s->bitcnt  -= total;
            }
            /* build lit/len and dist tables */
            s->fixed_loaded = 0;
            if (!rinf_build(s, s->lengths, s->hlit,
                     RINF_TABLE_LEN))
               { s->error = 1; goto error; }
            if (!rinf_build(s, s->lengths + s->hlit, s->hdist,
                     RINF_TABLE_DIST))
               { s->error = 1; goto error; }
            s->have_tables = 1;
            s->copy_active = 0;
            s->phase = RINF_BLOCK_DATA;
            break;

         case RINF_BLOCK_DATA:
fast_again:
            if (s->have_pending_lit)
            {
               if (!rinf_emit(s, s->pending_lit)) goto suspend;
               s->have_pending_lit = 0;
            }

            /* -------- fast inner loop --------
             * Runs while both input and output have comfortable margins so
             * that no single symbol can straddle a buffer boundary, letting
             * us skip the per-symbol suspend bookkeeping.  We keep at least
             * a few input bytes (max symbol: len code + 5 extra + dist code
             * + 13 extra ~ 48 bits) and enough output room for the longest
             * match (258 bytes) plus a literal.  We bail to the careful path
             * as soon as either margin gets tight. */
            /* Hoisted state.  Every s-> access in here would otherwise
             * be a reload: the compiler cannot prove that the store to
             * s->out[] does not alias the struct itself, so the bit
             * buffer, the cursors and the table pointers all round-trip
             * through memory once per symbol.  Keeping them in locals
             * and writing back on exit is worth more than any of the
             * decode changes. */
            if (!s->copy_active && s->ld_step == 0)
            {
               uint64_t bitbuf       = s->bitbuf;
               int      bitcnt       = s->bitcnt;
               size_t   in_pos       = s->in_pos;
               size_t   out_pos      = s->out_pos;
               const uint8_t *in     = s->in;
               uint8_t       *out    = s->out;
               const uint32_t *plen  = s->len_fast;
               const uint32_t *pdist = s->dist_fast;
               int      done_fast    = 0;
               /* The guards' limits and the window's reach, read once:
                * through s-> they would be reloaded after every store
                * to out[], which the compiler cannot tell from a store
                * to the struct. */
               size_t   in_size      = s->in_size;
               size_t   out_size     = s->out_size;
               size_t   reach        = s->wprior;

               /* The output guard reserves a literal chain, the longest
                * match and the copy over-run pad: the inlined copies
                * below write in whole 8- or 16-byte steps and may run
                * up to 15 bytes past the match end.  Those bytes lie
                * beyond out_pos, so they are scratch - either rewritten
                * by later output or beyond the produced length
                * entirely.  The margin in
                * the careful path's hand-back check must stay equal to
                * this one: a larger value there would re-enter a loop
                * whose own guard immediately fails, bouncing control
                * between the two paths without progress. */
               {
               /* Preload carrier: at the end of a match copy the next
                * code's low table-index bits are already final - the
                * refill only ORs into bits at or above bitcnt - so the
                * next litlen entry can be fetched before the copy's
                * stores retire, hiding the table load under them.  The
                * entry is only trusted when at least 15 bits were
                * buffered at preload time (a full code's worth), which
                * mirrors the literal chain's own reuse condition. */
               uint32_t e_pre    = 0;
               int      have_pre = 0;
               while (in_pos + 8 <= in_size
                     && out_pos + RINF_OUT_RESERVE <= out_size)
               {
                  uint32_t e;
                  /* Refill only when the buffer cannot already cover a
                   * whole length/distance group - litlen (15) + length
                   * extra (5) + distance (15) + distance extra (13) = 48
                   * bits - so nothing below needs to touch the input
                   * again.  The loop guard has already established that
                   * 8 input bytes are available, and this consumes at
                   * most 7.
                   *
                   * Topping up to 56 on every iteration instead, which
                   * is what this did, paid the whole refill per symbol.
                   * A literal is about eight bits, so the buffer still
                   * holds a group's worth after one and the refill is
                   * simply skipped; on literal-dominated input that is
                   * half of them, and worth 30-40%.  It costs nothing
                   * on match-dominated input, where a group empties the
                   * buffer far enough to refill anyway. */
                  {
                     /* Eight bytes shifted in above bitcnt, of which
                      * the whole ones that fit are counted: the rest,
                      * the first bits of the byte at the new in_pos,
                      * stay above the count. They are the bits the
                      * next refill puts there again, so ORing is
                      * idempotent and no mask is needed; what
                      * consumes bits shifts them down with the count.
                      * The one path that passes input bytes by
                      * without the buffer, the stored block's copy,
                      * clears the buffer first. */
                     uint64_t chunk_;
                     memcpy(&chunk_, in + in_pos, sizeof(chunk_));
#if RETRO_IS_BIG_ENDIAN
                     chunk_ = SWAP64(chunk_);
#endif
                     bitbuf |= chunk_ << bitcnt;
                     in_pos += (size_t)((63 - bitcnt) >> 3);
                     bitcnt |= 56;
                  }
                  if (have_pre)
                  {
                     e        = e_pre;
                     have_pre = 0;
                  }
                  else
                     e = plen[bitbuf & ((1 << RINF_FAST_BITS) - 1)];
                  /* Literal chain: after one refill the buffer holds at
                   * least 48 bits, and every packed literal costs at
                   * most 15, so several literals can be emitted before
                   * the next refill.  bitcnt >= 15 before each lookup
                   * guarantees the entry's code length is covered; the
                   * output side is covered by the loop guard, which
                   * counts a chain and the match after it. */
                  while (e & RINF_PF_LIT)
                  {
                     bitbuf >>= (e & 15);
                     bitcnt  -= (int)(e & 15);
                     out[out_pos++] = (uint8_t)(e >> 16);
                     if (bitcnt < 15)
                        break;
                     e = plen[bitbuf & ((1 << RINF_FAST_BITS) - 1)];
                  }
                  if (e & RINF_PF_LIT)
                     continue;      /* broke for a refill; guards re-run */
                  /* A non-literal group needs up to 48 buffered bits
                   * (15 + 5 + 15 + 13); a chain can leave fewer.  Retry
                   * through the loop head, which refills. */
                  if (bitcnt < 48 && e)
                     continue;
                  if (!e)
                  {
                     /* Long code: hand back to the shared decoder. */
                     int sym;
                     s->bitbuf = bitbuf;
                     s->bitcnt = bitcnt;
                     s->in_pos = in_pos;
                     sym       = rinf_decode(s, &s->lencode);
                     bitbuf    = s->bitbuf;
                     bitcnt    = s->bitcnt;
                     in_pos    = s->in_pos;
                     if (sym < -1)
                     {
                        s->out_pos = out_pos;
                        goto error;
                     }
                     if (sym == -1)
                        break;
                     if (sym < 256)
                     {
                        out[out_pos++] = (uint8_t)sym;
                        continue;
                     }
                     if (sym == 256)
                     {
                        s->phase = s->bfinal
                           ? rinf_end_phase(s->wrap)
                           : RINF_BLOCK_HDR;
                        if (!s->bfinal && s->stop_at_block)
                           s->block_ready = 1;
                        done_fast = 1;
                        break;
                     }
                     if (sym - 257 >= 29)
                     {
                        s->error   = 1;
                        s->out_pos = out_pos;
                        goto error;
                     }
                     /* Re-enter the packed flow with a synthesised
                      * entry; the code bits are already consumed, so its
                      * code length is zero and the packed total in bits
                      * [4:8] degenerates to the extra count - the same
                      * encoding either way. */
                     e = ((uint32_t)rinf_len_extra[sym - 257] << 4)
                       | ((uint32_t)rinf_len_base[sym - 257] << 16);
                     if (bitcnt < 33)
                     {
                        /* Not enough buffered bits for the extra-bits
                         * and distance group without a refill the loop
                         * guard may no longer permit; park the decoded
                         * symbol in the careful path's resume state and
                         * let it finish this one group. */
                        s->ld_lensym = sym - 257;
                        s->ld_step   = 1;
                        break;
                     }
                  }
                  if (e & RINF_PF_EOB)
                  {
                     bitbuf >>= (e & 15);
                     bitcnt  -= (int)(e & 15);
                     s->phase = s->bfinal
                        ? rinf_end_phase(s->wrap)
                        : RINF_BLOCK_HDR;
                     if (!s->bfinal && s->stop_at_block)
                        s->block_ready = 1;
                     done_fast = 1;
                     break;
                  }
                  {
                     int dsym, ei;
                     uint32_t length, dist;
                     {
                        int l  = (int)(e & 15);
                        int t  = (int)((e >> 4) & 31);
                        length = (e >> 16)
                              + (uint32_t)((bitbuf >> l)
                                    & (((uint64_t)1 << (t - l)) - 1));
                        bitbuf >>= t;
                        bitcnt  -= t;
                     }
                     {
                        uint32_t d = pdist[bitbuf
                           & ((1 << RINF_DIST_BITS) - 1)];
                        if (d)
                        {
                           /* Length consumed at most 20 bits of the 48
                            * the head guaranteed, so the full distance
                            * group (15 + 13) is always covered here. */
                           int dl  = (int)(d & 15);
                           int dt  = (int)((d >> 4) & 31);
                           dist    = (d >> 16)
                                 + (uint32_t)((bitbuf >> dl)
                                       & (((uint64_t)1 << (dt - dl)) - 1));
                           bitbuf >>= dt;
                           bitcnt  -= dt;
                        }
                        else
                        {
                           s->bitbuf = bitbuf;
                           s->bitcnt = bitcnt;
                           s->in_pos = in_pos;
                           dsym      = rinf_decode(s, &s->distcode);
                           bitbuf    = s->bitbuf;
                           bitcnt    = s->bitcnt;
                           in_pos    = s->in_pos;
                           if (dsym < 0)
                           {
                              if (dsym == -1)
                              {
                                 /* Bits ran short mid-group; park the
                                  * assembled length for the careful
                                  * path to finish. */
                                 s->ld_length = length;
                                 s->ld_step   = 2;
                                 break;
                              }
                              s->out_pos = out_pos;
                              goto error;
                           }
                           if (dsym >= 30)
                           {
                              s->error   = 1;
                              s->out_pos = out_pos;
                              goto error;
                           }
                           ei   = rinf_dist_extra[dsym];
                           dist = rinf_dist_base[dsym];
                           if (ei)
                           {
                              if (bitcnt < ei)
                              {
                                 s->ld_length  = length;
                                 s->ld_distsym = dsym;
                                 s->ld_step    = 3;
                                 break;
                              }
                              dist  += (uint32_t)(bitbuf & ((1u << ei) - 1));
                              bitbuf >>= ei;
                              bitcnt  -= ei;
                           }
                        }
                     }
                     if (dist > out_pos + reach)
                     {
                        s->error   = 1;
                        s->out_pos = out_pos;
                        goto error;
                     }
                     if (dist <= out_pos)
                     {
                        /* All copies below run in whole 8-byte steps
                         * (constant-size memcpy compiles to one move,
                         * not a call) and may write up to 7 bytes past
                         * the match end - covered by the loop guard's
                         * pad.  Short distances replicate the pattern:
                         * 1/2/4 broadcast into a 64-bit word; 3/5/6/7
                         * prime up to 16 bytes, after which 8-byte
                         * chunks at distance dist*(16/dist) >= 9 both
                         * preserve the period and never load a byte
                         * stored in the same step. */
                        uint8_t       *dst  = out + out_pos;
                        const uint8_t *srcp = dst - dist;
                        uint8_t       *dend = dst + length;
                        if (dist >= 16)
                        {
                           do
                           {
                              memcpy(dst, srcp, 16);
                              dst  += 16;
                              srcp += 16;
                           } while (dst < dend);
                        }
                        else if (dist >= 8)
                        {
                           do
                           {
                              memcpy(dst, srcp, 8);
                              dst  += 8;
                              srcp += 8;
                           } while (dst < dend);
                        }
                        else if (dist == 1)
                        {
                           uint64_t pat = (uint64_t)srcp[0]
                                 * 0x0101010101010101ull;
                           do
                           {
                              memcpy(dst,     &pat, 8);
                              memcpy(dst + 8, &pat, 8);
                              dst += 16;
                           } while (dst < dend);
                        }
                        else if (dist == 2 || dist == 4)
                        {
                           uint64_t pat;
                           if (dist == 2)
                           {
                              uint16_t w;
                              memcpy(&w, srcp, 2);
                              pat = (uint64_t)w * 0x0001000100010001ull;
                           }
                           else
                           {
                              uint32_t w;
                              memcpy(&w, srcp, 4);
                              pat = (uint64_t)w | ((uint64_t)w << 32);
                           }
                           do
                           {
                              memcpy(dst,     &pat, 8);
                              memcpy(dst + 8, &pat, 8);
                              dst += 16;
                           } while (dst < dend);
                        }
                        else /* dist 3, 5, 6, 7 */
                        {
                           rinf_copy_match(dst, dist, length < 16 ? length : 16);
                           if (length > 16)
                           {
                              uint32_t D        = dist * (16 / dist);
                              uint8_t *p        = dst + 16;
                              const uint8_t *q  = p - D;
                              do
                              {
                                 memcpy(p, q, 8);
                                 p += 8;
                                 q += 8;
                              } while (p < dend);
                           }
                        }
                        out_pos += length;
                        e_pre    = plen[bitbuf
                              & ((1 << RINF_FAST_BITS) - 1)];
                        have_pre = (bitcnt >= 15);
                     }
                     else
                     {
                        /* A match entirely in contiguous history can stay
                         * in the fast loop. Split and overlapping matches
                         * still go through the careful path below. */
                        uint32_t back = dist - (uint32_t)out_pos;
                        /* As for matches in current output, the guard
                         * allows a final 16-byte store. Keep every read
                         * inside contiguous, initialized history. */
                        uint32_t span = (length + 15) & ~15u;
                        if (span <= back)
                        {
                           uint32_t idx = (s->wnext - back - s->wcur) & 32767;
                           if (s->prior_ring || idx + span <= 32768)
                           {
                              const uint8_t *src = s->prior_ring
                                 ? out + (s->prior_ring - back)
                                 : s->window + idx;
                              uint32_t offset = 0;
                              do
                              {
                                 memcpy(out + out_pos + offset, src + offset, 16);
                                 offset += 16;
                              } while (offset < length);
                              out_pos += length;
                              continue;
                           }
                        }
                        s->copy_len    = length;
                        s->copy_dist   = dist;
                        s->copy_active = 1;
                        break;
                     }
                  }
               }
               }

               s->bitbuf  = bitbuf;
               s->bitcnt  = bitcnt;
               s->in_pos  = in_pos;
               s->out_pos = out_pos;
               if (done_fast)
                  goto block_done;
            }

            for (;;)
            {
               /* The careful path exists for boundary states - a copy
                * or a length/distance group straddling a slice edge, a
                * long Huffman code, tight margins.  Once the boundary
                * state is resolved and the margins are comfortable
                * again, hand control straight back to the fast loop:
                * without this, one straddling match at a slice edge
                * left the whole next slice on the symbol-at-a-time
                * path (the fast block only ran on entry to the phase),
                * which was most of them, since a 32 KB output slice
                * almost always fills mid-match.  The first iteration
                * after a fast-loop exit fails these margin checks by
                * construction, so this cannot spin. */
               if (   !s->copy_active && s->ld_step == 0
                   && !s->have_pending_lit
                   && s->in_pos + 8 <= s->in_size
                   && s->out_pos + RINF_OUT_RESERVE <= s->out_size)
                  goto fast_again;
               /* finish any pending back-reference copy first */
               if (s->copy_active)
               {
                  size_t room = s->out_size - s->out_pos;
                  size_t n = s->copy_len < room ? s->copy_len : room;
                  if (s->copy_dist > s->out_pos)
                  {
                     uint32_t back = s->copy_dist - (uint32_t)s->out_pos;
                     size_t prefix = n < back ? n : back;
                     if (back > s->wprior)
                     {
                        s->error = 1;
                        goto error;
                     }
                     if (!prefix)
                        goto suspend;
                     if (s->prior_ring)
                        memmove(s->out + s->out_pos,
                              s->out + (s->prior_ring - back), prefix);
                     else
                        rinf_copy_history(s->out + s->out_pos, s->window,
                              32768, (s->wnext - s->wcur - back) & 32767, prefix);
                     s->out_pos  += prefix;
                     s->copy_len -= (uint32_t)prefix;
                     n -= prefix;
                  }
                  if (n)
                  {
                     rinf_copy_match(s->out + s->out_pos, s->copy_dist, n);
                     s->out_pos  += n;
                     s->copy_len -= (uint32_t)n;
                  }
                  if (s->copy_len)
                     goto suspend;
                  s->copy_active = 0;
                  s->ld_step = 0;
                  /* Back to the hand-back check above before decoding
                   * the next symbol here.  Falling through instead kept
                   * a run of back-to-back matches on this path for as
                   * long as it lasted: only a literal ever reached the
                   * check again, and smooth image data - long runs of
                   * matches with no literal between them - spent most
                   * of its decode in the slow path above after a
                   * single match had straddled a slice edge. */
                  continue;
               }
               if (s->ld_step == 0)
               {
                  int sym = rinf_decode(s, &s->lencode);
                  if (sym == -1)
                     goto suspend;
                  if (sym < 0)
                     goto error;
                  if (sym < 256)
                  {
                     if (!rinf_emit(s, (uint8_t)sym))
                     {
                        s->pending_lit      = (uint8_t)sym;
                        s->have_pending_lit = 1;
                        goto suspend;
                     }
                     continue;
                  }
                  if (sym == 256)
                  {
                     s->phase = s->bfinal
                        ? rinf_end_phase(s->wrap)
                        : RINF_BLOCK_HDR;
                     if (!s->bfinal && s->stop_at_block)
                        s->block_ready = 1;
                     break;
                  }
                  s->ld_lensym = sym - 257;
                  if (s->ld_lensym >= 29) { s->error = 1; goto error; }
                  s->ld_step = 1;
               }

               if (s->ld_step == 1)
               {
                  int ei = rinf_len_extra[s->ld_lensym];
                  if (ei && !rinf_need(s, ei)) goto suspend;
                  s->ld_length = rinf_len_base[s->ld_lensym]
                     + (ei ? rinf_getbits(s, ei) : 0);
                  s->ld_step = 2;
               }

               if (s->ld_step == 2)
               {
                  int dsym = rinf_decode(s, &s->distcode);
                  if (dsym == -1) goto suspend;
                  if (dsym < 0 || dsym >= 30) { s->error = 1; goto error; }
                  s->ld_distsym = dsym;
                  s->ld_step = 3;
               }

               if (s->ld_step == 3)
               {
                  int ei = rinf_dist_extra[s->ld_distsym];
                  if (ei && !rinf_need(s, ei)) goto suspend;
                  s->copy_dist  = rinf_dist_base[s->ld_distsym]
                     + (ei ? rinf_getbits(s, ei) : 0);
                  s->copy_len   = s->ld_length;
                  s->copy_active = 1;
                  s->ld_step = 0;
               }
            }
block_done:
            break;

         case RINF_ADLER:
            /* fold any output produced in this call before comparing */
            if (s->out_pos > fold_start)
            {
               s->adler = rd_adler32_update(s->adler,
                     s->out + fold_start, s->out_pos - fold_start);
               fold_start = s->out_pos; /* don't re-fold at the done label */
            }
            /* align to byte, then read 4 bytes big-endian */
            s->bitbuf >>= (s->bitcnt & 7);
            s->bitcnt  -= (s->bitcnt & 7);
            while (s->adler_have < 4)
            {
               if (!rinf_need(s, 8)) goto suspend;
               s->adler_read = (s->adler_read << 8) | rinf_getbits(s, 8);
               s->adler_have++;
            }
            if (s->adler_read != s->adler) { s->error = 1; goto error; }
            s->phase = RINF_DONE;
            break;

         case RINF_DONE:
            status = RDEFLATE_PROCESS_END;
            goto done;
      }
   }

suspend:
   status = RDEFLATE_PROCESS_NEXT;
done:
   /* The window only resolves back-references once the caller binds
    * another output buffer; a stream that has ended decodes nothing
    * more until a reset, so its last slice need not go in.  A one-shot
    * inflate - every CHD zlib hunk, a whole zip or 7z member - no
    * longer copies its last 32 KB into a window nothing will read.
    * The commit cannot move to rinflate_set_out instead: callers such
    * as rpng unfilter the output in place before they rebind. */
   if (status != RDEFLATE_PROCESS_END && !s->output_ring
         && s->out_pos >= s->defer_window
         && !rinf_window_commit(s))
   {
      s->error = 1;
      goto error;
   }
   if (s->out_pos > fold_start)
   {
      if (s->wrap == RINF_WRAP_ZLIB)
         s->adler = rd_adler32_update(s->adler,
               s->out + fold_start, s->out_pos - fold_start);
      else if (s->wrap == RINF_WRAP_GZIP)
      {
         s->crc = encoding_crc32(s->crc,
               s->out + fold_start, s->out_pos - fold_start);
         s->total_out += (uint32_t)(s->out_pos - fold_start);
      }
   }
   if (read)  *read  = s->in_pos  - in_start;
   if (wrote) *wrote = s->out_pos - out_start;
   return status;

error:
   if (s->wrapped && s->out_pos > fold_start)
      s->adler = rd_adler32_update(s->adler,
            s->out + fold_start, s->out_pos - fold_start);
   if (read)
      *read  = s->in_pos  - in_start;
   if (wrote)
      *wrote = s->out_pos - out_start;
   return RDEFLATE_PROCESS_ERROR;
}


/* ===================== deflate (RFC 1951 / RFC 1950) ===================== */
/* Clean-room RFC 1951 (DEFLATE) / RFC 1950 (zlib) deflate.
 * Non-blocking, resumable, in the style of image_transfer.
 *
 * Strategy: this is a single-pass streaming compressor.  It buffers input
 * into a 32 KiB-window-plus-lookahead history, finds matches with hash
 * chains + lazy evaluation, accumulates a block's worth of symbols, then
 * emits the block with whichever of stored / fixed / dynamic Huffman is
 * smallest.  Output is produced through a bit writer that can suspend when
 * the caller's output buffer fills. */



#define RD_WINDOW      32768
/* Preserve existing block boundaries. The extra word after this input
 * capacity is reserved for unaligned hash and match loads. */
#define RD_WIN_CAP     (RD_WINDOW * 2 + 8)
#define RD_WSIZE       RD_WINDOW
#define RD_WMASK       (RD_WINDOW - 1)
#define RD_MIN_MATCH   3
#define RD_MAX_MATCH   258
#define RD_HASH_BITS   15
/* hoff is rebased past this; stored links stay below it plus twice the
 * window, well inside int32 */
#ifndef RD_HOFF_REBASE
#define RD_HOFF_REBASE 0x40000000
#endif
#define RD_HASH_SIZE   (1 << RD_HASH_BITS)
#define RD_HASH_MASK   (RD_HASH_SIZE - 1)
/* symbols accumulated per block before we flush */
#define RD_BLOCK_SYMS  16384

/* one deferred symbol: either a literal (dist==0) or a match */
struct rd_sym
{
   uint16_t value;  /* literal byte when dist == 0, match length otherwise */
   uint16_t dist;   /* zero or a distance up to RD_WINDOW */
};

struct rdeflate
{
   /* Keep head at offset zero for base + scaled-index addressing.
    * Both chain tables hold pos + hoff (see rd_insert). */
   int32_t  head[RD_HASH_SIZE];
   int32_t  hoff;
   int      level;
   int      wrap;      /* RINF_WRAP_RAW / _ZLIB / _GZIP                 */
   int      wrapped;   /* wrap != RINF_WRAP_RAW                         */
   int      use_crc_hash; /* settled once at construction; see rd_hash */
   int      good, lazy, nice, chain;  /* match-finder tuning per level     */
   uint32_t max_dist;  /* the window window_bits asked for, <= RD_WINDOW */
#ifdef RD_ADLER_AVX2
   uint8_t  match_width;
#endif
   uint8_t  cmf;       /* zlib header: CM=8 with CINFO for max_dist     */

   /* view points into win except while processing a contiguous loan. */
   const uint8_t *view;
   uint8_t  win[RD_WIN_CAP + 8];  /* +8: over-read margin for word cmp */
   uint32_t win_len;    /* valid bytes in win                              */
   uint32_t pos;        /* current parse position within win               */
   uint32_t block_start;/* start of the not-yet-emitted region             */

   int32_t  prev[RD_WINDOW];

   /* deferred symbol buffer for the current block */
   struct rd_sym syms[RD_BLOCK_SYMS];
   uint32_t nsyms;
   uint32_t fixed_bits_acc;   /* running fixed-Huffman bit count for block */
   /* Each symbol contributes at most one count per alphabet, plus EOB. */
   uint16_t freq_lit[286];
   uint16_t freq_dist[30];

   /* lazy-match state */
   int      have_prev;
   uint32_t prev_len;
   uint32_t prev_dist;
   uint32_t prev_lit;

   /* bit writer */
   uint64_t bitbuf;
   int      bitcnt;

   /* current output window */
   uint8_t *out;
   size_t   out_size;
   size_t   out_pos;

   /* current input window */
   const uint8_t *in;
   size_t   in_size;
   size_t   in_pos;

   uint32_t adler;
   uint32_t crc;       /* gzip: running crc32 of the input              */
   uint32_t total_in;  /* gzip: mod 2^32, for ISIZE                     */
   int      final_in;    /* caller signalled end of input                  */
   int      flush_req;   /* sync flush asked for: 1 pending, 2 marker out */
   int      done;
   int      error;

   /* emit state machine (for suspendable block output) */
   int      emit_phase;
   uint32_t sym_cursor;   /* next symbol index to emit within the block    */
   int      block_final;  /* is the block being emitted the last one       */
   int      trailer_cursor;

   int      use_stored;
   int      use_dynamic;
   int      emitting;
   int      header_done;  /* container header bytes written */

   /* dynamic Huffman tables for the current block */
   uint8_t  dyn_lit_len[286];
   uint16_t dyn_lit_code[286];
   uint8_t  dyn_dist_len[30];
   uint16_t dyn_dist_code[30];
   int      dyn_hlit, dyn_hdist, dyn_hclen;
   uint8_t  dyn_cl_len[19];       /* code-length-code lengths               */
   uint16_t dyn_cl_code[19];
   uint8_t  dyn_rle[288 + 30];    /* RLE'd (lit+dist) code lengths           */
   uint8_t  dyn_rle_extra[288 + 30];
   int      dyn_rle_n;

   /* A block has at most RD_BLOCK_SYMS symbols plus EOB. Each
    * weight fits in 16 bits, as do the 575 possible node indices.
    * After sorting, the unused weights become the parent table. */
   uint16_t gl_idx[2][288];
   uint16_t gl_nodes[2][2 * 288];
};

/* ------- bit writer (LSB-first) -------
 * Bits accumulate in bitbuf; whole bytes are flushed to the output window.
 * If the output window fills mid-flush, the caller must provide more room
 * and call process() again; bitbuf/bitcnt persist across calls. */
/* Drain whole bytes from the 64-bit bit buffer into the output.  Returns 0
 * if the output filled before the buffer was drained below 8 bits (i.e. the
 * caller should suspend and resume with a fresh output buffer).  The bits
 * that remain in bitbuf/bitcnt persist across calls. */
static int rd_flush_bytes(struct rdeflate *s)
{
   unsigned n = (unsigned)s->bitcnt >> 3;
   size_t room = s->out_size - s->out_pos;
   if (n > room)
      n = (unsigned)room;
   if (n)
   {
      uint64_t word = retro_cpu_to_le64(s->bitbuf);
      if (n == 1)
         s->out[s->out_pos] = (uint8_t)s->bitbuf;
      else
         memcpy(s->out + s->out_pos, &word, n);
      s->out_pos += n;
      s->bitcnt -= n * 8;
      s->bitbuf = n == 8 ? 0 : s->bitbuf >> (n * 8);
   }
   return s->bitcnt < 8;
}

/* Accumulate up to 32 bits.  Pure buffer write, no draining -- the 64-bit
 * buffer holds a full symbol.  The caller drains between symbols. */
static INLINE void rd_putbits(struct rdeflate *s, uint32_t val, int n)
{
   s->bitbuf |= ((uint64_t)(val & ((n >= 32) ? 0xffffffffu
                                             : ((1u << n) - 1)))) << s->bitcnt;
   s->bitcnt += n;
}

/* A match takes at most 15 + 5 + 15 + 13 bits. Keeping up to
 * 15 pending bits leaves room for the next symbol in the 64-bit
 * accumulator. Store only complete words within the caller's span. */
static INLINE void rd_drain_fast(struct rdeflate *s)
{
   if (s->bitcnt >= 32)
   {
      retro_set_unaligned_32le(s->out + s->out_pos, (uint32_t)s->bitbuf);
      s->out_pos += 4;
      s->bitbuf >>= 32;
      s->bitcnt -= 32;
   }
   if (s->bitcnt >= 16)
   {
      retro_set_unaligned_16le(s->out + s->out_pos, (uint16_t)s->bitbuf);
      s->out_pos += 2;
      s->bitbuf >>= 16;
      s->bitcnt -= 16;
   }
}

/* align to a byte boundary (pad with zero bits) */
static int rd_align(struct rdeflate *s)
{
   if (s->bitcnt & 7)
      rd_putbits(s, 0, 8 - (s->bitcnt & 7));
   return rd_flush_bytes(s);
}

/* ------- length/distance coding tables (RFC 1951) ------- */
static const uint16_t rd_len_base[29] = {
   3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,
   67,83,99,115,131,163,195,227,258 };
static const uint8_t rd_len_extra[29] = {
   0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const uint16_t rd_dist_base[30] = {
   1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
   1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const uint8_t rd_dist_extra[30] = {
   0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

/* O(1) symbol lookups.  These used to be built at first use behind a
 * non-atomic flag, which is a data race when two streams are
 * constructed concurrently: the flag could be seen before the entries
 * on a weakly-ordered machine, and concurrent writers storing
 * identical values are a race even where it happens to be benign.
 * The tables are 771 bytes and derived mechanically from rd_len_base
 * and rd_dist_base, so they are baked as const data generated by the
 * same builder loops; const data has no initialiser to race on. */
static const uint8_t rd_length_code[259] = {  /* len 0..258 -> length symbol */
  0,0,0,0,1,2,3,4,5,6,7,8,8,9,9,10,10,11,11,12,
  12,12,12,13,13,13,13,14,14,14,14,15,15,15,15,16,16,16,16,16,
  16,16,16,17,17,17,17,17,17,17,17,18,18,18,18,18,18,18,18,19,
  19,19,19,19,19,19,19,20,20,20,20,20,20,20,20,20,20,20,20,20,
  20,20,20,21,21,21,21,21,21,21,21,21,21,21,21,21,21,21,21,22,
  22,22,22,22,22,22,22,22,22,22,22,22,22,22,22,23,23,23,23,23,
  23,23,23,23,23,23,23,23,23,23,23,24,24,24,24,24,24,24,24,24,
  24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,
  24,24,24,25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,
  25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,26,26,26,26,26,
  26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,
  26,26,26,26,26,26,26,27,27,27,27,27,27,27,27,27,27,27,27,27,
  27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,28 };
static const uint8_t rd_dist_code_lo[256] = { /* dist 1..256 -> dist symbol */
  0,1,2,3,4,4,5,5,6,6,6,6,7,7,7,7,8,8,8,8,
  8,8,8,8,9,9,9,9,9,9,9,9,10,10,10,10,10,10,10,10,
  10,10,10,10,10,10,10,10,11,11,11,11,11,11,11,11,11,11,11,11,
  11,11,11,11,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,
  12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,13,13,13,13,
  13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,
  13,13,13,13,13,13,13,13,14,14,14,14,14,14,14,14,14,14,14,14,
  14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,
  14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,
  14,14,14,14,14,14,14,14,14,14,14,14,15,15,15,15,15,15,15,15,
  15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
  15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
  15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15 };
static const uint8_t rd_dist_code_hi[256] = { /* (dist-1)>>7 for 257..32768 */
  0,14,16,17,18,18,19,19,20,20,20,20,21,21,21,21,22,22,22,22,
  22,22,22,22,23,23,23,23,23,23,23,23,24,24,24,24,24,24,24,24,
  24,24,24,24,24,24,24,24,25,25,25,25,25,25,25,25,25,25,25,25,
  25,25,25,25,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,
  26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,27,27,27,27,
  27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,
  27,27,27,27,27,27,27,27,28,28,28,28,28,28,28,28,28,28,28,28,
  28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,
  28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,
  28,28,28,28,28,28,28,28,28,28,28,28,29,29,29,29,29,29,29,29,
  29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,
  29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,
  29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29 };

static int rd_len_sym(uint32_t len)
{
   return rd_length_code[len];
}

static int rd_dist_sym(uint32_t dist)
{
   if (dist <= 256)
      return rd_dist_code_lo[dist - 1];
   return rd_dist_code_hi[(dist - 1) >> 7];
}

/* ------- canonical Huffman code construction (encoder side) ------- */
/* Given code lengths, produce the canonical codes (bit-reversed for output,
 * since DEFLATE writes Huffman codes MSB-first within the LSB-first stream). */
static uint16_t rd_bitrev(uint16_t code, int len)
{
   /* Reverse the low 16 bits in parallel, then discard the padding. */
   uint32_t v = code;
   v = ((v & 0x5555u) << 1) | ((v >> 1) & 0x5555u);
   v = ((v & 0x3333u) << 2) | ((v >> 2) & 0x3333u);
   v = ((v & 0x0f0fu) << 4) | ((v >> 4) & 0x0f0fu);
   v = ((v & 0xffu) << 8) | (v >> 8);
   return (uint16_t)(v >> (16 - len));
}
static void rd_codes_from_lengths(const uint8_t *lens, int n,
      uint16_t *codes)
{
   uint16_t next_code[16] = {0};
   int bits, i;
   unsigned code = 0;
   for (i = 0; i < n; i++)
      next_code[lens[i]]++;
   /* Replace each count with its first canonical code. */
   for (bits = 1; bits < 16; bits++)
   {
      unsigned count = next_code[bits];
      next_code[bits] = (uint16_t)code;
      code = (code + count) << 1;
   }
   for (i = 0; i < n; i++)
   {
      int l = lens[i];
      if (l)
      {
         uint16_t c = (uint16_t)next_code[l]++;
         codes[i] = rd_bitrev(c, l);   /* store reversed, ready to emit */
      }
   }
}

/* ------- match finder (hash chains + lazy) ------- */
#define RD_HASH_SHIFT ((RD_HASH_BITS + RD_MIN_MATCH - 1) / RD_MIN_MATCH)
/* Hardware CRC32 hash where available: it spreads 3-byte keys across the
 * table far more evenly than the shift-xor hash, which shortens the
 * per-bucket chains the match finder has to walk.  On a stock x86-64
 * build no flag enables __SSE4_2__, so the choice is made at run time
 * per stream (see rdeflate_new); the branch is on cold state and the
 * benefit is chain quality rather than hash latency, so nothing is
 * lost to the dispatch.  Falls back to the shift-xor hash on targets
 * without a usable CRC32 instruction. */
#if defined(__SSE4_2__)
#include <nmmintrin.h>
#define RD_CRC32_HASH_DIRECT 1
#elif defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#define RD_CRC32_HASH_DIRECT 1
#elif defined(__x86_64__) || defined(__i386__) \
   || defined(_M_X64)     || defined(_M_IX86)
/* Being on x86 is necessary but not sufficient: the toolchain also has
 * to be able to build the intrinsic.  Same predicate shape as the
 * carry-less multiply path in encoding_crc32.c, and for the same
 * reason: Clang reports itself as GCC 4.2 forever, so a bare version
 * comparison would reject every Clang build.  MSVC gained
 * nmmintrin.h in Visual Studio 2008 (_MSC_VER 1500); older MSVC
 * takes the shift-xor hash. */
#  if defined(_MSC_VER)
#    if _MSC_VER >= 1500
#      define RD_CRC32_HASH_RUNTIME 1
#    endif
#  elif defined(__has_attribute) && defined(__has_include)
#    if __has_attribute(target) && __has_include(<nmmintrin.h>)
#      define RD_CRC32_HASH_RUNTIME 1
#    endif
#  elif !defined(__clang__) && defined(__GNUC__) \
   && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 9))
#    define RD_CRC32_HASH_RUNTIME 1
#  endif
#endif

#if defined(RD_CRC32_HASH_DIRECT) || defined(RD_CRC32_HASH_RUNTIME)
/* The three bytes at p as the CRC hash key, p[0] lowest.  On a
 * little-endian target that is one 32-bit load with the top byte
 * dropped, in place of three byte loads, two shifts and two ors - the
 * key is built at every position inserted, which on the content
 * screenshots hold is nearly every position.  The caller provides four readable
 * bytes, padding the last key of an unpadded input in rd_insert(). */
static INLINE uint32_t rd_key3(const uint8_t *p)
{
#if RETRO_IS_BIG_ENDIAN
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
#else
   uint32_t k;
   memcpy(&k, p, 4);
   return k & 0x00FFFFFFu;
#endif
}
#endif

#if defined(RD_CRC32_HASH_RUNTIME)
#include <features/features_cpu.h>
#if defined(_MSC_VER)
#include <nmmintrin.h>
static uint32_t rd_hash_crc(const uint8_t *p)
{
   uint32_t k = rd_key3(p);
   return _mm_crc32_u32(0, k) & RD_HASH_MASK;
}
#else
/* Emitted as an instruction rather than via _mm_crc32_u32: clang's
 * intrinsic requires the separate 'crc32' target feature, which
 * target("sse4.2") does not reliably imply across versions, so the
 * build failed on toolchains/targets without SSE4.2.  The assembler
 * accepts the mnemonic regardless of -m flags, and rdeflate_new only
 * selects this path when cpu_features_get() reports SSE4.2. */
static uint32_t rd_hash_crc(const uint8_t *p)
{
   uint32_t k = rd_key3(p);
   uint32_t r = 0;
   __asm__("crc32l %1, %0" : "+r"(r) : "rm"(k));
   return r & RD_HASH_MASK;
}
#endif
#endif

#if !defined(RD_CRC32_HASH_DIRECT)
static uint32_t rd_hash_soft(const uint8_t *p)
{
   return (uint32_t)(((p[0] << (2*RD_HASH_SHIFT)) ^
                      (p[1] <<   RD_HASH_SHIFT)  ^
                       p[2]) & RD_HASH_MASK);
}
#endif

static uint32_t rd_hash(struct rdeflate *s, const uint8_t *p)
{
#if defined(__SSE4_2__)
   uint32_t k = rd_key3(p);
   (void)s;
   return _mm_crc32_u32(0, k) & RD_HASH_MASK;
#elif defined(__ARM_FEATURE_CRC32)
   uint32_t k = rd_key3(p);
   (void)s;
   return __crc32w(0, k) & RD_HASH_MASK;
#elif defined(RD_CRC32_HASH_RUNTIME)
   /* Keep the CRC instruction on the fall-through path in the parser. */
#if defined(__GNUC__)
   if (__builtin_expect(s->use_crc_hash, 1))
#else
   if (s->use_crc_hash)
#endif
      return rd_hash_crc(p);
   return rd_hash_soft(p);
#else
   (void)s;
   return rd_hash_soft(p);
#endif
}

static INLINE int32_t rd_link_hash(struct rdeflate *s, uint32_t pos, uint32_t h)
{
   int32_t prev = s->head[h];
   s->prev[pos & RD_WMASK] = prev;
   s->head[h] = (int32_t)pos + s->hoff;
   return prev - s->hoff;
}

/* Insert position `pos` into its hash chain; return the previous head
 * as a position, or -1 if the chain was empty.
 *
 * head[] and prev[] hold pos + hoff, hoff starting at 1, so that 0 -
 * what calloc already put there - reads back as position -1, "empty".
 * The tables are 128 KB together; filling them with a -1 sentinel at
 * construction cost more than compressing a small payload does, and
 * made stream setup 7x slower than zlib's.  With a zero sentinel the
 * fill disappears and the pages are faulted in on demand, so a short
 * input only ever touches the buckets it uses.
 *
 * The offset is what lets the window slide without touching the
 * tables: every stored position drops by the slide when hoff rises by
 * it, and an entry that slid out of the window reads back negative,
 * which ends a chain walk exactly where the zero it used to be
 * rewritten to did (see the slide in rdeflate_process). */
static INLINE int32_t rd_insert(struct rdeflate *s, uint32_t pos, int bounded)
{
   uint32_t h;
   if (bounded && pos + RD_MIN_MATCH == s->win_len)
   {
      uint8_t key[4] = {0};
      memcpy(key, s->view + pos, RD_MIN_MATCH);
      h = rd_hash(s, key);
   }
   else
      h = rd_hash(s, s->view + pos);
   return rd_link_hash(s, pos, h);
}

/* Insert every position in [q, stop) - the interior of a match just
 * taken, which is where nearly all insertions happen on the repetitive
 * content screenshots are made of.  The same chains rd_insert would
 * build one call at a time, but with the hash chosen once for the run
 * rather than per position, the tables held in registers, and the
 * shift-xor hash rolled from one position to the next instead of
 * recomputed from three loads: ((h << SHIFT) ^ next) & MASK is exactly
 * rd_hash_soft of the next position, since what the mask drops from h
 * would be shifted out past it anyway.  The caller has already bounded
 * stop so every position has its three bytes. */
static void rd_insert_run(struct rdeflate *s, uint32_t q, uint32_t stop)
{
   const uint8_t *w    = s->view;
   int32_t       *head = s->head;
   int32_t       *prev = s->prev;
   int32_t        off  = s->hoff;
   if (q >= stop)
      return;
#if defined(RD_CRC32_HASH_DIRECT)
   for (; q < stop; q++)
   {
      uint32_t h = rd_hash(s, w + q);
      prev[q & RD_WMASK] = head[h];
      head[h]            = (int32_t)q + off;
   }
#else
#if defined(RD_CRC32_HASH_RUNTIME)
   if (s->use_crc_hash)
   {
      /* Expose independent CRC calculations across match interiors. */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#pragma GCC unroll 4
#endif
      for (; q < stop; q++)
      {
         uint32_t h = rd_hash_crc(w + q);
         prev[q & RD_WMASK] = head[h];
         head[h]            = (int32_t)q + off;
      }
      return;
   }
#endif
   {
      uint32_t h = ((uint32_t)w[q] << RD_HASH_SHIFT) ^ w[q + 1];
      for (; q < stop; q++)
      {
         h = ((h << RD_HASH_SHIFT) ^ w[q + 2]) & RD_HASH_MASK;
         prev[q & RD_WMASK] = head[h];
         head[h]            = (int32_t)q + off;
      }
   }
#endif
}

static INLINE void rd_insert_range(struct rdeflate *s, uint32_t q,
      uint32_t stop, int bounded)
{
   /* Only the last three-byte key can lack the fourth load byte. */
   if (bounded && q < stop && stop + RD_MIN_MATCH - 1 == s->win_len)
   {
      rd_insert_run(s, q, stop - 1);
      rd_insert(s, stop - 1, 1);
   }
   else
      rd_insert_run(s, q, stop);
}

/* Last position in a parse window [.., end) whose three hash bytes are
 * all inside it, plus one: the bound the interior loops used to test
 * position by position (q + RD_MIN_MATCH <= end). */
static INLINE uint32_t rd_insert_end(uint32_t stop, uint32_t end)
{
   uint32_t lim = (end >= RD_MIN_MATCH) ? end - RD_MIN_MATCH + 1 : 0;
   return stop < lim ? stop : lim;
}

/* In a periodic match with distinct hash buckets, each interior key
 * links to the same phase of the previous period. Split at the ring
 * boundary so that the stores stay contiguous. */
static INLINE void rd_link_period(struct rdeflate *s, uint32_t q,
      uint32_t tail, uint32_t period)
{
   int32_t off = s->hoff;
   while (q < tail)
   {
      uint32_t i = q & RD_WMASK;
      uint32_t n = RD_WINDOW - i;
      uint32_t j;
      if (n > tail - q)
         n = tail - q;
      for (j = 0; j < n; j++)
         s->prev[i + j] = off + (int32_t)(q + j - period);
      q += n;
   }
}

/* Seed one period. If two phases share a bucket (including patterns
 * with a shorter period), finish with ordinary insertion. */
static void rd_insert_repeat(struct rdeflate *s, uint32_t pos,
      uint32_t stop, uint32_t period, int bounded)
{
   uint32_t q = pos + period;
   uint32_t tail = stop - (RD_MIN_MATCH - 1);
   uint32_t k;
   int32_t off = s->hoff;
   if (period == 1)
   {
      uint32_t h = rd_hash(s, s->view + pos);
      /* Long runs often continue past the 258-byte match limit.
       * Include both crossing keys if their bytes still repeat. */
      if (stop + 2 <= s->win_len && s->view[stop] == s->view[pos]
            && s->view[stop + 1] == s->view[pos])
      {
         rd_link_period(s, q, stop, 1);
         s->head[h] = off + (int32_t)(stop - 1);
         return;
      }
      rd_link_period(s, q, tail, 1);
      s->head[h] = off + (int32_t)(tail - 1);
      rd_insert_range(s, tail, rd_insert_end(stop, s->win_len), bounded);
      return;
   }
   rd_insert_run(s, pos + 1, q);
   for (k = 0; k < period; k++)
   {
      uint32_t h = rd_hash(s, s->view + pos + k);
      if (s->head[h] != off + (int32_t)(pos + k))
      {
         rd_insert_range(s, q, rd_insert_end(stop, s->win_len), bounded);
         return;
      }
   }
   rd_link_period(s, q, tail, period);
   for (k = 0; k < period; k++)
   {
      uint32_t last = tail - 1 - k;
      /* Hash the preceding period so even a final three-byte key
       * has a readable fourth byte on borrowed input. */
      uint32_t h = rd_hash(s, s->view + last - period);
      s->head[h] = off + (int32_t)last;
   }
   /* The last two keys can extend beyond the match. */
   rd_insert_range(s, tail, rd_insert_end(stop, s->win_len), bounded);
}

#ifdef RD_ADLER_AVX2
/* Compare the 256-byte prefix only with full lookahead. Return its
 * first difference or leave the final two bytes to the caller.
 * Keep these out of line on MSVC so it can still inline the greedy
 * match search and isolate wide instructions behind CPU dispatch. */
RD_TARGET("avx2")
#ifdef _MSC_VER
__declspec(noinline)
#endif
static uint32_t rd_prefix32(const uint8_t *a, const uint8_t *b)
{
   uint32_t i;
   for (i = 0; i < 256; i += 32)
   {
      __m256i x = _mm256_loadu_si256((const __m256i*)(a + i));
      __m256i y = _mm256_loadu_si256((const __m256i*)(b + i));
      uint32_t diff = ~(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(x, y));
      if (diff)
         return i + (uint32_t)compat_ctz_u64(diff);
   }
   return i;
}

#ifdef RD_ADLER_AVX512
RD_TARGET("avx512f,avx512bw")
#ifdef _MSC_VER
__declspec(noinline)
#endif
static uint32_t rd_prefix64(const uint8_t *a, const uint8_t *b)
{
   uint32_t i;
   for (i = 0; i < 256; i += 64)
   {
      __m512i x = _mm512_loadu_si512(a + i);
      __m512i y = _mm512_loadu_si512(b + i);
      uint64_t diff = _mm512_cmpneq_epi8_mask(x, y);
      if (diff)
         return i + (uint32_t)compat_ctz_u64(diff);
   }
   return i;
}
#endif
#endif

/* `first` is the chain head rd_insert() returned for `pos` - the
 * previous occurrence, zero-based - which the caller has already found
 * to exist; an empty chain never gets here. */
#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static INLINE uint32_t rd_longest_match(struct rdeflate *s, uint32_t pos,
      int32_t first, uint32_t max_len, uint32_t best_start,
      uint32_t *dist_out, int bounded)
{
   int      chain;
   uint32_t limit;
   uint16_t scan_end;   /* the two bytes scan[best_len-1..best_len]         */
   const uint8_t *win  = s->view;
   const uint8_t *scan = win + pos;
   uint32_t best_len   = best_start;   /* only a longer match is interesting */
   uint32_t best_dist  = 0;
   /* Chain links are stored as position + hoff (see rd_insert); an
    * empty link or one that slid out of the window reads back as a
    * negative position, below any limit, and ends the walk. */
   int32_t cpos        = first;
   int32_t hoff        = s->hoff;

   {
      const int32_t *prev = s->prev;   /* hoisted: avoids repeated struct load */
      if (best_len >= max_len)
         return 0;
      chain = s->chain;
      /* good_match heuristic (zlib): if we already carry a decent match into
       * this search, spend proportionally less effort looking for a better one.
       * Without a pending match best_len is only the search floor.
       * Skip the tuning-table load in that case, including all greedy
       * searches. */
      if (best_len >= RD_MIN_MATCH && best_len >= (uint32_t)s->good)
         chain >>= 2;
      limit = pos > s->max_dist ? pos - s->max_dist : 0;
      /* Load the two bytes bracketing the current best as a single 16-bit value
       * so the per-candidate quick reject is one 16-bit load + compare instead
       * of two byte loads + compares.  Endianness does not matter: we only test
       * equality of the same two bytes on both sides. */
      memcpy(&scan_end, scan + best_len - 1, 2);

      while (cpos >= (int32_t)limit && chain-- > 0)
      {
         const uint8_t *m = win + cpos;
         uint16_t m_end;
         /* Quick reject: a candidate can only beat best_len if the two bytes
          * bracketing the current best both match.  Compared as one 16-bit
          * load, this rejects the vast majority of candidates cheaply. */
         memcpy(&m_end, m + best_len - 1, 2);
         if (m_end != scan_end)
         {
            cpos = prev[cpos & RD_WMASK] - hoff;
            continue;
         }
         {
            /* Compare full SSE2 vectors where available. For the word
             * loop, load a word from each side, XOR, and
             * on a mismatch locate the first differing byte from the low end of
             * the XOR (which corresponds to the first byte in memory order on
             * little-endian; on big-endian we take the high end).  This turns a
             * long match compare into ~max_len/8 iterations instead of max_len.
             * The final load can extend into the reserved word. Clamp
             * the result so bytes past the input never count. */
            const uint8_t *sc  = scan;
            const uint8_t *mp  = m;
            uint32_t l = 0;
#ifdef RD_ADLER_AVX2
            /* Keep short greedy searches inline. Only the bulk lazy
             * parser has both the lookahead and long-match workload. */
            if (!bounded && max_len == RD_MAX_MATCH && s->lazy
                  && s->match_width >= 32)
            {
#ifdef RD_ADLER_AVX512
               if (s->match_width == 64)
                  l = rd_prefix64(sc, mp);
               else
#endif
                  l = rd_prefix32(sc, mp);
               if (l < 256)
                  goto match_done;
            }
#endif
#ifdef RD_MATCH_SSE2
            /* Bound code growth when the full lookahead is constant. */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#pragma GCC unroll 1
#endif
            while (l + 16 <= max_len)
            {
               __m128i a16 = _mm_loadu_si128((const __m128i*)(sc + l));
               __m128i b16 = _mm_loadu_si128((const __m128i*)(mp + l));
               unsigned diff = (unsigned)_mm_movemask_epi8(
                     _mm_cmpeq_epi8(a16, b16)) ^ 0xffffu;
               if (diff)
               {
                  l += (uint32_t)compat_ctz_u64(diff);
                  goto match_done;
               }
               l += 16;
            }
#endif
            while (l < (bounded ? max_len & ~7u : max_len))
            {
               uint64_t a, b, x;
               memcpy(&a, sc + l, 8);
               memcpy(&b, mp + l, 8);
               x = a ^ b;
               if (x != 0)
               {
#if RETRO_IS_BIG_ENDIAN
                  /* first differing byte is the 
                   * most-significant nonzero byte */
                  l += compat_clz_u64(x) >> 3;
#else
                  /* first differing byte is the least-significant 
                   * nonzero byte */
                  l += compat_ctz_u64(x) >> 3;
#endif
                  break;
               }
               l += 8;
            }
            if (l > max_len)
               l = max_len;
            else if (bounded && l == (max_len & ~7u))
               while (l < max_len && sc[l] == mp[l])
                  l++;
#ifdef RD_MATCH_SSE2
match_done:
#endif
            if (l > best_len)
            {
               best_len  = l;
               best_dist = pos - (uint32_t)cpos;
               if (l >= max_len || l >= (uint32_t)s->nice)
                  break;
               memcpy(&scan_end, scan + best_len - 1, 2);
            }
         }
         cpos = prev[cpos & RD_WMASK] - hoff;
      }
   }
   /* best_dist stays 0 until an actual candidate beats best_len; when the
    * caller seeded best_len with a pending match, a zero dist means nothing
    * longer was found, so report no (new) match. */
   if (best_dist != 0 && best_len >= RD_MIN_MATCH)
   {
      *dist_out = best_dist;
      return best_len;
   }
   return 0;
}

/* ------- emit accumulated symbols as one fixed-Huffman block ------- */
/* RFC 1951 section 3.2.6. Each entry packs the reversed canonical
 * code above its four-bit length. The four ranges start at codes
 * 48/8, 400/9, 0/7 and 192/8 respectively. */
static const uint16_t rd_fixed_lit[288] = {
   0x00c8, 0x08c8, 0x04c8, 0x0cc8, 0x02c8, 0x0ac8, 0x06c8, 0x0ec8,
   0x01c8, 0x09c8, 0x05c8, 0x0dc8, 0x03c8, 0x0bc8, 0x07c8, 0x0fc8,
   0x0028, 0x0828, 0x0428, 0x0c28, 0x0228, 0x0a28, 0x0628, 0x0e28,
   0x0128, 0x0928, 0x0528, 0x0d28, 0x0328, 0x0b28, 0x0728, 0x0f28,
   0x00a8, 0x08a8, 0x04a8, 0x0ca8, 0x02a8, 0x0aa8, 0x06a8, 0x0ea8,
   0x01a8, 0x09a8, 0x05a8, 0x0da8, 0x03a8, 0x0ba8, 0x07a8, 0x0fa8,
   0x0068, 0x0868, 0x0468, 0x0c68, 0x0268, 0x0a68, 0x0668, 0x0e68,
   0x0168, 0x0968, 0x0568, 0x0d68, 0x0368, 0x0b68, 0x0768, 0x0f68,
   0x00e8, 0x08e8, 0x04e8, 0x0ce8, 0x02e8, 0x0ae8, 0x06e8, 0x0ee8,
   0x01e8, 0x09e8, 0x05e8, 0x0de8, 0x03e8, 0x0be8, 0x07e8, 0x0fe8,
   0x0018, 0x0818, 0x0418, 0x0c18, 0x0218, 0x0a18, 0x0618, 0x0e18,
   0x0118, 0x0918, 0x0518, 0x0d18, 0x0318, 0x0b18, 0x0718, 0x0f18,
   0x0098, 0x0898, 0x0498, 0x0c98, 0x0298, 0x0a98, 0x0698, 0x0e98,
   0x0198, 0x0998, 0x0598, 0x0d98, 0x0398, 0x0b98, 0x0798, 0x0f98,
   0x0058, 0x0858, 0x0458, 0x0c58, 0x0258, 0x0a58, 0x0658, 0x0e58,
   0x0158, 0x0958, 0x0558, 0x0d58, 0x0358, 0x0b58, 0x0758, 0x0f58,
   0x00d8, 0x08d8, 0x04d8, 0x0cd8, 0x02d8, 0x0ad8, 0x06d8, 0x0ed8,
   0x01d8, 0x09d8, 0x05d8, 0x0dd8, 0x03d8, 0x0bd8, 0x07d8, 0x0fd8,
   0x0139, 0x1139, 0x0939, 0x1939, 0x0539, 0x1539, 0x0d39, 0x1d39,
   0x0339, 0x1339, 0x0b39, 0x1b39, 0x0739, 0x1739, 0x0f39, 0x1f39,
   0x00b9, 0x10b9, 0x08b9, 0x18b9, 0x04b9, 0x14b9, 0x0cb9, 0x1cb9,
   0x02b9, 0x12b9, 0x0ab9, 0x1ab9, 0x06b9, 0x16b9, 0x0eb9, 0x1eb9,
   0x01b9, 0x11b9, 0x09b9, 0x19b9, 0x05b9, 0x15b9, 0x0db9, 0x1db9,
   0x03b9, 0x13b9, 0x0bb9, 0x1bb9, 0x07b9, 0x17b9, 0x0fb9, 0x1fb9,
   0x0079, 0x1079, 0x0879, 0x1879, 0x0479, 0x1479, 0x0c79, 0x1c79,
   0x0279, 0x1279, 0x0a79, 0x1a79, 0x0679, 0x1679, 0x0e79, 0x1e79,
   0x0179, 0x1179, 0x0979, 0x1979, 0x0579, 0x1579, 0x0d79, 0x1d79,
   0x0379, 0x1379, 0x0b79, 0x1b79, 0x0779, 0x1779, 0x0f79, 0x1f79,
   0x00f9, 0x10f9, 0x08f9, 0x18f9, 0x04f9, 0x14f9, 0x0cf9, 0x1cf9,
   0x02f9, 0x12f9, 0x0af9, 0x1af9, 0x06f9, 0x16f9, 0x0ef9, 0x1ef9,
   0x01f9, 0x11f9, 0x09f9, 0x19f9, 0x05f9, 0x15f9, 0x0df9, 0x1df9,
   0x03f9, 0x13f9, 0x0bf9, 0x1bf9, 0x07f9, 0x17f9, 0x0ff9, 0x1ff9,
   0x0007, 0x0407, 0x0207, 0x0607, 0x0107, 0x0507, 0x0307, 0x0707,
   0x0087, 0x0487, 0x0287, 0x0687, 0x0187, 0x0587, 0x0387, 0x0787,
   0x0047, 0x0447, 0x0247, 0x0647, 0x0147, 0x0547, 0x0347, 0x0747,
   0x0038, 0x0838, 0x0438, 0x0c38, 0x0238, 0x0a38, 0x0638, 0x0e38
};

static const uint8_t rd_fixed_dist[30] = {
   0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30,
   1, 17, 9, 25, 5, 21, 13, 29, 3, 19, 11, 27, 7, 23
};

static INLINE void rd_put_fixed(struct rdeflate *s, unsigned sym)
{
   unsigned entry = rd_fixed_lit[sym];
   rd_putbits(s, entry >> 4, entry & 15);
}

static void rd_emit_sym_fixed(struct rdeflate *s, const struct rd_sym *y)
{
   if (y->dist == 0)
      rd_put_fixed(s, y->value);
   else
   {
      int ls = rd_len_sym(y->value);
      int lc = 257 + ls;
      int ds = rd_dist_sym(y->dist);
      rd_put_fixed(s, lc);
      if (rd_len_extra[ls])
         rd_putbits(s, y->value - rd_len_base[ls], rd_len_extra[ls]);
      rd_putbits(s, rd_fixed_dist[ds], 5);
      if (rd_dist_extra[ds])
         rd_putbits(s, y->dist - rd_dist_base[ds], rd_dist_extra[ds]);
   }
}

/* Emit the accumulated block using fixed Huffman.  Suspendable via
 * emit_phase / sym_cursor.  Phases:
 *   0 = write block header (BFINAL + BTYPE=01)
 *   1 = write symbols[sym_cursor..]
 *   2 = write end-of-block (256)
 *   3 = done
 */
static int rd_emit_block_fixed(struct rdeflate *s)
{
   if (s->emit_phase == 0)
   {
      rd_putbits(s, (uint32_t)(s->block_final ? 1 : 0), 1);
      rd_putbits(s, 1, 2);   /* BTYPE = 01 fixed */
      s->sym_cursor = 0;
      s->emit_phase = 1;
   }
   if (s->emit_phase == 1)
   {
      if (!rd_flush_bytes(s))
         return 0;
      /* Each symbol emits at most ~48 bits (6 bytes); keeping a 6-byte
       * output margin lets us emit and drain without per-byte bounds checks.
       * When the margin is gone, fall back to the careful path so we can
       * suspend cleanly at a symbol boundary. */
      while (s->sym_cursor < s->nsyms)
      {
         rd_emit_sym_fixed(s, &s->syms[s->sym_cursor]);
         s->sym_cursor++;
         if (s->out_size - s->out_pos >= 6)
            rd_drain_fast(s);
         else if (s->bitcnt >= 16 && !rd_flush_bytes(s))
            return 0;
      }
      s->emit_phase = 2;
   }
   if (s->emit_phase == 2)
   {
      if (!rd_flush_bytes(s)) /* Drain last symbol */
         return 0;   
      rd_put_fixed(s, 256);
      s->emit_phase = 3;
   }
   if (s->emit_phase == 3)
   {
      if (!rd_flush_bytes(s)) /* drain EOB */
         return 0;
      s->emit_phase = 4;                  /* done sentinel */
   }
   return 1;
}

/* per-level match-finder tuning: {good, lazy, nice, chain}.  Mirrors the
 * shape of zlib's table (not the exact values). level 0 = store only. */
static void rd_set_level(struct rdeflate *s)
{
   switch (s->level <= 0 ? 0 : (s->level > 9 ? 9 : s->level))
   {
      case 0: s->good=0;  s->lazy=0;   s->nice=0;   s->chain=0;    break;
      case 1: s->good=4;  s->lazy=0;   s->nice=8;   s->chain=4;    break;
      case 2: s->good=4;  s->lazy=0;   s->nice=16;  s->chain=8;    break;
      case 3: s->good=4;  s->lazy=0;   s->nice=24;  s->chain=16;   break;
      case 4: s->good=4;  s->lazy=4;   s->nice=16;  s->chain=16;   break;
      case 5: s->good=8;  s->lazy=16;  s->nice=32;  s->chain=32;   break;
      case 6: s->good=8;  s->lazy=16;  s->nice=128; s->chain=128;  break;
      case 7: s->good=8;  s->lazy=32;  s->nice=128; s->chain=256;  break;
      case 8: s->good=32; s->lazy=128; s->nice=258; s->chain=512; break;
      default:s->good=32; s->lazy=258; s->nice=258; s->chain=4096; break;
   }
}

/* record a literal / match into the current block's symbol buffer */
/* fixed-Huffman code length for a literal/length symbol index (RFC 1951). */
static INLINE uint32_t rd_fixed_litlen_bits(int sym)
{
   if (sym < 144)
      return 8;
   if (sym < 256)
      return 9;
   if (sym < 280)
      return 7;
   return 8;
}
static void rd_record_match(struct rdeflate *s, uint32_t len, uint32_t dist)
{
   int ls = rd_len_sym(len);
   int ds = rd_dist_sym(dist);
   struct rd_sym *y = &s->syms[s->nsyms++];
   y->dist = (uint16_t)dist; y->value = (uint16_t)len;
   s->freq_lit[257 + ls]++;
   s->freq_dist[ds]++;
   /* fixed table: length codes 257..279 are 7 bits, 280..287 are 8 bits;
    * distance codes are always 5 bits.  Add the extra bits too. */
   s->fixed_bits_acc += rd_fixed_litlen_bits(257 + ls) + rd_len_extra[ls]
                      + 5u + rd_dist_extra[ds];
}

void rdeflate_set_in(void *data, const uint8_t *in, size_t size)
{
   struct rdeflate *s = (struct rdeflate*)data;
   s->in = in; s->in_size = size; s->in_pos = 0;
}
void rdeflate_set_out(void *data, uint8_t *out, size_t size)
{
   struct rdeflate *s = (struct rdeflate*)data;
   s->out = out; s->out_size = size; s->out_pos = 0;
}
/* tell the encoder no more input will follow after the current buffer */
void rdeflate_finish(void *data)
{
   struct rdeflate *s = (struct rdeflate*)data;
   s->final_in = 1;
}

/* write out everything taken so far, ending on a byte boundary */
void rdeflate_flush(void *data)
{
   struct rdeflate *s = (struct rdeflate*)data;
   if (!s->flush_req)
      s->flush_req = 1;
}

/* ------- the parser: consume win[block_start..win_len) into symbols ------- */
/* Fills the symbol buffer using greedy/lazy matching.  Leaves s->pos at the
 * first unprocessed byte.  Stops early if the symbol buffer is near full.
 * Stop starting matches at limit but keep the full lookahead so a
 * match crossing into the tail still gets its original length. Inline
 * both loops so the bounded flag folds away in the bulk parser. */
#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static INLINE void rd_parse_until(struct rdeflate *s, uint32_t limit, int bounded)
{
   uint32_t end = s->win_len;
   if (s->level == 0)
   {
      /* Stored blocks emit raw window bytes. Keep the same block
       * boundaries without building symbols or counting literals. */
      uint32_t room = RD_BLOCK_SYMS - 2 - s->nsyms;
      uint32_t n = end - s->pos;
      if (n > room)
         n = room;
      s->pos   += n;
      s->nsyms += n;
      return;
   }

   /* Lazy matching, modeled on the classic zlib deflate_slow structure.
    * match_available means we have a pending literal (prev byte) whose fate
    * depends on whether the next position yields a longer match.
    *
    * The parse state lives in locals for the loop and goes back to the
    * struct when it ends.  Held in the struct, every store into the
    * symbol buffer or the frequency table could - as far as the
    * compiler can tell - have changed pos, nsyms or the pending match,
    * so each was reloaded after every symbol: on noisy input, where
    * nearly every position is a literal, that was a good part of the
    * per-byte cost.  Nothing called from the loop reads them: the match
    * finder takes the position as an argument and the insert paths
    * only touch win, head and prev. */
   {
      uint32_t       pos       = s->pos;
      uint32_t       nsyms     = s->nsyms;
      uint32_t       fbits     = s->fixed_bits_acc;
      int            have_prev = s->have_prev;
      uint32_t       prev_len  = s->prev_len;
      uint32_t       prev_dist = s->prev_dist;
      uint32_t       prev_lit  = s->prev_lit;
      const uint32_t nice      = (uint32_t)s->nice;
      const uint32_t lazy      = (uint32_t)s->lazy;
      const uint8_t *win       = s->view;
      struct rd_sym *syms      = s->syms;
      uint16_t      *freq_lit  = s->freq_lit;
      /* Pipeline the next literal's hash with the current search.
       * Even a maximum match leaves a full readable key because
       * the bulk loop runs only with RD_MAX_MATCH + 7 lookahead. */
      uint32_t hash = bounded ? 0 : rd_hash(s, win + pos);

/* Record a literal against the local counters. */
#define RD_PARSE_LIT(c) do { \
      uint8_t        c_ = (uint8_t)(c); \
      struct rd_sym *y_ = &syms[nsyms++]; \
      y_->value = c_; y_->dist = 0; \
      freq_lit[c_]++; \
      fbits += (c_ < 144) ? 8u : 9u; \
   } while (0)
/* rd_record_match() reads and updates nsyms and the bit count in the
 * struct; hand them over and take them back */
#define RD_PARSE_MATCH(l, d) do { \
      s->nsyms = nsyms; s->fixed_bits_acc = fbits; \
      rd_record_match(s, (l), (d)); \
      nsyms = s->nsyms; fbits = s->fixed_bits_acc; \
   } while (0)

      /* Full lookahead lets the greedy parser skip the length cap and
       * insert match interiors without any end-of-window checks. */
      if (!bounded && !lazy)
      {
         while (pos < limit && nsyms < RD_BLOCK_SYMS - 2)
         {
            uint32_t mdist = 0;
            int32_t first = rd_link_hash(s, pos, hash);
            uint32_t mlen;
            hash = rd_hash(s, win + pos + 1);
            mlen = first < 0 ? 0 : rd_longest_match(s, pos,
                  first, RD_MAX_MATCH, RD_MIN_MATCH - 1, &mdist, 0);
            if (!mlen)
            {
               RD_PARSE_LIT(win[pos]);
               pos++;
            }
            else
            {
               RD_PARSE_MATCH(mlen, mdist);
               rd_insert_run(s, pos + 1, pos + (mlen > 32 ? 8 : mlen));
               pos += mlen;
               hash = rd_hash(s, win + pos);
            }
         }
         s->pos = pos;
         s->nsyms = nsyms;
         s->fixed_bits_acc = fbits;
         return;
      }

      while (pos < limit)
      {
         uint32_t max_len;
         uint32_t mlen = 0, mdist = 0;

         if (nsyms >= RD_BLOCK_SYMS - 2)
            break;

         max_len = bounded ? end - pos : RD_MAX_MATCH;
         if (max_len > RD_MAX_MATCH) max_len = RD_MAX_MATCH;

         /* insert the current position into the hash chain and find a match */
         if (max_len >= RD_MIN_MATCH)
         {
            int32_t first = bounded ? rd_insert(s, pos, 1)
                  : rd_link_hash(s, pos, hash);
            if (!bounded)
               hash = rd_hash(s, win + pos + 1);
            /* When a match is pending from the previous byte, only a strictly
             * longer match here matters -- start the search bar at prev_len. */
            if (first >= 0)
               mlen = rd_longest_match(s, pos, first, max_len,
                     have_prev ? prev_len : (uint32_t)(RD_MIN_MATCH - 1),
                     &mdist, bounded);
         }

         /* No pending or current match is the common literal path. */
         if (!(have_prev | mlen))
         {
            RD_PARSE_LIT(win[pos]);
            pos++;
         }
         else if (have_prev)
         {
            /* a match (prev_len/prev_dist) was found at pos-1 and deferred */
            if (mlen > prev_len)
            {
               /* longer match here: emit pos-1 as literal, defer this one */
               RD_PARSE_LIT(prev_lit);
               prev_len  = mlen;
               prev_dist = mdist;
               prev_lit  = win[pos];
               pos++;
            }
            else
            {
               /* take the deferred match at pos-1 */
               uint32_t stop;
               have_prev = 0;
               RD_PARSE_MATCH(prev_len, prev_dist);
               /* insert the interior positions the match covers.  pos-1 is
                * already inserted; pos is already inserted (this iteration).
                * Insert pos+1 .. (pos-1)+plen-1. */
               stop = (pos - 1) + prev_len;
               rd_insert_range(s, pos + 1, rd_insert_end(stop, end), bounded);
               pos = stop;
               if (!bounded)
                  hash = rd_hash(s, win + pos);
            }
         }
         else
         {
            if (mlen >= nice || lazy == 0 || mlen > lazy)
            {
               /* strong enough: take immediately */
               uint32_t stop;
               RD_PARSE_MATCH(mlen, mdist);
               stop = pos + mlen;
               /* Preserve the greedy loop's insertion limit for long matches. */
               if (lazy && mdist <= 8 && mlen >= 32)
                  rd_insert_repeat(s, pos, stop, mdist, bounded);
               else
                  rd_insert_range(s, pos + 1, rd_insert_end(
                        !lazy && mlen > 32 ? pos + 8 : stop, end), bounded);
               pos = stop;
               if (!bounded)
                  hash = rd_hash(s, win + pos);
            }
            else
            {
               /* defer one byte for lazy evaluation */
               have_prev = 1;
               prev_len  = mlen;
               prev_dist = mdist;
               prev_lit  = win[pos];
               pos++;
            }
         }
      }
#undef RD_PARSE_LIT
#undef RD_PARSE_MATCH

      s->pos            = pos;
      s->nsyms          = nsyms;
      s->fixed_bits_acc = fbits;
      s->have_prev      = have_prev;
      s->prev_len       = prev_len;
      s->prev_dist      = prev_dist;
      s->prev_lit       = prev_lit;
   }

   /* flush a deferred match/literal at true end of input, or at a sync
    * flush once all the input given so far is in */
   if ((s->final_in || (s->flush_req && s->in_pos >= s->in_size))
       && s->pos >= end && s->have_prev
       && s->nsyms < RD_BLOCK_SYMS - 2)
   {
      s->have_prev = 0;
      rd_record_match(s, s->prev_len, s->prev_dist);
   }
}

/* Keep the shared bounded loop out of the bulk parser. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void rd_parse_tail(struct rdeflate *s)
{
   rd_parse_until(s, s->win_len, 1);
}

/* ------- stored (uncompressed) block emitter ------- */
/* Emits win[block_start .. pos) as one or more stored blocks. Suspendable. */
static int rd_emit_block_stored(struct rdeflate *s)
{
   /* phase 0: header+LEN/NLEN, phase 1: raw bytes */
   uint32_t total = s->pos - s->block_start;
   if (s->emit_phase == 0)
   {
      uint32_t len = total;
      if (len > 65535) len = 65535;
      rd_putbits(s, (uint32_t)(s->block_final && len == total ? 1 : 0), 1);
      rd_putbits(s, 0, 2);       /* BTYPE=00 */
      /* pad to a byte boundary (bits, no flush needed for correctness) */
      if (s->bitcnt & 7)
         rd_putbits(s, 0, 8 - (s->bitcnt & 7));
      rd_putbits(s, len & 0xff, 8);
      rd_putbits(s, (len >> 8) & 0xff, 8);
      rd_putbits(s, (~len) & 0xff, 8);
      rd_putbits(s, ((~len) >> 8) & 0xff, 8);
      s->sym_cursor = s->block_start;           /* reuse cursor as byte idx */
      s->trailer_cursor = (int)len;             /* bytes left in this block  */
      s->emit_phase = 1;
   }
   if (s->emit_phase == 1)
   {
      /* drain the buffered header bytes before copying raw data */
      if (!rd_flush_bytes(s))
         return 0;
      s->emit_phase = 2;
   }
   if (s->emit_phase == 2)
   {
      /* The raw bytes go out in runs as long as the output has room
       * for, not a byte at a time: incompressible data - noise, video
       * frames, already-compressed members - is stored, and every byte
       * of it passed through here. */
      while (s->trailer_cursor > 0)
      {
         size_t n;
         if (s->out_pos >= s->out_size)
            return 0;
         n = s->out_size - s->out_pos;
         if (n > (size_t)s->trailer_cursor)
            n = (size_t)s->trailer_cursor;
         memcpy(s->out + s->out_pos, s->view + s->sym_cursor, n);
         s->out_pos        += n;
         s->sym_cursor     += (uint32_t)n;
         s->trailer_cursor -= (int)n;
      }
      s->emit_phase = 3;
   }
   return 1;
}

/* ------- length-limited Huffman code lengths -------
 * Optimal prefix-code lengths for the given frequencies, capped at max_bits,
 * always yielding a complete (Kraft-exact) code.  Builds a Huffman tree by
 * repeated lowest-weight sibling merges, reads off depths, then repairs any
 * over-long codes with a Kraft-sum redistribution. */
static uint32_t rd_gen_lengths(struct rdeflate *s,
      const uint16_t *freq, int n, int max_bits,
      uint8_t *lengths_out)
{
   uint16_t *idx = s->gl_idx[0];
   uint16_t *fr  = s->gl_nodes[0];
   uint16_t *lc  = s->gl_nodes[1];
   uint32_t all = 0, cost = 0;
   int      m = 0;
   int      i;

   for (i = 0; i < n; i++)
      lengths_out[i] = 0;
   for (i = 0; i < n; i++)
      if (freq[i])
      {
         all |= freq[i];
         idx[m] = (uint16_t)i;
         fr[m++] = freq[i];
      }

   if (m == 0)
      return 0;
   if (m == 1)
   {
      lengths_out[idx[0]] = 1;
      return fr[0];
   }

   /* Sort symbols by frequency ascending, ties in symbol order.  The
    * symbols arrive in symbol order, so any stable sort gives that.
    * A few symbols sort fastest by insertion; a full alphabet - every
    * literal of a noisy block - took ~m*m/4 moves that way, so it goes
    * by a stable byte-wise radix sort instead, one pass per byte the
    * largest frequency uses (one or two, as a block holds at most
    * RD_BLOCK_SYMS symbols). */
   if (m <= 48)
   {
      for (i = 1; i < m; i++)
      {
         uint16_t ti = idx[i];
         uint16_t tf = fr[i];
         int      j  = i - 1;
         while (j >= 0 && fr[j] > tf)
         {
            fr[j + 1]  = fr[j];
            idx[j + 1] = idx[j];
            j--;
         }
         fr[j + 1]  = tf;
         idx[j + 1] = ti;
      }
   }
   else
   {
      uint16_t *df = lc;
      uint16_t *di = s->gl_idx[1];
      unsigned shift = 0;
      do
      {
         unsigned cnt[256];
         unsigned sum = 0;
         uint16_t *tmp;
         for (i = 0; i < 256; i++)
            cnt[i] = 0;
         for (i = 0; i < m; i++)
            cnt[(fr[i] >> shift) & 0xFF]++;
         for (i = 0; i < 256; i++)
         {
            unsigned c = cnt[i];
            cnt[i]     = sum;
            sum       += c;
         }
         for (i = 0; i < m; i++)
         {
            unsigned d = cnt[(fr[i] >> shift) & 0xFF]++;
            df[d]      = fr[i];
            di[d]      = idx[i];
         }
         tmp = fr; fr = df; df = tmp;
         tmp = idx; idx = di; di = tmp;
         shift += 8;
      } while (all >> shift);
      lc = df;
   }

   /* Build the Huffman tree with the two-queue method.  The previous
    * revision kept one sorted array of live nodes and, for each of
    * the m-1 merges, scanned it for the insertion point and shifted
    * the tail up - O(m^2) overall, and the dominant cost of
    * compressing data that compresses well, where blocks are short
    * and the tables are rebuilt often (36% of level-1 instructions
    * on a savestate-like corpus).
    *
    * No search is needed: the leaves are already sorted ascending
    * above, and merges produce internal nodes in nondecreasing
    * weight order too, so two FIFOs - leaves and internal nodes -
    * always hold the global minimum at one of their two fronts.
    * Each merge is then O(1) and the build is O(m).  Internal nodes
    * are allocated at indices >= m in creation order, so a parent's
    * index always exceeds both children's; walking nodes downward
    * once assigns every depth without the per-leaf parent-chain
    * walk the old code did. */
   {
      int lq = 0, iq = m, node_used = m;
      /* Leaves already occupy fr[0..m). Append the internal queue
       * and record just one parent per child. */

      while ((m - lq) + (node_used - iq) > 1)
      {
         int x, y, nd;
         if (lq < m && (iq >= node_used || fr[lq] <= fr[iq]))
            x = lq++;
         else
            x = iq++;
         if (lq < m && (iq >= node_used || fr[lq] <= fr[iq]))
            y = lq++;
         else
            y = iq++;
         nd = node_used++;
         fr[nd] = (uint16_t)(fr[x] + fr[y]);
         lc[x] = lc[y] = (uint16_t)nd;
      }

      /* Parents come after their children. Replace links with depths
       * from the root down, leaving leaf lengths in the first m slots. */
      lc[node_used - 1] = 0;
      for (i = node_used - 2; i >= 0; i--)
         lc[i] = (uint16_t)(lc[lc[i]] + 1);
   }

   /* enforce max_bits via Kraft-sum redistribution */
   {
      for (i = 0; i < m && lc[i] <= max_bits; i++) { }
      if (i < m)
      {
         int bl[16] = {0};
         uint32_t one   = 1u << max_bits;
         uint32_t kraft = 0;
         for (i = 0; i < m; i++)
         {
            if (lc[i] > max_bits)
               lc[i] = max_bits;
            bl[lc[i]]++;
            kraft += one >> lc[i];
         }
         while (kraft > one)
         {
            int l2 = max_bits - 1;
            while (l2 > 0 && bl[l2] == 0)
               l2--;
            if (l2 == 0)
               break;
            bl[l2]--; bl[l2 + 1]++;
            for (i = 0; i < m; i++)
               if (lc[i] == l2) { lc[i] = l2 + 1; break; }
            kraft -= one >> (l2 + 1);
         }
         while (kraft < one)
         {
            int l2 = max_bits;
            while (l2 > 0 && bl[l2] == 0) l2--;
            if (l2 == 0)
               break;
            for (i = 0; i < m; i++)
               if (lc[i] == l2) { lc[i] = l2 - 1; break; }
            bl[l2]--; bl[l2 - 1]++;
            kraft += one >> l2;
         }
      }
   }

   /* The sorted leaf weights are still live. Count encoded bits as
    * lengths are scattered, without scanning unused symbols again. */
   for (i = 0; i < m; i++)
   {
      lengths_out[idx[i]] = (uint8_t)lc[i];
      cost += (uint32_t)fr[i] * lc[i];
   }
   return cost;
}

/* order in which CL code lengths are written (RFC 1951 3.2.7) */
static const uint8_t rd_clc_order[19] = {
   16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };

/* RLE-encode the concatenated lit(hlit) + dist(hdist) code lengths into the
 * code-length alphabet (0-15 literal, 16=copy prev 3-6, 17=zero 3-10,
 * 18=zero 11-138).  Fills dyn_rle / dyn_rle_extra, sets dyn_rle_n, and
 * accumulates CL-symbol frequencies. */
static void rd_rle_lengths(struct rdeflate *s, uint16_t *cl_freq)
{
   const uint8_t *lens = s->dyn_lit_len;
   int base = 0, end = s->dyn_hlit;
   int total = s->dyn_hlit + s->dyn_hdist;
   int i = 0, n = 0;
   int k;
   for (k = 0; k < 19; k++) cl_freq[k] = 0;

   while (i < total)
   {
      int len, run = 1;
      len = lens[i - base];
      while (i + run < end && lens[i + run - base] == len)
         run++;
      /* Runs can cross the literal/distance boundary. */
      if (i + run == end && end < total)
      {
         base = end;
         end = total;
         lens = s->dyn_dist_len;
         while (i + run < end && lens[i + run - base] == len)
            run++;
      }
      if (len == 0)
      {
         while (run >= 11)
         {
            int rep = run > 138 ? 138 : run;
            s->dyn_rle[n] = 18; s->dyn_rle_extra[n] = (uint8_t)(rep - 11); n++;
            cl_freq[18]++;
            run -= rep; i += rep;
         }
         while (run >= 3)
         {
            int rep = run > 10 ? 10 : run;
            s->dyn_rle[n] = 17; s->dyn_rle_extra[n] = (uint8_t)(rep - 3); n++;
            cl_freq[17]++;
            run -= rep; i += rep;
         }
         while (run > 0)
         {
            s->dyn_rle[n] = 0; s->dyn_rle_extra[n] = 0; n++;
            cl_freq[0]++;
            run--; i++;
         }
      }
      else
      {
         /* emit the literal length once, then 16-repeats for the rest */
         s->dyn_rle[n] = (uint8_t)len; s->dyn_rle_extra[n] = 0; n++;
         cl_freq[len]++;
         run--; i++;
         while (run >= 3)
         {
            int rep = run > 6 ? 6 : run;
            s->dyn_rle[n] = 16; s->dyn_rle_extra[n] = (uint8_t)(rep - 3); n++;
            cl_freq[16]++;
            run -= rep; i += rep;
         }
         while (run > 0)
         {
            s->dyn_rle[n] = (uint8_t)len; s->dyn_rle_extra[n] = 0; n++;
            cl_freq[len]++;
            run--; i++;
         }
      }
   }
   s->dyn_rle_n = n;
}

/* Build the dynamic Huffman lengths from the block's symbol frequencies.
 * Returns the estimated size in bits of a dynamic block (for the chooser). */
static uint32_t rd_build_dynamic(struct rdeflate *s)
{
   uint16_t cl_freq[19];
   int i, maxlit, maxdist;
   uint32_t bits = 0;

   /* the end-of-block symbol (256) always occurs once */
   s->freq_lit[256]++;

   bits += rd_gen_lengths(s, s->freq_lit, 286, 15, s->dyn_lit_len);
   bits += rd_gen_lengths(s, s->freq_dist, 30, 15, s->dyn_dist_len);

   /* hlit: number of lit/len codes (257..286); hdist: dist codes (1..30) */
   maxlit = 285;
   while (maxlit > 256 && s->dyn_lit_len[maxlit] == 0) maxlit--;
   s->dyn_hlit = maxlit + 1;

   maxdist = 29;
   while (maxdist > 0 && s->dyn_dist_len[maxdist] == 0) maxdist--;
   /* at least one distance code must be present */
   s->dyn_hdist = maxdist + 1;

   rd_rle_lengths(s, cl_freq);
   bits += rd_gen_lengths(s, cl_freq, 19, 7, s->dyn_cl_len);

   /* hclen: number of CL code lengths present (in clc_order), min 4 */
   s->dyn_hclen = 19;
   while (s->dyn_hclen > 4 && s->dyn_cl_len[rd_clc_order[s->dyn_hclen - 1]] == 0)
      s->dyn_hclen--;

   /* estimate size in bits: header + CL lengths + RLE stream + data */
   bits += 3 + 5 + 5 + 4;             /* BFINAL,BTYPE,HLIT,HDIST,HCLEN(=14) */
   bits += 3 * s->dyn_hclen;
   /* Extra bits are independent of the Huffman code lengths. */
   bits += 2 * cl_freq[16] + 3 * cl_freq[17] + 7 * cl_freq[18];
   for (i = 257; i < s->dyn_hlit; i++)
      bits += (uint32_t)s->freq_lit[i] * rd_len_extra[i - 257];
   for (i = 0; i < s->dyn_hdist; i++)
      bits += (uint32_t)s->freq_dist[i] * rd_dist_extra[i];
   return bits;
}

/* emit one symbol using the dynamic tables */
static void rd_emit_sym_dynamic(struct rdeflate *s, const struct rd_sym *y)
{
   if (y->dist == 0)
   {
      rd_putbits(s, s->dyn_lit_code[y->value], s->dyn_lit_len[y->value]);
      return;
   }
   {
      int ls = rd_len_sym(y->value);
      int lc = 257 + ls;
      int ds = rd_dist_sym(y->dist);
      rd_putbits(s, s->dyn_lit_code[lc], s->dyn_lit_len[lc]);
      if (rd_len_extra[ls])
         rd_putbits(s, y->value - rd_len_base[ls], rd_len_extra[ls]);
      rd_putbits(s, s->dyn_dist_code[ds], s->dyn_dist_len[ds]);
      if (rd_dist_extra[ds])
         rd_putbits(s, y->dist - rd_dist_base[ds], rd_dist_extra[ds]);
   }
}

/* Emit the dynamic block. Phases:
 * 0 hdr, 1 HLIT/HDIST/HCLEN, 2 CL lengths, 3 RLE stream, 4 symbols, 5 EOB */
static int rd_emit_block_dynamic(struct rdeflate *s)
{
   if (s->emit_phase == 0)
   {
      rd_putbits(s, (uint32_t)(s->block_final ? 1 : 0), 1);
      rd_putbits(s, 2, 2);    /* BTYPE=10 dynamic */
      rd_putbits(s, (uint32_t)(s->dyn_hlit - 257), 5);
      rd_putbits(s, (uint32_t)(s->dyn_hdist - 1), 5);
      rd_putbits(s, (uint32_t)(s->dyn_hclen - 4), 4);
      s->sym_cursor = 0;
      s->emit_phase = 2;
   }
   if (s->emit_phase == 2)
   {
      if (!rd_flush_bytes(s))
         return 0;
      /* All 19 three-bit lengths fit alongside at most seven bits. */
      while (s->sym_cursor < (uint32_t)s->dyn_hclen)
      {
         rd_putbits(s, s->dyn_cl_len[rd_clc_order[s->sym_cursor]], 3);
         s->sym_cursor++;
      }
      s->sym_cursor = 0;
      s->emit_phase = 3;
   }
   if (s->emit_phase == 3)
   {
      if (!rd_flush_bytes(s))
         return 0;
      while (s->sym_cursor < (uint32_t)s->dyn_rle_n)
      {
         int sym = s->dyn_rle[s->sym_cursor];
         rd_putbits(s, s->dyn_cl_code[sym], s->dyn_cl_len[sym]);
         if (sym == 16)
            rd_putbits(s, s->dyn_rle_extra[s->sym_cursor], 2);
         else if (sym == 17)
            rd_putbits(s, s->dyn_rle_extra[s->sym_cursor], 3);
         else if (sym == 18)
            rd_putbits(s, s->dyn_rle_extra[s->sym_cursor], 7);
         s->sym_cursor++;
         /* A repeat needs at most seven code bits and seven extra. */
         if (s->bitcnt >= 48 && !rd_flush_bytes(s))
            return 0;
      }
      s->sym_cursor = 0;
      s->emit_phase = 4;
   }
   if (s->emit_phase == 4)
   {
      if (!rd_flush_bytes(s))
         return 0;
      while (s->sym_cursor < s->nsyms)
      {
         rd_emit_sym_dynamic(s, &s->syms[s->sym_cursor]);
         s->sym_cursor++;
         if (s->out_size - s->out_pos >= 6)
            rd_drain_fast(s);
         else if (s->bitcnt >= 16 && !rd_flush_bytes(s))
            return 0;
      }
      rd_putbits(s, s->dyn_lit_code[256], s->dyn_lit_len[256]);
      s->emit_phase = 6;
   }
   if (s->emit_phase == 6)
   {
      if (!rd_flush_bytes(s))
         return 0;   /* drain EOB */
      s->emit_phase = 7;
   }
   return 1;
}

/* placeholder: implemented incrementally */
static void rd_configure(struct rdeflate *s, int level, int window_bits)
{
   s->level   = level;
   /* Same window_bits convention as the decoder: >= 16 selects gzip.
    * Auto-detect has no meaning when writing, so it is treated as gzip -
    * the container a caller passing 47 to zlib would have got. */
   s->wrap    = rinf_wrap_from_bits(window_bits);
   if (s->wrap == RINF_WRAP_AUTO)
      s->wrap = RINF_WRAP_GZIP;
   s->wrapped = (s->wrap != RINF_WRAP_RAW);
   /* The window's size is in window_bits as zlib reads it: |bits| for
    * raw and zlib, bits - 16 for gzip, 8..15; 0 and 32..47 mean the
    * whole window. A match never reaches further back than that, so
    * the stream decodes with a window that small (qcow2 clusters are
    * written with 4K, -12). */
   {
      int bits = window_bits < 0 ? -window_bits : window_bits;
      if (bits >= 32)
         bits = 15;
      else if (bits >= 16)
         bits -= 16;
      if (bits == 0)
         bits = 15;
      if (bits < 8)
         bits = 8;
      if (bits > 15)
         bits = 15;
      s->max_dist = 1u << bits;
      s->cmf      = (uint8_t)(0x08 | ((bits - 8) << 4));
   }
   s->crc     = encoding_crc32(0, NULL, 0);
   s->total_in = 0;
   s->adler   = 1;
   rd_set_level(s);
}

static void rd_checksum_input(struct rdeflate *s, size_t n)
{
   if (s->wrap == RINF_WRAP_ZLIB)
      s->adler = rd_adler32_update(s->adler, s->in + s->in_pos, n);
   else if (s->wrap == RINF_WRAP_GZIP)
   {
      s->crc      = encoding_crc32(s->crc, s->in + s->in_pos, n);
      s->total_in += (uint32_t)n;
   }
}

/* Level zero has no history. Borrow complete blocks only while the
 * entire header and payload fit in this call's output. The regular
 * window owns any remainder across suspension or a change of input. */
static void rd_store_direct(struct rdeflate *s)
{
   size_t left = s->in_size - s->in_pos;
   size_t room = s->out_size - s->out_pos;
   while (left && (left >= RD_BLOCK_SYMS - 2 || s->final_in))
   {
      size_t n = left < RD_BLOCK_SYMS - 2 ? left : RD_BLOCK_SYMS - 2;
      uint8_t *dst;
      if (room < n + 5)
         break;
      dst = s->out + s->out_pos;
      dst[0] = (uint8_t)(s->final_in && n == left);
      retro_set_unaligned_16le(dst + 1, (uint16_t)n);
      retro_set_unaligned_16le(dst + 3, (uint16_t)~n);
      memcpy(dst + 5, s->in + s->in_pos, n);
      rd_checksum_input(s, n);
      s->in_pos += n;
      s->out_pos += n + 5;
      room -= n + 5;
      left -= n;
      if (!left && s->final_in)
         s->emit_phase = 10;
   }
}

static void rd_own_window(struct rdeflate *s)
{
   if (s->view != s->win)
   {
      /* After block selection only stored bytes and future matches
       * need the input. Preserve an undecided block in full. */
      uint32_t start = s->block_start;
      if (s->emitting)
         start = s->use_stored ? s->sym_cursor : s->pos;
      if (!s->block_final)
      {
         uint32_t history = s->pos > s->max_dist ? s->pos - s->max_dist : 0;
         if (history < start)
            start = history;
      }
      if (start < s->win_len)
         memcpy(s->win + start, s->view + start, s->win_len - start);
      s->view = s->win;
   }
}

static void rd_fill_window(struct rdeflate *s)
{
   if (s->in_pos < s->in_size && s->win_len < RD_WIN_CAP)
   {
      size_t n = s->in_size - s->in_pos;
      if (n > RD_WIN_CAP - s->win_len)
         n = RD_WIN_CAP - s->win_len;
      /* A final span can stay borrowed through the trailer. On a
       * non-final call prefer copying short input directly into its
       * persistent window instead of materializing it on return. */
      if (s->level && (s->final_in || s->in_size - s->in_pos > RD_WIN_CAP)
            && (!s->win_len || s->view != s->win))
      {
         if (!s->win_len)
            s->view = s->in + s->in_pos;
      }
      else
      {
         rd_own_window(s);
         memcpy(s->win + s->win_len, s->in + s->in_pos, n);
      }
      rd_checksum_input(s, n);
      s->win_len += (uint32_t)n;
      s->in_pos  += n;
   }
}

void *rdeflate_alloc_with_tail(size_t bytes, void **tail)
{
   struct rdeflate *s;
   if (bytes > (size_t)-1 - sizeof(*s))
      return NULL;
   s = (struct rdeflate*)calloc(1, sizeof(*s) + bytes);
   if (!s)
      return NULL;
   if (tail)
      *tail = s + 1;
   s->view = s->win;
#ifdef RD_ADLER_AVX2
   s->match_width = (uint8_t)rd_adler_widest();
#endif
#if defined(RD_CRC32_HASH_RUNTIME)
   s->use_crc_hash = (cpu_features_get() & RETRO_SIMD_SSE42) ? 1 : 0;
#endif
   /* head[]/prev[] need no initialisation: calloc's zeroes already
    * mean "empty chain" (see rd_insert). */
   s->hoff = 1;
   return s;
}

void *rdeflate_new(int level, int window_bits)
{
   struct rdeflate *s = (struct rdeflate*)rdeflate_alloc_with_tail(0, NULL);
   if (s)
      rd_configure(s, level, window_bits);
   return s;
}

void rdeflate_reset(void *data, int level, int window_bits)
{
   struct rdeflate *s = (struct rdeflate*)data;
   if (!s)
      return;

   /* Every stored link is at most hoff plus a position in win.
    * Advance beyond all of them so old chains terminate immediately.
    * Clear both tables only when the offset needs rebasing. */
   if (s->hoff + (int32_t)RD_WIN_CAP > RD_HOFF_REBASE)
   {
      memset(s->head, 0, sizeof(s->head));
      memset(s->prev, 0, sizeof(s->prev));
      s->hoff = 1;
   }
   else
      s->hoff += (int32_t)RD_WIN_CAP;

   s->win_len = s->pos = s->block_start = 0;
   /* Clear the per-stream counters, frequencies, bit writer and
    * buffer bindings. Keep the CPU choice.
    * Symbols and dynamic tables are rebuilt before use. */
   memset((uint8_t*)s + offsetof(struct rdeflate, nsyms), 0,
         offsetof(struct rdeflate, dyn_lit_len) - offsetof(struct rdeflate, nsyms));
   rd_configure(s, level, window_bits);
}

void rdeflate_free(void *p)
{
   free(p);
}

/* Choose whether the current block should be stored or fixed-Huffman, then
 * emit it.  Returns 0 if suspended, 1 when fully emitted. */
static int rd_emit_current_block(struct rdeflate *s)
{
   /* decide once, before we start emitting (emit_phase 0) */
   if (s->emit_phase == 0)
   {
      s->use_stored    = 0;
      s->use_dynamic   = 0;
      if (s->level == 0)
         s->use_stored = 1;
      else
      {
         uint32_t total       = s->pos - s->block_start;
         /* fixed-block size: accumulated during parse (no re-walk), plus the
          * 3-bit block header and the 7-bit end-of-block code. */
         uint32_t fixed_bits  = 3 + 7 + s->fixed_bits_acc;
         /* dynamic-block size in bits, from lengths alone */
         uint32_t dyn_bits    = rd_build_dynamic(s);
         /* stored-block size in bits: header + align + 4 + payload */
         uint32_t stored_bits = 3 + 8 + 32 + total * 8;  /* upper bound */

         if (stored_bits <= fixed_bits && stored_bits <= dyn_bits)
            s->use_stored = 1;
         else if (dyn_bits <= fixed_bits)
         {
            /* Only the winner needs canonical codes. The trimmed
             * alphabets include every symbol that can be emitted. */
            rd_codes_from_lengths(s->dyn_lit_len, s->dyn_hlit, s->dyn_lit_code);
            rd_codes_from_lengths(s->dyn_dist_len, s->dyn_hdist, s->dyn_dist_code);
            rd_codes_from_lengths(s->dyn_cl_len, 19, s->dyn_cl_code);
            s->use_dynamic = 1;
         }
      }
   }
   if (s->use_stored)
      return rd_emit_block_stored(s);
   if (s->use_dynamic)
      return rd_emit_block_dynamic(s);
   return rd_emit_block_fixed(s);
}

/* Headers and trailers can span multiple output buffers. */
static int rd_write_wrapper(struct rdeflate *s, const uint8_t *bytes,
      int len, int *cursor)
{
   size_t room = s->out_size - s->out_pos;
   size_t n = (size_t)(len - *cursor);
   if (n > room)
      n = room;
   if (n)
   {
      memcpy(s->out + s->out_pos, bytes + *cursor, n);
      s->out_pos += n;
      *cursor += (int)n;
   }
   return *cursor == len;
}

int rdeflate_process(void *data, size_t *read, size_t *wrote)
{
   struct rdeflate *s = (struct rdeflate*)data;
   size_t in_start    = s->in_pos;
   size_t out_start   = s->out_pos;

   /* 0) container header, resumable across output buffers */
   if (s->wrapped && s->header_done < (s->wrap == RINF_WRAP_GZIP ? 10 : 2))
   {
      /* RFC 1952: ID1 ID2 CM FLG MTIME[4] XFL OS.  No optional fields,
       * no mtime (0 means "not available"), OS 255 "unknown" - the same
       * minimal header zlib emits when it is not given a gz_header. */
      static const uint8_t gz_hdr[10] =
         { 0x1f, 0x8b, 0x08, 0x00, 0, 0, 0, 0, 0x00, 0xff };
      uint8_t hdr[2];
      if (s->wrap == RINF_WRAP_GZIP)
      {
         if (!rd_write_wrapper(s, gz_hdr, 10, &s->header_done))
            goto suspend;
      }
      else
      {
         /* FLG: FLEVEL 2 (default compression), no preset dict, and the
          * check bits making (CMF*256+FLG) % 31 == 0; 0x78 0x9C for a
          * 32K window. */
         hdr[0]  = s->cmf;
         hdr[1]  = (uint8_t)(0x80 + 31 - (s->cmf * 256 + 0x80) % 31);
         if (!rd_write_wrapper(s, hdr, 2, &s->header_done))
            goto suspend;
      }
   }

   if (!s->level && !s->emitting && !s->emit_phase && !s->flush_req
         && !s->nsyms && s->pos == s->win_len)
      rd_store_direct(s);
   rd_fill_window(s);

   /* We only emit once we know the block is complete: either the symbol
    * buffer is full, the window is full, or input has finished.  Past
    * the final block (phase 10 on) only the trailer is left. */
   while (s->emit_phase < 10)
   {
      /* Resume emitting a block that was mid-output */
      if (s->emitting)
      {
         if (!rd_emit_current_block(s))
            goto suspend;

         /* Block fully emitted: reset for next block */
         s->emitting       = 0;
         s->emit_phase     = 0;
         s->block_start    = s->pos;
         s->nsyms          = 0;
         s->fixed_bits_acc = 0;
         if (s->level && !s->block_final)
         {
            int i;
            for (i = 0; i < 286; i++)
               s->freq_lit[i] = 0;
            for (i = 0; i < 30; i++)
               s->freq_dist[i] = 0;
         }
         if (s->block_final)
         {
            s->emit_phase = 10;   /* move to trailer */
            break;
         }
         /* slide the window down by RD_WINDOW once we've moved past it, so
          * fresh input has room.  All absolute positions shift by RD_WINDOW. */
         if (s->pos >= RD_WINDOW)
         {
            uint32_t slide = RD_WINDOW;
            int i;
            s->win_len     -= slide;
            s->pos         -= slide;
            s->block_start -= slide;
            if (s->view != s->win)
               s->view += slide;
            else
            {
               /* Only keep history reachable by a later match. */
               uint32_t keep = s->level ? s->max_dist : 0;
               uint32_t start = s->pos > keep ? s->pos - keep : 0;
               if (start < s->win_len)
                  memmove(s->win + start, s->win + slide + start,
                        s->win_len - start);
            }
            /* The hash chains follow by raising the offset their links
             * are stored against, not by rewriting 128 KB of links every
             * 32 KB of input: every stored position drops by the slide,
             * and the links that fell out of the window read back
             * negative, which ends a walk where the zero they used to be
             * set to did.  Before the stored values could run out of
             * int32 range - every 1 GiB or so - the links are rebased
             * once, as every slide used to do: a link survives when its
             * position is at or above zero, i.e. its value exceeds
             * hoff - 1, and the offset starts again from 1. */
            s->hoff += (int32_t)slide;
            if (s->hoff > RD_HOFF_REBASE)
            {
               int32_t base = s->hoff - 1;
               for (i = 0; i < RD_HASH_SIZE; i++)
                  s->head[i] = (s->head[i] > base) ? s->head[i] - base : 0;
               for (i = 0; i < RD_WINDOW; i++)
                  s->prev[i] = (s->prev[i] > base) ? s->prev[i] - base : 0;
               s->hoff = 1;
            }
         }
         /* top the window back up from any remaining caller input so a
          * single process() call can consume an arbitrarily large input
          * (needed for the one-shot trans_stream_trans_full path). */
         rd_fill_window(s);
         continue;
      }

      /* Leave room for a maximum match and its final word load.
       * The bulk loop has constant lookahead. Only the tail needs
       * checked hash keys, match loads and insertion bounds. */
      if (s->win_len > RD_MAX_MATCH + 7
            && s->pos < s->win_len - (RD_MAX_MATCH + 7))
         rd_parse_until(s, s->win_len - (RD_MAX_MATCH + 7), 0);
      if (s->nsyms < RD_BLOCK_SYMS - 2)
         rd_parse_tail(s);

      /* decide if a block is ready to emit */
      {
         int block_ready = 0;
         int is_final    = 0;
         if (s->nsyms >= RD_BLOCK_SYMS - 4)
            block_ready  = 1;
         /* window full and fully parsed but more input remains: flush a
          * non-final block so we can slide the window and continue. */
         if (s->win_len >= RD_WIN_CAP && s->pos >= s->win_len)
            block_ready  = 1;
         if (s->final_in && s->in_pos >= s->in_size && s->pos >= s->win_len)
         {
            block_ready  = 1;
            is_final     = 1;
         }
         /* sync flush: once all the input given is parsed, the pending
          * symbols go out as a block, then an empty stored block ends
          * the output on a byte boundary (zlib's Z_SYNC_FLUSH). The
          * window is kept, so matches still reach across it. */
         if (!block_ready && s->flush_req && !s->final_in
               && s->in_pos >= s->in_size && s->pos >= s->win_len
               && !s->have_prev)
         {
            if (s->nsyms)
               block_ready = 1;
            else
            {
               if (s->flush_req == 1)
               {
                  rd_putbits(s, 0, 3);  /* BFINAL=0, BTYPE=00 */
                  if (s->bitcnt & 7)
                     rd_putbits(s, 0, 8 - (s->bitcnt & 7));
                  rd_putbits(s, 0x0000, 16);
                  rd_putbits(s, 0xffff, 16);
                  s->flush_req = 2;
               }
               if (!rd_flush_bytes(s))
                  goto suspend;
               s->flush_req = 0;
               goto suspend;
            }
         }
         if (!block_ready) /* need more input */
            goto suspend;   
         s->block_final  = is_final;
         s->emitting     = 1;
         s->emit_phase   = 0;
      }
   }

   /* Align before the optional zlib or gzip trailer. */
   if (s->emit_phase == 10)
   {
      if (!rd_align(s))
         goto suspend;
      s->emit_phase = 11;
   }
   if (s->emit_phase == 11)
   {
      uint8_t trailer[8];
      if (s->wrap == RINF_WRAP_ZLIB)
      {
         retro_set_unaligned_32be(trailer, s->adler);
         if (!rd_write_wrapper(s, trailer, 4, &s->trailer_cursor))
            goto suspend;
      }
      else if (s->wrap == RINF_WRAP_GZIP)
      {
         retro_set_unaligned_32le(trailer, s->crc);
         retro_set_unaligned_32le(trailer + 4, s->total_in);
         if (!rd_write_wrapper(s, trailer, 8, &s->trailer_cursor))
            goto suspend;
      }
      s->emit_phase = 12;
      s->done = 1;
   }

suspend:
   /* The caller can overwrite consumed input as soon as we return. */
   if (s->emit_phase >= 10)
      s->view = s->win;
   else
      rd_own_window(s);
   if (read)
      *read  = s->in_pos  - in_start;
   if (wrote)
      *wrote = s->out_pos - out_start;
   if (s->error)
      return RDEFLATE_PROCESS_ERROR;
   if (s->done)
      return RDEFLATE_PROCESS_END;
   return RDEFLATE_PROCESS_NEXT;
}

/* -------- Deflate64, one-shot --------
 *
 * Deflate64 (PKWARE's "enhanced deflate", zip method 9, 7z's
 * Deflate64) is RFC 1951 with a 64 KiB window, length code 285 taking
 * 16 extra bits over a base of 3 rather than standing for 258, and
 * distance codes 30 and 31 in use: 32769 and 49153, with 14 extra
 * bits. A stream decodes into a buffer of the caller's a piece at a
 * time, matches reaching back past it into a 64 KiB ring of what came
 * before; the decoder above stays RFC 1951's alone. */

#define RINF64_LUT_BITS 9

struct rinf64_table
{
   uint16_t lut[1 << RINF64_LUT_BITS]; /* symbol << 4 | length; 0: longer */
   uint16_t count[16];
   uint16_t sym[288];
};

#define RINF64_WINDOW 65536

enum rinf64_state
{
   RINF64_HEADER = 0,                   /* a block's header next */
   RINF64_SYMBOLS,                      /* in a coded block */
   RINF64_STORED,                       /* in a stored block */
   RINF64_DONE
};

struct rinf64
{
   struct rinf64_table lit;
   struct rinf64_table dist;
   const uint8_t      *p;
   const uint8_t      *end;
   uint64_t            bits;
   uint64_t            total;           /* octets decoded so far */
   size_t              over;            /* zeros read past the end */
   unsigned            n;
   uint32_t            copy_len;        /* a match part way, */
   uint32_t            copy_dist;       /* from this far back */
   uint32_t            stored_left;
   uint32_t            rpos;            /* where the ring is written next */
   int                 state;
   int                 last;            /* the block in hand is the last */
   int                 held;            /* a literal the out had no room
                                           for, or -1 */
   uint8_t            *ring;           /* streaming history, NULL for one-shot */
};

static const uint16_t rinf64_len_base[29] = {
   3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,
   67,83,99,115,131,163,195,227,3 };
static const uint8_t rinf64_len_extra[29] = {
   0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,16 };
static const uint16_t rinf64_dist_base[32] = {
   1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
   1025,1537,2049,3073,4097,6145,8193,12289,16385,24577,32769,49153 };
static const uint8_t rinf64_dist_extra[32] = {
   0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13,
   14,14 };

/* At least @k bits in hand, k <= 57. With eight octets or more to go,
 * the next eight are taken in one load and the whole ones that fit
 * counted: the bits above n are then the octets still to come, which
 * the next load puts there again, so they stay as they are. */
static INLINE void rinf64_need(struct rinf64 *s, unsigned k)
{
   if (s->n >= k)
      return;
   if (s->end - s->p >= 8)
   {
      const uint8_t *q = s->p;
      uint64_t       w = (uint64_t)q[0]         | ((uint64_t)q[1] << 8)
                       | ((uint64_t)q[2] << 16) | ((uint64_t)q[3] << 24)
                       | ((uint64_t)q[4] << 32) | ((uint64_t)q[5] << 40)
                       | ((uint64_t)q[6] << 48) | ((uint64_t)q[7] << 56);
      s->bits |= w << s->n;
      s->p    += (63 - s->n) >> 3;
      s->n    |= 56;
      return;
   }
   while (s->n < k)
   {
      uint64_t b = 0;
      if (s->p < s->end)
         b = *s->p++;
      else
         s->over++;
      s->bits   |= b << s->n;
      s->n      += 8;
   }
}

/* @k bits, 0 <= k <= 24 */
static INLINE uint32_t rinf64_bits(struct rinf64 *s, unsigned k)
{
   uint32_t v;
   rinf64_need(s, k);
   v        = (uint32_t)(s->bits & ((1u << k) - 1));
   s->bits >>= k;
   s->n     -= k;
   return v;
}

/* Canonical codes for @n lengths; incomplete codes are allowed, their
 * unused codes failing to decode, oversubscribed ones are not. */
static int rinf64_build(struct rinf64_table *t, const uint8_t *len,
      unsigned n)
{
   uint16_t offs[16];
   unsigned i, l;
   int      left = 1;
   uint32_t code = 0;

   memset(t->count, 0, sizeof(t->count));
   for (i = 0; i < n; i++)
      t->count[len[i]]++;
   t->count[0] = 0;
   for (l = 1; l < 16; l++)
   {
      left = (left << 1) - t->count[l];
      if (left < 0)
         return -1;
   }
   offs[1] = 0;
   for (l = 1; l < 15; l++)
      offs[l + 1] = (uint16_t)(offs[l] + t->count[l]);
   for (i = 0; i < n; i++)
      if (len[i])
         t->sym[offs[len[i]]++] = (uint16_t)i;

   /* each code no longer than the table looks, reversed, as it arrives */
   memset(t->lut, 0, sizeof(t->lut));
   for (l = 1, i = 0; l <= RINF64_LUT_BITS; l++)
   {
      unsigned c;
      for (c = 0; c < t->count[l]; c++, code++, i++)
      {
         unsigned rev = 0, b, k;
         for (b = 0; b < l; b++)
            rev |= ((code >> b) & 1u) << (l - 1 - b);
         for (k = rev; k < (1u << RINF64_LUT_BITS); k += 1u << l)
            t->lut[k] = (uint16_t)((t->sym[i] << 4) | l);
      }
      code <<= 1;
   }
   return 0;
}

static INLINE int rinf64_decode_sym(struct rinf64 *s,
      const struct rinf64_table *t)
{
   uint32_t e;
   rinf64_need(s, 15);
   if ((e = t->lut[s->bits & ((1u << RINF64_LUT_BITS) - 1)]))
   {
      s->bits >>= e & 15;
      s->n     -= e & 15;
      return (int)(e >> 4);
   }
   {
      /* longer than the table: a bit at a time */
      uint32_t code = 0, first = 0, index = 0;
      unsigned l;
      for (l = 1; l < 16; l++)
      {
         uint32_t cnt = t->count[l];
         code    |= (uint32_t)(s->bits & 1);
         s->bits >>= 1;
         s->n--;
         if (code - first < cnt)
            return t->sym[index + code - first];
         index += cnt;
         first  = (first + cnt) << 1;
         code <<= 1;
      }
   }
   return -1;
}

/* The fixed codes, or a dynamic block's, into s->lit and s->dist */
static int rinf64_tables(struct rinf64 *s, int dynamic)
{
   static const uint8_t order[19] =
      { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
   uint8_t  len[288 + 32];
   unsigned i, nlit = 288, ndist = 32;

   if (!dynamic)
   {
      for (i = 0;   i < 144; i++) len[i] = 8;
      for (;        i < 256; i++) len[i] = 9;
      for (;        i < 280; i++) len[i] = 7;
      for (;        i < 288; i++) len[i] = 8;
      for (i = 0;   i < 32;  i++) len[288 + i] = 5;
      if (     rinf64_build(&s->lit, len, 288)
            || rinf64_build(&s->dist, len + 288, 32))
         return -1;
      return 0;
   }
   {
      uint8_t  cl[19];
      unsigned ncl, n = 0;
      nlit  = rinf64_bits(s, 5) + 257;
      ndist = rinf64_bits(s, 5) + 1;
      ncl   = rinf64_bits(s, 4) + 4;
      if (nlit > 286)
         return -1;
      memset(cl, 0, sizeof(cl));
      for (i = 0; i < ncl; i++)
         cl[order[i]] = (uint8_t)rinf64_bits(s, 3);
      if (rinf64_build(&s->lit, cl, 19))
         return -1;
      while (n < nlit + ndist)
      {
         int      sym = rinf64_decode_sym(s, &s->lit);
         unsigned rep, val = 0;
         if (sym < 0)
            return -1;
         if (sym < 16)
         {
            len[n++] = (uint8_t)sym;
            continue;
         }
         if (sym == 16)
         {
            if (!n)
               return -1;
            val = len[n - 1];
            rep = 3 + rinf64_bits(s, 2);
         }
         else if (sym == 17)
            rep = 3 + rinf64_bits(s, 3);
         else
            rep = 11 + rinf64_bits(s, 7);
         if (n + rep > nlit + ndist)
            return -1;
         while (rep--)
            len[n++] = (uint8_t)val;
      }
      if (!len[256])
         return -1;               /* no end of block */
      if (     rinf64_build(&s->lit, len, nlit)
            || rinf64_build(&s->dist, len + nlit, ndist))
         return -1;
   }
   return 0;
}

static struct rinf64 *rinf64_alloc(int streaming)
{
   struct rinf64 *s = (struct rinf64*)malloc(sizeof(*s)
         + (streaming ? RINF64_WINDOW : 0));
   if (!s)
      return NULL;
   s->p           = NULL;
   s->end         = NULL;
   s->bits        = 0;
   s->total       = 0;
   s->over        = 0;
   s->n           = 0;
   s->copy_len    = 0;
   s->copy_dist   = 0;
   s->stored_left = 0;
   s->rpos        = 0;
   s->ring        = streaming ? (uint8_t*)(s + 1) : NULL;
   s->state       = RINF64_HEADER;
   s->last        = 0;
   s->held        = -1;
   return s;
}

void *rinflate64_new(void)
{
   return rinf64_alloc(1);
}

void rinflate64_free(void *stream)
{
   free(stream);
}

/* @len octets of a match from @dist back into @o at @a: from the out
 * where it reaches that far, from the ring before it. Where the out
 * is then. */
static INLINE size_t rinf64_copy(struct rinf64 *s, uint8_t *o, size_t a,
      uint32_t dist, uint32_t len)
{
   if (dist > a && len)
   {
      uint32_t back = dist - (uint32_t)a;
      uint32_t prefix = len < back ? len : back;
      rinf_copy_history(o + a, s->ring, RINF64_WINDOW,
            (s->rpos - back) & (RINF64_WINDOW - 1), prefix);
      a += prefix;
      len -= prefix;
   }
   if (len)
      rinf_copy_match(o + a, dist, len);
   return a + len;
}

/* The last of @n octets decoded into @o, kept for the next call's
 * matches */
static void rinf64_keep(struct rinf64 *s, const uint8_t *o, size_t n)
{
   if (n >= RINF64_WINDOW)
   {
      memcpy(s->ring, o + n - RINF64_WINDOW, RINF64_WINDOW);
      s->rpos = 0;
      return;
   }
   while (n)
   {
      uint32_t room = RINF64_WINDOW - s->rpos;
      uint32_t k    = n < room ? (uint32_t)n : room;
      memcpy(s->ring + s->rpos, o, k);
      s->rpos = (s->rpos + k) & (RINF64_WINDOW - 1);
      o      += k;
      n      -= k;
   }
}

int rinflate64_process(void *stream, const uint8_t *in, size_t in_len,
      int final, size_t *consumed, uint8_t *out, size_t out_len,
      size_t *wrote)
{
   struct rinf64 *s  = (struct rinf64*)stream;
   size_t         at = 0;
   int            ret = RDEFLATE_PROCESS_NEXT;

   s->p   = in;
   s->end = in + in_len;

/* not the last input, and less of it than a header or a symbol may
 * read: the caller brings more first */
#define RINF64_SHORT() (!final \
      && (size_t)(s->end - s->p) < RINFLATE64_LOOKAHEAD)

   for (;;)
   {
      /* a literal, or a match, the out filled up before */
      if (s->held >= 0)
      {
         if (at == out_len)
            break;
         out[at++] = (uint8_t)s->held;
         s->held   = -1;
      }
      if (s->copy_len)
      {
         uint32_t k = out_len - at < s->copy_len
            ? (uint32_t)(out_len - at) : s->copy_len;
         at = rinf64_copy(s, out, at, s->copy_dist, k);
         s->copy_len -= k;
         if (s->copy_len)
            break;
      }

      if (s->state == RINF64_DONE)
      {
         ret = RDEFLATE_PROCESS_END;
         break;
      }

      if (s->state == RINF64_HEADER)
      {
         uint32_t type;
         if (s->last)
         {
            s->state = RINF64_DONE;
            continue;
         }
         if (RINF64_SHORT())
            break;
         s->last = (int)rinf64_bits(s, 1);
         type    = rinf64_bits(s, 2);
         if (type == 0)
         {
            /* from the next octet boundary, a length and its
             * complement, then that many octets */
            uint32_t len, nlen;
            s->bits >>= s->n & 7;
            s->n     -= s->n & 7;
            len  = rinf64_bits(s, 16);
            nlen = rinf64_bits(s, 16);
            if ((len ^ 0xffffu) != nlen)
               goto error;
            s->stored_left = len;
            s->state       = RINF64_STORED;
         }
         else if (type == 3 || rinf64_tables(s, type == 2))
            goto error;
         else
            s->state = RINF64_SYMBOLS;
         if (s->over * 8 > s->n)
            goto error;            /* ran past the input */
         continue;
      }

      if (s->state == RINF64_STORED)
      {
         /* what the bit buffer holds first, then the input itself */
         if (s->stored_left && s->n >= 8 && at < out_len)
         {
            unsigned n = rinf_stored_prefix(out + at, out_len - at,
                  &s->bits, s->n, &s->stored_left);
            at += n;
            s->n -= n * 8;
         }
         if (s->stored_left && at < out_len)
         {
            size_t k = (size_t)(s->end - s->p);
            if (k > s->stored_left)
               k = s->stored_left;
            if (k > out_len - at)
               k = out_len - at;
            memcpy(out + at, s->p, k);
            s->p           += k;
            at             += k;
            s->stored_left -= (uint32_t)k;
            if (s->stored_left && s->p == s->end)
            {
               if (final)
                  goto error;
               break;
            }
         }
         if (s->stored_left)
            break;
         s->state = RINF64_HEADER;
         continue;
      }

      /* a coded block's symbols */
      {
         /* where the input runs short of a symbol's worth, unless it
          * is the last */
         uintptr_t lim    = final ? (uintptr_t)-1
            : (uintptr_t)s->end - RINFLATE64_LOOKAHEAD;
         uint64_t  before = s->total;
         for (;;)
         {
            int sym;
            if ((uintptr_t)s->p > lim)
               goto suspend;
            if ((sym = rinf64_decode_sym(s, &s->lit)) < 0)
               goto error;
            if (sym < 256)
            {
               if (at < out_len)
               {
                  out[at++] = (uint8_t)sym;
                  continue;
               }
               s->held = sym;
               goto suspend;
            }
            if (sym == 256)
               break;
            {
               uint32_t len, dist, room;
               int      dsym;
               sym -= 257;
               if (sym >= 29)
                  goto error;
               len  = rinf64_len_base[sym] + rinf64_bits(s, rinf64_len_extra[sym]);
               if ((dsym = rinf64_decode_sym(s, &s->dist)) < 0 || dsym >= 32)
                  goto error;
               dist = rinf64_dist_base[dsym] + rinf64_bits(s, rinf64_dist_extra[dsym]);
               if (dist <= at && len <= out_len - at)
               {
                  rinf_copy_match(out + at, dist, len);
                  at += len;
                  continue;
               }
               if ((uint64_t)dist > before + at)
                  goto error;
               room = out_len - at < len ? (uint32_t)(out_len - at) : len;
               at   = rinf64_copy(s, out, at, dist, room);
               if (room < len)
               {
                  s->copy_len  = len - room;
                  s->copy_dist = dist;
                  goto suspend;
               }
            }
         }
      }
      if (s->over * 8 > s->n)
         goto error;
      s->state = RINF64_HEADER;
   }
suspend:
#undef RINF64_SHORT
   if (s->over * 8 > s->n)
      goto error;
   /* the final input, used up with the stream not done */
   if (     ret == RDEFLATE_PROCESS_NEXT && final && at < out_len
         && s->p == s->end && s->state != RINF64_DONE
         && !s->copy_len && s->held < 0)
      goto error;
   if (ret == RDEFLATE_PROCESS_NEXT && s->ring)
      rinf64_keep(s, out, at);
   s->total += at;
   if (consumed)
      *consumed = (size_t)(s->p - in);
   if (wrote)
      *wrote = at;
   return ret;
error:
   if (consumed)
      *consumed = (size_t)(s->p - in);
   if (wrote)
      *wrote = at;
   return RDEFLATE_PROCESS_ERROR;
}

int rinflate64_decode(uint8_t *dst, size_t dst_len,
      const uint8_t *src, size_t src_len, size_t *wrote)
{
   /* All valid distances resolve in dst. There is no next call. */
   void  *z   = rinf64_alloc(0);
   size_t got = 0;
   int    ret;
   if (wrote)
      *wrote = 0;
   if (!z)
      return RDEFLATE_PROCESS_ERROR;
   ret = rinflate64_process(z, src, src_len, 1, NULL, dst, dst_len, &got);
   /* more than the buffer holds */
   if (ret == RDEFLATE_PROCESS_NEXT)
      ret = RDEFLATE_PROCESS_ERROR;
   if (ret == RDEFLATE_PROCESS_END && wrote)
      *wrote = got;
   rinflate64_free(z);
   return ret;
}
