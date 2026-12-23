/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (lrc_hash.c).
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

#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#if defined(__SSE2__) || (defined(_MSC_VER) && (defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)))
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <emmintrin.h>
#endif
#endif

#include <lrc_hash.h>
#include <retro_miscellaneous.h>
#include <retro_endianness.h>
#include <streams/file_stream.h>

/*
 * SHA-256 and SHA-1 block compression, in descending order of speed:
 *
 *   1. ARMv8 SHA1/SHA2 instructions, in AArch64 or AArch32.
 *   2. x86 SHA-NI.
 *   3. Portable scalar round loop, which every target keeps as the
 *      fallback for a CPU whose runtime probe comes back empty.
 *
 * The two instruction sets cover the same two digests, so a target
 * takes at most one of them and the choice is made here rather than
 * per digest.
 */

#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(_MSC_VER)
#if defined(__ARM_FEATURE_SHA2) || defined(__ARM_FEATURE_CRYPTO)
/* Baseline already has the instructions, so use them unconditionally. */
#define SHA_HAVE_ARM_PATH 1
#elif (defined(__clang__) && __clang_major__ >= 16) \
   || (!defined(__clang__) && defined(__GNUC__) && __GNUC__ >= 9)
/* Baseline does not, but the toolchain can build them into one function
 * without raising the ISA for the translation unit, so compile them in
 * and choose at runtime. Nothing in tree passes +crypto on aarch64, so
 * without this branch Android, Linux ARM, iOS and tvOS would all take
 * the scalar path on silicon that has the instructions.
 *
 * The version predicates are about the ACLE header rather than codegen,
 * as in encoding_crc32.c: target("+crypto") lets the compiler emit the
 * instructions, but vsha256hq_u32() and friends still have to be
 * declared, and both compilers gated them on the baseline for a long
 * time. */
#define SHA_HAVE_ARM_PATH    1
#define SHA_ARM_NEEDS_TARGET 1
#define SHA_ARM_DISPATCH     1
#endif
#elif defined(__arm__) && defined(__ARMEL__) && !defined(_MSC_VER) \
   && (defined(__ARM_NEON) || defined(__ARM_NEON__))
/* 32-bit code on an ARMv8 CPU with the Cryptographic Extension: the
 * same instructions in AArch32 (Android's armeabi-v7a build among
 * others). A NEON baseline is needed for the vector types. */
#if defined(__ARM_FEATURE_SHA2) || defined(__ARM_FEATURE_CRYPTO)
#define SHA_HAVE_ARM_PATH 1
#elif defined(__clang__) && __clang_major__ >= 16
/* Clang declares the intrinsics on 32-bit ARM only for an ARMv8
 * baseline; the builtins under them work in any function built for
 * armv8-a,sha2, so they are spelled out below. */
#define SHA_HAVE_ARM_PATH     1
#define SHA_ARM_NEEDS_TARGET  1
#define SHA_ARM_DISPATCH      1
#define SHA_ARM_A32_BUILTINS  1
#elif !defined(__clang__) && defined(__GNUC__) && __GNUC__ >= 9
/* GCC's arm_neon.h declares them under a target pragma of its own */
#define SHA_HAVE_ARM_PATH    1
#define SHA_ARM_NEEDS_TARGET 1
#define SHA_ARM_DISPATCH     1
#endif
#elif defined(_MSC_VER) && _MSC_VER >= 1940 && \
      (defined(_M_X64) || defined(_M_IX86))
/* Modern MSVC exposes the SHA intrinsics without a translation-unit ISA
 * switch. Keep calls behind the same runtime probe as the GNU path. */
#define SHA_HAVE_X86_PATH 1
#define SHA_X86_DISPATCH  1
#elif (defined(__x86_64__) || defined(__i386__)) && !defined(_MSC_VER)
#if defined(__has_attribute) && defined(__has_include)
#if __has_attribute(target) && __has_include(<immintrin.h>) \
   && (!defined(__SCE__) \
      || (defined(__SHA__) && defined(__SSSE3__) && defined(__SSE4_1__)))
/* SHA-NI enumerates both digests through one CPUID bit, so one runtime
 * question answers for both.
 *
 * The last clause is about the header rather than codegen, as the ACLE
 * predicates in encoding_crc32.c are: immintrin.h pulls its per-feature
 * sub-headers in only when the baseline already has the feature on
 * targets that define __SCE__, and shaintrin.h refuses to be included
 * on its own, so a Sony toolchain built for a CPU without the
 * instructions leaves the intrinsics undeclared however the function
 * carrying them is attributed. */
#define SHA_HAVE_X86_PATH 1
#define SHA_X86_DISPATCH  1
#endif
#endif
#endif

#if defined(SHA_ARM_DISPATCH) || defined(SHA_X86_DISPATCH)
#include <features/features_cpu.h>
#endif

/* The scalar rounds are compiled when they are the only path or the
 * runtime fallback of a dispatching one. */
#if defined(SHA_ARM_DISPATCH) || defined(SHA_X86_DISPATCH) \
   || !(defined(SHA_HAVE_ARM_PATH) || defined(SHA_HAVE_X86_PATH))
#define SHA_NEED_SCALAR 1
#endif

#if defined(SHA_HAVE_ARM_PATH)
#include <arm_neon.h>
#if !defined(SHA_ARM_NEEDS_TARGET)
#define SHA_TARGET_ARM
#elif defined(__aarch64__) || defined(_M_ARM64)
#define SHA_TARGET_ARM __attribute__((target("+crypto")))
#elif defined(__clang__)
#define SHA_TARGET_ARM __attribute__((target("armv8-a,sha2")))
#else
#define SHA_TARGET_ARM __attribute__((target("fpu=crypto-neon-fp-armv8")))
#endif
#if defined(SHA_ARM_A32_BUILTINS)
/* As clang's arm_neon.h defines them for little-endian ARMv8; 50 is
 * the builtin's type code for uint32x4_t */
#define SHA_A32_Q(v) ((int8x16_t)(v))
#define vsha256hq_u32(a, b, w) ((uint32x4_t)__builtin_neon_vsha256hq_u32( \
      SHA_A32_Q(a), SHA_A32_Q(b), SHA_A32_Q(w), 50))
#define vsha256h2q_u32(a, b, w) ((uint32x4_t)__builtin_neon_vsha256h2q_u32( \
      SHA_A32_Q(a), SHA_A32_Q(b), SHA_A32_Q(w), 50))
#define vsha256su0q_u32(a, b) ((uint32x4_t)__builtin_neon_vsha256su0q_u32( \
      SHA_A32_Q(a), SHA_A32_Q(b), 50))
#define vsha256su1q_u32(a, b, c) ((uint32x4_t)__builtin_neon_vsha256su1q_u32( \
      SHA_A32_Q(a), SHA_A32_Q(b), SHA_A32_Q(c), 50))
#define vsha1cq_u32(abcd, e, w) \
   ((uint32x4_t)__builtin_neon_vsha1cq_u32((abcd), (e), (w)))
#define vsha1pq_u32(abcd, e, w) \
   ((uint32x4_t)__builtin_neon_vsha1pq_u32((abcd), (e), (w)))
#define vsha1mq_u32(abcd, e, w) \
   ((uint32x4_t)__builtin_neon_vsha1mq_u32((abcd), (e), (w)))
#define vsha1h_u32(e) ((uint32_t)__builtin_neon_vsha1h_u32(e))
#define vsha1su0q_u32(a, b, c) ((uint32x4_t)__builtin_neon_vsha1su0q_u32( \
      SHA_A32_Q(a), SHA_A32_Q(b), SHA_A32_Q(c), 50))
#define vsha1su1q_u32(a, b) ((uint32x4_t)__builtin_neon_vsha1su1q_u32( \
      SHA_A32_Q(a), SHA_A32_Q(b), 50))
#endif
#elif defined(SHA_HAVE_X86_PATH)
#include <immintrin.h>
#ifdef _MSC_VER
#define SHA_TARGET_X86 __declspec(noinline)
#else
#define SHA_TARGET_X86 __attribute__((target("sha,sse4.1")))
#endif
#endif

#define LSL32(x, n) ((uint32_t)(x) << (n))
#define LSR32(x, n) ((uint32_t)(x) >> (n))
#define ROR32(x, n) (LSR32(x, n) | LSL32(x, 32 - (n)))

/* First 32 bits of the fractional parts of the square roots of the first 8 primes 2..19 */
static const uint32_t T_H[8] = {
   0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};

/* SHA-224 differs from SHA-256 only in this starting state and in
 * publishing seven of the eight words. FIPS 180-4, section 5.3.2. */
static const uint32_t T_H224[8] = {
   0xc1059ed8, 0x367cd507, 0x3070dd17, 0xf70e5939, 0xffc00b31, 0x68581511, 0x64f98fa7, 0xbefa4fa4,
};

/* First 32 bits of the fractional parts of the cube roots of the first 64 primes 2..311 */
static const uint32_t T_K[64] = {
   0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
   0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
   0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
   0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
   0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
   0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
   0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
   0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

/* SHA256 implementation from bSNES. Written by valditx. */


static void sha256_init(struct sha256_state *p)
{
   memset(p, 0, sizeof(struct sha256_state));
   memcpy(p->h, T_H, sizeof(T_H));
}


#if defined(SHA_HAVE_ARM_PATH)
SHA_TARGET_ARM
static void sha256_block_hw(uint32_t *h, const uint8_t *in)
{
   uint32x4_t m[4], s0, s1, s0_save, s1_save;
   unsigned i;

   s0      = vld1q_u32(h + 0);
   s1      = vld1q_u32(h + 4);
   s0_save = s0;
   s1_save = s1;

   for (i = 0; i < 4; i++)
      m[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(in + 16 * i)));

   for (i = 0; i < 16; i++)
   {
      uint32x4_t w, t;

      if (i >= 4)
         m[i & 3] = vsha256su1q_u32(
               vsha256su0q_u32(m[i & 3], m[(i + 1) & 3]),
               m[(i + 2) & 3], m[(i + 3) & 3]);

      w  = vaddq_u32(m[i & 3], vld1q_u32(T_K + 4 * i));
      t  = s0;
      s0 = vsha256hq_u32(s0, s1, w);
      s1 = vsha256h2q_u32(s1, t, w);
   }

   vst1q_u32(h + 0, vaddq_u32(s0, s0_save));
   vst1q_u32(h + 4, vaddq_u32(s1, s1_save));
}
#elif defined(SHA_HAVE_X86_PATH)
SHA_TARGET_X86
static void sha256_block_hw(uint32_t *h, const uint8_t *in)
{
   /* Byte-reverse within each word: SHA256RNDS2 wants the message
    * words in memory order with big-endian bytes undone. */
   const __m128i mask = _mm_set_epi64x(
         (long long)0x0c0d0e0f08090a0bULL, (long long)0x0405060700010203ULL);
   __m128i m[4], s0, s1, tmp, s0_save, s1_save;
   unsigned i;

   /* The instruction operates on {A,B,E,F} and {C,D,G,H} rather than
    * on the digest in its natural order. */
   tmp = _mm_loadu_si128((const __m128i *)(const void *)(h + 0));
   s1  = _mm_loadu_si128((const __m128i *)(const void *)(h + 4));
   tmp = _mm_shuffle_epi32(tmp, 0xB1);
   s1  = _mm_shuffle_epi32(s1,  0x1B);
   s0  = _mm_alignr_epi8(tmp, s1, 8);
   s1  = _mm_blend_epi16(s1, tmp, 0xF0);

   s0_save = s0;
   s1_save = s1;

   for (i = 0; i < 4; i++)
      m[i] = _mm_shuffle_epi8(
            _mm_loadu_si128((const __m128i *)(const void *)(in + 16 * i)), mask);

   for (i = 0; i < 16; i++)
   {
      __m128i w, k;

      if (i >= 4)
      {
         w = _mm_sha256msg1_epu32(m[i & 3], m[(i + 1) & 3]);
         w = _mm_add_epi32(w,
               _mm_alignr_epi8(m[(i + 3) & 3], m[(i + 2) & 3], 4));
         m[i & 3] = _mm_sha256msg2_epu32(w, m[(i + 3) & 3]);
      }

      k  = _mm_loadu_si128((const __m128i *)(const void *)(T_K + 4 * i));
      w  = _mm_add_epi32(m[i & 3], k);
      s1 = _mm_sha256rnds2_epu32(s1, s0, w);
      w  = _mm_shuffle_epi32(w, 0x0E);
      s0 = _mm_sha256rnds2_epu32(s0, s1, w);
   }

   s0  = _mm_add_epi32(s0, s0_save);
   s1  = _mm_add_epi32(s1, s1_save);

   s0  = _mm_shuffle_epi32(s0, 0x1B);
   s1  = _mm_shuffle_epi32(s1, 0xB1);
   tmp = _mm_blend_epi16(s0, s1, 0xF0);
   s1  = _mm_alignr_epi8(s1, s0, 8);

   _mm_storeu_si128((__m128i *)(void *)(h + 0), tmp);
   _mm_storeu_si128((__m128i *)(void *)(h + 4), s1);
}
#endif

#ifdef SHA_NEED_SCALAR
/* The 64 rounds unrolled over a 16-word schedule */
#define SHA256_SCALAR_W(t) (w[(t) & 15] += \
      (ROR32(w[((t) - 2) & 15], 17) ^ ROR32(w[((t) - 2) & 15], 19) \
       ^ LSR32(w[((t) - 2) & 15], 10)) + w[((t) - 7) & 15] \
    + (ROR32(w[((t) - 15) & 15], 7) ^ ROR32(w[((t) - 15) & 15], 18) \
       ^ LSR32(w[((t) - 15) & 15], 3)))
#define SHA256_SCALAR_ROUND(a, b, c, d, e, f, g, h, k, v) do { \
   t1 = h + (ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25)) \
      + (g ^ (e & (f ^ g))) + (k) + (v); \
   t2 = (ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22)) \
      + ((a & b) | (c & (a | b))); \
   d += t1; \
   h  = t1 + t2; \
} while (0)
static void sha256_scalar_blocks(uint32_t *st, const uint8_t *in, size_t n)
{
   unsigned j;
   uint32_t w[16], t1, t2;
   uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
   uint32_t e = st[4], f = st[5], g = st[6], h = st[7];

   for (; n; n--, in += 64)
   {
      for (j = 0; j < 16; ++j)
      {
         uint32_t word;
         memcpy(&word, in + j * 4, sizeof(word));
         w[j] = swap_if_little32(word);
      }

      SHA256_SCALAR_ROUND(a, b, c, d, e, f, g, h, 0x428a2f98U, w[0]);
      SHA256_SCALAR_ROUND(h, a, b, c, d, e, f, g, 0x71374491U, w[1]);
      SHA256_SCALAR_ROUND(g, h, a, b, c, d, e, f, 0xb5c0fbcfU, w[2]);
      SHA256_SCALAR_ROUND(f, g, h, a, b, c, d, e, 0xe9b5dba5U, w[3]);
      SHA256_SCALAR_ROUND(e, f, g, h, a, b, c, d, 0x3956c25bU, w[4]);
      SHA256_SCALAR_ROUND(d, e, f, g, h, a, b, c, 0x59f111f1U, w[5]);
      SHA256_SCALAR_ROUND(c, d, e, f, g, h, a, b, 0x923f82a4U, w[6]);
      SHA256_SCALAR_ROUND(b, c, d, e, f, g, h, a, 0xab1c5ed5U, w[7]);
      SHA256_SCALAR_ROUND(a, b, c, d, e, f, g, h, 0xd807aa98U, w[8]);
      SHA256_SCALAR_ROUND(h, a, b, c, d, e, f, g, 0x12835b01U, w[9]);
      SHA256_SCALAR_ROUND(g, h, a, b, c, d, e, f, 0x243185beU, w[10]);
      SHA256_SCALAR_ROUND(f, g, h, a, b, c, d, e, 0x550c7dc3U, w[11]);
      SHA256_SCALAR_ROUND(e, f, g, h, a, b, c, d, 0x72be5d74U, w[12]);
      SHA256_SCALAR_ROUND(d, e, f, g, h, a, b, c, 0x80deb1feU, w[13]);
      SHA256_SCALAR_ROUND(c, d, e, f, g, h, a, b, 0x9bdc06a7U, w[14]);
      SHA256_SCALAR_ROUND(b, c, d, e, f, g, h, a, 0xc19bf174U, w[15]);
      SHA256_SCALAR_ROUND(a, b, c, d, e, f, g, h, 0xe49b69c1U, SHA256_SCALAR_W(16));
      SHA256_SCALAR_ROUND(h, a, b, c, d, e, f, g, 0xefbe4786U, SHA256_SCALAR_W(17));
      SHA256_SCALAR_ROUND(g, h, a, b, c, d, e, f, 0x0fc19dc6U, SHA256_SCALAR_W(18));
      SHA256_SCALAR_ROUND(f, g, h, a, b, c, d, e, 0x240ca1ccU, SHA256_SCALAR_W(19));
      SHA256_SCALAR_ROUND(e, f, g, h, a, b, c, d, 0x2de92c6fU, SHA256_SCALAR_W(20));
      SHA256_SCALAR_ROUND(d, e, f, g, h, a, b, c, 0x4a7484aaU, SHA256_SCALAR_W(21));
      SHA256_SCALAR_ROUND(c, d, e, f, g, h, a, b, 0x5cb0a9dcU, SHA256_SCALAR_W(22));
      SHA256_SCALAR_ROUND(b, c, d, e, f, g, h, a, 0x76f988daU, SHA256_SCALAR_W(23));
      SHA256_SCALAR_ROUND(a, b, c, d, e, f, g, h, 0x983e5152U, SHA256_SCALAR_W(24));
      SHA256_SCALAR_ROUND(h, a, b, c, d, e, f, g, 0xa831c66dU, SHA256_SCALAR_W(25));
      SHA256_SCALAR_ROUND(g, h, a, b, c, d, e, f, 0xb00327c8U, SHA256_SCALAR_W(26));
      SHA256_SCALAR_ROUND(f, g, h, a, b, c, d, e, 0xbf597fc7U, SHA256_SCALAR_W(27));
      SHA256_SCALAR_ROUND(e, f, g, h, a, b, c, d, 0xc6e00bf3U, SHA256_SCALAR_W(28));
      SHA256_SCALAR_ROUND(d, e, f, g, h, a, b, c, 0xd5a79147U, SHA256_SCALAR_W(29));
      SHA256_SCALAR_ROUND(c, d, e, f, g, h, a, b, 0x06ca6351U, SHA256_SCALAR_W(30));
      SHA256_SCALAR_ROUND(b, c, d, e, f, g, h, a, 0x14292967U, SHA256_SCALAR_W(31));
      SHA256_SCALAR_ROUND(a, b, c, d, e, f, g, h, 0x27b70a85U, SHA256_SCALAR_W(32));
      SHA256_SCALAR_ROUND(h, a, b, c, d, e, f, g, 0x2e1b2138U, SHA256_SCALAR_W(33));
      SHA256_SCALAR_ROUND(g, h, a, b, c, d, e, f, 0x4d2c6dfcU, SHA256_SCALAR_W(34));
      SHA256_SCALAR_ROUND(f, g, h, a, b, c, d, e, 0x53380d13U, SHA256_SCALAR_W(35));
      SHA256_SCALAR_ROUND(e, f, g, h, a, b, c, d, 0x650a7354U, SHA256_SCALAR_W(36));
      SHA256_SCALAR_ROUND(d, e, f, g, h, a, b, c, 0x766a0abbU, SHA256_SCALAR_W(37));
      SHA256_SCALAR_ROUND(c, d, e, f, g, h, a, b, 0x81c2c92eU, SHA256_SCALAR_W(38));
      SHA256_SCALAR_ROUND(b, c, d, e, f, g, h, a, 0x92722c85U, SHA256_SCALAR_W(39));
      SHA256_SCALAR_ROUND(a, b, c, d, e, f, g, h, 0xa2bfe8a1U, SHA256_SCALAR_W(40));
      SHA256_SCALAR_ROUND(h, a, b, c, d, e, f, g, 0xa81a664bU, SHA256_SCALAR_W(41));
      SHA256_SCALAR_ROUND(g, h, a, b, c, d, e, f, 0xc24b8b70U, SHA256_SCALAR_W(42));
      SHA256_SCALAR_ROUND(f, g, h, a, b, c, d, e, 0xc76c51a3U, SHA256_SCALAR_W(43));
      SHA256_SCALAR_ROUND(e, f, g, h, a, b, c, d, 0xd192e819U, SHA256_SCALAR_W(44));
      SHA256_SCALAR_ROUND(d, e, f, g, h, a, b, c, 0xd6990624U, SHA256_SCALAR_W(45));
      SHA256_SCALAR_ROUND(c, d, e, f, g, h, a, b, 0xf40e3585U, SHA256_SCALAR_W(46));
      SHA256_SCALAR_ROUND(b, c, d, e, f, g, h, a, 0x106aa070U, SHA256_SCALAR_W(47));
      SHA256_SCALAR_ROUND(a, b, c, d, e, f, g, h, 0x19a4c116U, SHA256_SCALAR_W(48));
      SHA256_SCALAR_ROUND(h, a, b, c, d, e, f, g, 0x1e376c08U, SHA256_SCALAR_W(49));
      SHA256_SCALAR_ROUND(g, h, a, b, c, d, e, f, 0x2748774cU, SHA256_SCALAR_W(50));
      SHA256_SCALAR_ROUND(f, g, h, a, b, c, d, e, 0x34b0bcb5U, SHA256_SCALAR_W(51));
      SHA256_SCALAR_ROUND(e, f, g, h, a, b, c, d, 0x391c0cb3U, SHA256_SCALAR_W(52));
      SHA256_SCALAR_ROUND(d, e, f, g, h, a, b, c, 0x4ed8aa4aU, SHA256_SCALAR_W(53));
      SHA256_SCALAR_ROUND(c, d, e, f, g, h, a, b, 0x5b9cca4fU, SHA256_SCALAR_W(54));
      SHA256_SCALAR_ROUND(b, c, d, e, f, g, h, a, 0x682e6ff3U, SHA256_SCALAR_W(55));
      SHA256_SCALAR_ROUND(a, b, c, d, e, f, g, h, 0x748f82eeU, SHA256_SCALAR_W(56));
      SHA256_SCALAR_ROUND(h, a, b, c, d, e, f, g, 0x78a5636fU, SHA256_SCALAR_W(57));
      SHA256_SCALAR_ROUND(g, h, a, b, c, d, e, f, 0x84c87814U, SHA256_SCALAR_W(58));
      SHA256_SCALAR_ROUND(f, g, h, a, b, c, d, e, 0x8cc70208U, SHA256_SCALAR_W(59));
      SHA256_SCALAR_ROUND(e, f, g, h, a, b, c, d, 0x90befffaU, SHA256_SCALAR_W(60));
      SHA256_SCALAR_ROUND(d, e, f, g, h, a, b, c, 0xa4506cebU, SHA256_SCALAR_W(61));
      SHA256_SCALAR_ROUND(c, d, e, f, g, h, a, b, 0xbef9a3f7U, SHA256_SCALAR_W(62));
      SHA256_SCALAR_ROUND(b, c, d, e, f, g, h, a, 0xc67178f2U, SHA256_SCALAR_W(63));

      a = (st[0] += a); b = (st[1] += b); c = (st[2] += c); d = (st[3] += d);
      e = (st[4] += e); f = (st[5] += f); g = (st[6] += g); h = (st[7] += h);
   }
}
#undef SHA256_SCALAR_ROUND
#undef SHA256_SCALAR_W

#endif

static void sha256_blocks(struct sha256_state *p, const uint8_t *in, size_t count)
{
#if defined(SHA_ARM_DISPATCH) || defined(SHA_X86_DISPATCH)
   if (cpu_features_get() & RETRO_SIMD_SHA256)
      while (count--)
      {
         sha256_block_hw(p->h, in);
         in += 64;
      }
   else
      sha256_scalar_blocks(p->h, in, count);
#elif defined(SHA_HAVE_ARM_PATH) || defined(SHA_HAVE_X86_PATH)
   while (count--)
   {
      sha256_block_hw(p->h, in);
      in += 64;
   }
#else
   sha256_scalar_blocks(p->h, in, count);
#endif
   p->inlen = 0;
}

static void sha256_block(struct sha256_state *p)
{
   sha256_blocks(p, p->in.u8, 1);
}

static void sha256_chunk(struct sha256_state *p,
      const uint8_t *s, size_t len)
{
   p->len += len;

   while (len)
   {
      size_t l   = 64 - p->inlen;

      if (!p->inlen && len >= 64)
      {
         size_t count = len / 64;
         sha256_blocks(p, s, count);
         s += count * 64;
         len -= count * 64;
         continue;
      }

      if (len < l)
         l       = len;

      memcpy(p->in.u8 + p->inlen, s, l);

      s         += l;
      p->inlen  += l;
      len       -= l;

      if (p->inlen == 64)
         sha256_block(p);
   }
}

static void sha256_final(struct sha256_state *p)
{
   uint64_t len;
   p->in.u8[p->inlen++] = 0x80;

   if (p->inlen > 56)
   {
      memset(p->in.u8 + p->inlen, 0, 64 - p->inlen);
      sha256_block(p);
   }

   memset(p->in.u8 + p->inlen, 0, 56 - p->inlen);

   len = p->len << 3;
   store32be(p->in.u32 + 14, (uint32_t)(len >> 32));
   store32be(p->in.u32 + 15, (uint32_t)len);
   sha256_block(p);
}

static void sha256_subhash(struct sha256_state *p, uint32_t *t)
{
   unsigned i;
   for (i = 0; i < 8; i++)
      store32be(t++, p->h[i]);
}

/**
 * sha256_hash:
 * @s                 : Output.
 * @in                : Input.
 * @size              : Size of @s.
 *
 * Hashes SHA256 and outputs a human readable string.
 **/
void sha256_stream_init(struct sha256_state *p, unsigned is224)
{
   /* in and w are written before they are read */
   p->len   = 0;
   p->inlen = 0;
   memcpy(p->h, is224 ? T_H224 : T_H, sizeof(T_H));
   p->is224 = is224 ? 1 : 0;
}

void sha256_stream_update(struct sha256_state *p,
      const uint8_t *data, size_t len)
{
   if (!len)
      return;
   sha256_chunk(p, data, len);
}

void sha256_stream_final(struct sha256_state *p, uint8_t *digest)
{
   unsigned i;
   unsigned words = p->is224 ? 7 : 8;

   sha256_final(p);

   for (i = 0; i < words; i++)
   {
      digest[4 * i    ] = (uint8_t)(p->h[i] >> 24);
      digest[4 * i + 1] = (uint8_t)(p->h[i] >> 16);
      digest[4 * i + 2] = (uint8_t)(p->h[i] >>  8);
      digest[4 * i + 3] = (uint8_t) p->h[i];
   }
}

void sha256_stream_block(struct sha256_state *p, const uint8_t *data)
{
   sha256_blocks(p, data, 1);
}

void sha256_hash(char *s, const uint8_t *in, size_t len)
{
   struct sha256_state sha;

   union
   {
      uint32_t u32[8];
      uint8_t u8[32];
   } shahash;

   sha256_init(&sha);
   sha256_chunk(&sha, in, len);
   sha256_final(&sha);
   sha256_subhash(&sha, shahash.u32);

   hash_digest_to_hex(s, shahash.u8, sizeof(shahash.u8));
}

/* SHA-1 implementation. */

/* Block size for the copying branch of sha1_calculate(). Heap rather
 * than stack, so it is bounded by what a read is worth rather than by
 * the frame budget, and the same 256 KB intfstream_crc_step() reads
 * for the same reason: both walk a whole scanned file. */
#define SHA1_FILE_BLOCK_SIZE (256 * 1024)

/*
 *  sha1.c
 *
 *  Copyright (C) 1998, 2009
 *  Paul E. Jones <paulej@packetizer.com>
 *  All Rights Reserved
 *
 *****************************************************************************
 *  $Id: sha1.c 12 2009-06-22 19:34:25Z paulej $
 *****************************************************************************
 *
 *  Description:
 *      This file implements the Secure Hashing Standard as defined
 *      in FIPS PUB 180-1 published April 17, 1995.
 *
 *      The Secure Hashing Standard, which uses the Secure Hashing
 *      Algorithm (SHA), produces a 160-bit message digest for a
 *      given data stream.  In theory, it is highly improbable that
 *      two messages will produce the same message digest.  Therefore,
 *      this algorithm can serve as a means of providing a "fingerprint"
 *      for a message.
 *
 *  Portability Issues:
 *      SHA-1 is defined in terms of 32-bit "words".  This code was
 *      written with the expectation that the processor has at least
 *      a 32-bit machine word size.  If the machine word size is larger,
 *      the code should still function properly.  One caveat to that
 *      is that the input functions taking characters and character
 *      arrays assume that only 8 bits of information are stored in each
 *      character.
 *
 *  Caveats:
 *      SHA-1 is designed to work with messages less than 2^64 bits
 *      long. Although SHA-1 allows a message digest to be generated for
 *      messages of any number of bits less than 2^64, this
 *      implementation only works with messages with a length that is a
 *      multiple of the size of an 8-bit character.
 *
 */



static void SHA1Reset(struct sha1_state *context)
{
   if (!context)
      return;

   context->length_low             = 0;
   context->length_high            = 0;
   context->block_index    = 0;

   context->digest[0]      = 0x67452301;
   context->digest[1]      = 0xEFCDAB89;
   context->digest[2]      = 0x98BADCFE;
   context->digest[3]      = 0x10325476;
   context->digest[4]      = 0xC3D2E1F0;

   context->computed   = 0;
   context->corrupted  = 0;
}

/* The block functions take a run of whole blocks straight from the
 * caller's buffer and keep the state in registers across it, with
 * nothing copied into the context and the instruction set asked about
 * once per run.
 *
 * The two-lane forms run two independent messages through the rounds
 * side by side. A round waits on the one before it, and the hardware
 * rounds have a latency of several cycles each, so a single message
 * leaves the unit idle most of the time; a second one fills it. They
 * serve SHA1DigestMany(). */
#if defined(SHA_HAVE_ARM_PATH)
static const uint32_t sha1_arm_k[4] =
{
   0x5A827999, 0x6ED9EBA1, 0x8F1BBCDC, 0xCA62C1D6
};

/* Round group i of one lane: the schedule, then four rounds. e1 is
 * taken from the current A, so it has to be read before the round
 * overwrites it. */
#define SHA1_ARM_GROUP(i, m, abcd, e) \
   do { \
      uint32x4_t _w; \
      uint32_t   _e1; \
      if ((i) >= 4) \
         m[(i) & 3] = vsha1su1q_u32( \
               vsha1su0q_u32(m[(i) & 3], m[((i) + 1) & 3], m[((i) + 2) & 3]), \
               m[((i) + 3) & 3]); \
      _w  = vaddq_u32(m[(i) & 3], vdupq_n_u32(sha1_arm_k[(i) / 5])); \
      _e1 = vsha1h_u32(vgetq_lane_u32(abcd, 0)); \
      if ((i) < 5) \
         abcd = vsha1cq_u32(abcd, e, _w); \
      else if ((i) < 10 || (i) >= 15) \
         abcd = vsha1pq_u32(abcd, e, _w); \
      else \
         abcd = vsha1mq_u32(abcd, e, _w); \
      e = _e1; \
   } while (0)

SHA_TARGET_ARM
static void sha1_hw_blocks(uint32_t *state, const uint8_t *in, size_t n)
{
   uint32x4_t abcd = vld1q_u32(state);
   uint32_t   e    = state[4];

   while (n--)
   {
      uint32x4_t m[4], abcd_save = abcd;
      uint32_t   e_save = e;
      unsigned   i;

      for (i = 0; i < 4; i++)
         m[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(in + 16 * i)));
      for (i = 0; i < 20; i++)
         SHA1_ARM_GROUP(i, m, abcd, e);
      abcd = vaddq_u32(abcd, abcd_save);
      e   += e_save;
      in  += 64;
   }
   vst1q_u32(state, abcd);
   state[4] = e;
}

SHA_TARGET_ARM
static void sha1_hw_blocks2(uint32_t *s0, uint32_t *s1,
      const uint8_t *p0, const uint8_t *p1, size_t n)
{
   uint32x4_t a0 = vld1q_u32(s0), a1 = vld1q_u32(s1);
   uint32_t   e0 = s0[4], e1 = s1[4];

   while (n--)
   {
      uint32x4_t m0[4], m1[4], a0_save = a0, a1_save = a1;
      uint32_t   e0_save = e0, e1_save = e1;
      unsigned   i;

      for (i = 0; i < 4; i++)
      {
         m0[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p0 + 16 * i)));
         m1[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p1 + 16 * i)));
      }
      for (i = 0; i < 20; i++)
      {
         SHA1_ARM_GROUP(i, m0, a0, e0);
         SHA1_ARM_GROUP(i, m1, a1, e1);
      }
      a0  = vaddq_u32(a0, a0_save);
      a1  = vaddq_u32(a1, a1_save);
      e0 += e0_save;
      e1 += e1_save;
      p0 += 64;
      p1 += 64;
   }
   vst1q_u32(s0, a0);
   vst1q_u32(s1, a1);
   s0[4] = e0;
   s1[4] = e1;
}
#elif defined(SHA_HAVE_X86_PATH)
/* SHA1RNDS4 takes the round function as an immediate, so the twenty
 * groups are written out rather than looped. */
#define SHA1_X86_GROUP(f, idx, m, abcd, ea, eb) \
   do { \
      __m128i _w, _t; \
      if ((idx) >= 4) \
      { \
         _w = _mm_sha1msg1_epu32(m[(idx) & 3], m[((idx) + 1) & 3]); \
         _w = _mm_xor_si128(_w, m[((idx) + 2) & 3]); \
         m[(idx) & 3] = _mm_sha1msg2_epu32(_w, m[((idx) + 3) & 3]); \
      } \
      if ((idx) == 0) \
         ea = _mm_add_epi32(ea, m[0]); \
      else \
         ea = _mm_sha1nexte_epu32(ea, m[(idx) & 3]); \
      eb   = abcd; \
      abcd = _mm_sha1rnds4_epu32(abcd, ea, (f)); \
      _t   = ea; ea = eb; eb = _t; \
   } while (0)

#define SHA1_X86_ROUNDS(G) \
   G(0,  0); G(0,  1); G(0,  2); G(0,  3); G(0,  4); \
   G(1,  5); G(1,  6); G(1,  7); G(1,  8); G(1,  9); \
   G(2, 10); G(2, 11); G(2, 12); G(2, 13); G(2, 14); \
   G(3, 15); G(3, 16); G(3, 17); G(3, 18); G(3, 19)

#define SHA1_X86_ONE(f, i) SHA1_X86_GROUP(f, i, m, abcd, ea, eb)
#define SHA1_X86_TWO(f, i) \
   SHA1_X86_GROUP(f, i, m0, a0, ea0, eb0); \
   SHA1_X86_GROUP(f, i, m1, a1, ea1, eb1)

/* A full 128-bit lane reverse rather than the per-word swap SHA-256
 * uses: SHA1RNDS4 consumes the message words in the opposite order
 * within the vector. */
#define SHA1_X86_MASK() _mm_set_epi64x( \
      (long long)0x0001020304050607ULL, (long long)0x08090a0b0c0d0e0fULL)

#ifdef _MSC_VER
/* The immediate-round macros deliberately contain constant branches. */
#pragma warning(push)
#pragma warning(disable: 4127)
#endif
SHA_TARGET_X86
static void sha1_hw_blocks(uint32_t *state, const uint8_t *in, size_t n)
{
   const __m128i mask = SHA1_X86_MASK();
   __m128i abcd = _mm_shuffle_epi32(
         _mm_loadu_si128((const __m128i *)(const void *)state), 0x1B);
   __m128i e    = _mm_set_epi32((int)state[4], 0, 0, 0);

   while (n--)
   {
      __m128i  m[4], ea = e, eb, abcd_save = abcd;
      unsigned i;

      for (i = 0; i < 4; i++)
         m[i] = _mm_shuffle_epi8(
               _mm_loadu_si128((const __m128i *)(const void *)(in + 16 * i)), mask);
      SHA1_X86_ROUNDS(SHA1_X86_ONE);
      e    = _mm_sha1nexte_epu32(ea, e);
      abcd = _mm_add_epi32(abcd, abcd_save);
      in  += 64;
   }
   _mm_storeu_si128((__m128i *)(void *)state, _mm_shuffle_epi32(abcd, 0x1B));
   state[4] = (uint32_t)_mm_extract_epi32(e, 3);
}

SHA_TARGET_X86
static void sha1_hw_blocks2(uint32_t *s0, uint32_t *s1,
      const uint8_t *p0, const uint8_t *p1, size_t n)
{
   const __m128i mask = SHA1_X86_MASK();
   __m128i a0 = _mm_shuffle_epi32(
         _mm_loadu_si128((const __m128i *)(const void *)s0), 0x1B);
   __m128i a1 = _mm_shuffle_epi32(
         _mm_loadu_si128((const __m128i *)(const void *)s1), 0x1B);
   __m128i e0 = _mm_set_epi32((int)s0[4], 0, 0, 0);
   __m128i e1 = _mm_set_epi32((int)s1[4], 0, 0, 0);

   while (n--)
   {
      __m128i  m0[4], m1[4], ea0 = e0, ea1 = e1, eb0, eb1;
      __m128i  a0_save = a0, a1_save = a1;
      unsigned i;

      for (i = 0; i < 4; i++)
      {
         m0[i] = _mm_shuffle_epi8(
               _mm_loadu_si128((const __m128i *)(const void *)(p0 + 16 * i)), mask);
         m1[i] = _mm_shuffle_epi8(
               _mm_loadu_si128((const __m128i *)(const void *)(p1 + 16 * i)), mask);
      }
      SHA1_X86_ROUNDS(SHA1_X86_TWO);
      e0  = _mm_sha1nexte_epu32(ea0, e0);
      e1  = _mm_sha1nexte_epu32(ea1, e1);
      a0  = _mm_add_epi32(a0, a0_save);
      a1  = _mm_add_epi32(a1, a1_save);
      p0 += 64;
      p1 += 64;
   }
   _mm_storeu_si128((__m128i *)(void *)s0, _mm_shuffle_epi32(a0, 0x1B));
   _mm_storeu_si128((__m128i *)(void *)s1, _mm_shuffle_epi32(a1, 0x1B));
   s0[4] = (uint32_t)_mm_extract_epi32(e0, 3);
   s1[4] = (uint32_t)_mm_extract_epi32(e1, 3);
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif

#ifdef SHA_NEED_SCALAR
/* The 80 rounds unrolled over a 16-word schedule */
#define SHA1_SCALAR_ROL(x, n) (((uint32_t)(x) << (n)) | ((uint32_t)(x) >> (32 - (n))))
#define SHA1_SCALAR_F0(b, c, d) ((d) ^ ((b) & ((c) ^ (d))))
#define SHA1_SCALAR_F1(b, c, d) ((b) ^ (c) ^ (d))
#define SHA1_SCALAR_F2(b, c, d) (((b) & (c)) | ((d) & ((b) | (c))))
#define SHA1_SCALAR_W(t) (x = w[((t) - 3) & 15] ^ w[((t) - 8) & 15] \
      ^ w[((t) - 14) & 15] ^ w[(t) & 15], \
      w[(t) & 15] = SHA1_SCALAR_ROL(x, 1))
#define SHA1_SCALAR_ROUND(a, b, c, d, e, f, k, v) do { \
   e += SHA1_SCALAR_ROL(a, 5) + f(b, c, d) + (k) + (v); \
   b  = SHA1_SCALAR_ROL(b, 30); \
} while (0)
static void sha1_scalar_blocks(uint32_t *digest, const uint8_t *block, size_t n)
{
   uint32_t w[16];
   uint32_t a, b, c, d, e, x;
   unsigned t;

   for (; n; n--, block += 64)
   {
      for (t = 0; t < 16; t++)
      {
         uint32_t word;
         memcpy(&word, block + t * 4, sizeof(word));
         w[t] = swap_if_little32(word);
      }

      a = digest[0];
      b = digest[1];
      c = digest[2];
      d = digest[3];
      e = digest[4];

      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F0, 0x5A827999U, w[0]);
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F0, 0x5A827999U, w[1]);
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F0, 0x5A827999U, w[2]);
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F0, 0x5A827999U, w[3]);
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F0, 0x5A827999U, w[4]);
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F0, 0x5A827999U, w[5]);
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F0, 0x5A827999U, w[6]);
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F0, 0x5A827999U, w[7]);
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F0, 0x5A827999U, w[8]);
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F0, 0x5A827999U, w[9]);
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F0, 0x5A827999U, w[10]);
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F0, 0x5A827999U, w[11]);
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F0, 0x5A827999U, w[12]);
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F0, 0x5A827999U, w[13]);
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F0, 0x5A827999U, w[14]);
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F0, 0x5A827999U, w[15]);
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F0, 0x5A827999U, SHA1_SCALAR_W(16));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F0, 0x5A827999U, SHA1_SCALAR_W(17));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F0, 0x5A827999U, SHA1_SCALAR_W(18));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F0, 0x5A827999U, SHA1_SCALAR_W(19));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(20));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(21));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(22));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(23));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(24));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(25));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(26));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(27));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(28));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(29));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(30));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(31));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(32));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(33));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(34));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(35));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(36));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(37));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(38));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F1, 0x6ED9EBA1U, SHA1_SCALAR_W(39));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(40));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(41));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(42));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(43));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(44));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(45));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(46));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(47));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(48));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(49));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(50));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(51));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(52));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(53));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(54));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(55));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(56));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(57));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(58));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F2, 0x8F1BBCDCU, SHA1_SCALAR_W(59));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(60));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(61));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(62));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(63));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(64));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(65));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(66));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(67));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(68));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(69));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(70));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(71));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(72));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(73));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(74));
      SHA1_SCALAR_ROUND(a, b, c, d, e, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(75));
      SHA1_SCALAR_ROUND(e, a, b, c, d, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(76));
      SHA1_SCALAR_ROUND(d, e, a, b, c, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(77));
      SHA1_SCALAR_ROUND(c, d, e, a, b, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(78));
      SHA1_SCALAR_ROUND(b, c, d, e, a, SHA1_SCALAR_F1, 0xCA62C1D6U, SHA1_SCALAR_W(79));

      digest[0] += a;
      digest[1] += b;
      digest[2] += c;
      digest[3] += d;
      digest[4] += e;
   }
}
#undef SHA1_SCALAR_ROUND
#undef SHA1_SCALAR_W
#undef SHA1_SCALAR_F2
#undef SHA1_SCALAR_F1
#undef SHA1_SCALAR_F0
#undef SHA1_SCALAR_ROL
#endif


/* Whole blocks from @in into @digest, the instruction set asked about
 * once for the run. */
static void sha1_blocks(uint32_t *digest, const uint8_t *in, size_t n)
{
   if (!n)
      return;
#if defined(SHA_ARM_DISPATCH) || defined(SHA_X86_DISPATCH)
   if (cpu_features_get() & RETRO_SIMD_SHA1)
      sha1_hw_blocks(digest, in, n);
   else
      sha1_scalar_blocks(digest, in, n);
#elif defined(SHA_HAVE_ARM_PATH) || defined(SHA_HAVE_X86_PATH)
   sha1_hw_blocks(digest, in, n);
#else
   sha1_scalar_blocks(digest, in, n);
#endif
}

static void SHA1ProcessMessageBlock(struct sha1_state *context)
{
   sha1_blocks(context->digest, context->block, 1);
   context->block_index = 0;
}

static void SHA1PadMessage(struct sha1_state *context)
{
   if (!context)
      return;

   /*
    *  Check to see if the current message block is too small to hold
    *  the initial padding bits and length.  If so, we will pad the
    *  block, process it, and then continue padding into a second
    *  block.
    */
   context->block[context->block_index++] = 0x80;

   /* The index has already advanced past the 0x80, so the block is out
    * of room only above 56: at exactly 56 the eight length octets fill
    * 56..63 and no second block is needed. */
   if (context->block_index > 56)
   {
      while (context->block_index < 64)
         context->block[context->block_index++] = 0;

      SHA1ProcessMessageBlock(context);
   }

   while (context->block_index < 56)
      context->block[context->block_index++] = 0;

   /*  Store the message length as the last 8 octets */
   context->block[56] = (context->length_high >> 24) & 0xFF;
   context->block[57] = (context->length_high >> 16) & 0xFF;
   context->block[58] = (context->length_high >> 8) & 0xFF;
   context->block[59] = (context->length_high) & 0xFF;
   context->block[60] = (context->length_low >> 24) & 0xFF;
   context->block[61] = (context->length_low >> 16) & 0xFF;
   context->block[62] = (context->length_low >> 8) & 0xFF;
   context->block[63] = (context->length_low) & 0xFF;

   SHA1ProcessMessageBlock(context);
}

static int SHA1Result(struct sha1_state *context, unsigned char digest[20])
{
   unsigned i;

   if (context->corrupted)
      return 0;

   if (!context->computed)
   {
      SHA1PadMessage(context);
      context->computed = 1;
   }

   if (digest)
   {
      /* Convert digest to byte array */
      for (i = 0; i < 20; i++)
      {
         digest[i] = (unsigned char)
            ((context->digest[i>>2] >> 8 * (3 - (i & 0x03))) & 0xFF);
      }
   }

   return 1;
}

static void SHA1Input(struct sha1_state *context,
      const unsigned char *message_array,
      unsigned len)
{
   uint64_t total;
   uint64_t next;

   if (!len)
      return;

   if (context->computed || context->corrupted)
   {
      context->corrupted = 1;
      return;
   }

   /* The bit count is carried as two 32-bit halves, so advance it once
    * for the whole call. Wrapping past 2^64 bits is the length limit
    * the algorithm is defined up to. */
   total = ((uint64_t)context->length_high << 32) | context->length_low;
   next  = total + ((uint64_t)len << 3);

   if (next < total)
   {
      context->corrupted = 1;
      return;
   }

   context->length_high = (uint32_t)(next >> 32);
   context->length_low  = (uint32_t)next;

   while (len)
   {
      unsigned l = 64 - (unsigned)context->block_index;

      /* Whole blocks are hashed where they lie */
      if (l == 64 && len >= 64)
      {
         unsigned whole = len & ~63u;
         sha1_blocks(context->digest, message_array, whole / 64);
         message_array += whole;
         len           -= whole;
         continue;
      }

      if (len < l)
         l = len;

      memcpy(context->block + context->block_index,
            message_array, l);

      message_array                += l;
      context->block_index += (int)l;
      len                          -= l;

      if (context->block_index == 64)
         SHA1ProcessMessageBlock(context);
   }
}

void sha1_stream_init(struct sha1_state *p)
{
   SHA1Reset(p);
}

void sha1_stream_update(struct sha1_state *p,
      const uint8_t *data, size_t len)
{
   /* SHA1Input() counts in a 32-bit pair, so hand it the data in
    * pieces small enough that one call cannot overflow the count. */
   while (len)
   {
      unsigned l = (len > 0x20000000u) ? 0x20000000u : (unsigned)len;
      SHA1Input(p, data, l);
      data += l;
      len  -= l;
   }
}

bool sha1_stream_final(struct sha1_state *p, uint8_t *digest)
{
   return SHA1Result(p, digest) ? true : false;
}

void sha1_stream_block(struct sha1_state *p, const uint8_t *data)
{
   memcpy(p->block, data, 64);
   p->block_index = 64;
   SHA1ProcessMessageBlock(p);
}

static const uint32_t sha1_iv[5] =
{
   0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0
};

/* The last @len % 64 octets of a @len octet message, at @tail, padded
 * into one or two blocks at @out. Returns the blocks. */
static size_t sha1_pad(uint8_t *out, const uint8_t *tail, size_t len)
{
   size_t   rest = len % 64;
   size_t   n    = rest < 56 ? 1 : 2;
   uint64_t bits = (uint64_t)len << 3;
   unsigned i;

   if (rest)
      memcpy(out, tail, rest);
   out[rest] = 0x80;
   memset(out + rest + 1, 0, n * 64 - rest - 1 - 8);
   for (i = 0; i < 8; i++)
      out[n * 64 - 1 - i] = (uint8_t)(bits >> (8 * i));
   return n;
}

static void sha1_out(const uint32_t *state, uint8_t *digest)
{
   unsigned i;
   for (i = 0; i < 20; i++)
      digest[i] = (uint8_t)(state[i >> 2] >> (8 * (3 - (i & 3))));
}

void SHA1Digest(const uint8_t* data, size_t len, uint8_t digest[20])
{
   uint32_t state[5];
   uint8_t  last[128];
   size_t   whole = len & ~(size_t)63;

   memcpy(state, sha1_iv, sizeof(state));
   sha1_blocks(state, data, whole / 64);
   sha1_blocks(state, last, sha1_pad(last, data + whole, len));
   sha1_out(state, digest);
}

void SHA1DigestMany(const uint8_t *data, size_t stride, size_t len,
      unsigned n, uint8_t *digests)
{
   unsigned i = 0;
#if defined(SHA_HAVE_ARM_PATH) || defined(SHA_HAVE_X86_PATH)
#if defined(SHA_ARM_DISPATCH) || defined(SHA_X86_DISPATCH)
   if (cpu_features_get() & RETRO_SIMD_SHA1)
#endif
   {
      size_t whole = len & ~(size_t)63;
      for (; i + 2 <= n; i += 2)
      {
         const uint8_t *p0 = data + (size_t)i * stride;
         const uint8_t *p1 = p0 + stride;
         uint32_t       s0[5], s1[5];
         uint8_t        l0[128], l1[128];
         size_t         k;

         memcpy(s0, sha1_iv, sizeof(s0));
         memcpy(s1, sha1_iv, sizeof(s1));
         sha1_hw_blocks2(s0, s1, p0, p1, whole / 64);
         k = sha1_pad(l0, p0 + whole, len);
         sha1_pad(l1, p1 + whole, len);
         sha1_hw_blocks2(s0, s1, l0, l1, k);
         sha1_out(s0, digests + 20 * (size_t)i);
         sha1_out(s1, digests + 20 * (size_t)i + 20);
      }
   }
#endif
   for (; i < n; i++)
      SHA1Digest(data + (size_t)i * stride, len, digests + 20 * (size_t)i);
}

int sha1_calculate(const char *path, char *result)
{
   struct sha1_state sha;
   unsigned char *buff = NULL;
   /* Ask for a mapping: where the platform provides one the whole
    * file is already addressable and there is nothing to copy. */
   RFILE *fd = filestream_open(path,
         RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);

   if (!fd)
      goto error;

   SHA1Reset(&sha);

   /* Hashed where it lies when the stream can lend it - a mapping, or
    * a network stream's read-ahead - and a block at a time through a
    * heap buffer otherwise: as unsigned char buff[4096] this was a
    * 4304-byte frame, over half of the 8 KiB a GEKKO thread gets (the
    * GEKKO STACKSIZE in rthreads.c). A block far larger than a page
    * keeps the number of reads down, which is what this path costs on
    * a VFS where each one is a round trip. */
   for (;;)
   {
      const uint8_t *ptr = NULL;
      int64_t        n   = filestream_view(fd, SHA1_FILE_BLOCK_SIZE, &ptr);

      if (n < 0)
      {
         if (     !buff
               && !(buff = (unsigned char*)malloc(SHA1_FILE_BLOCK_SIZE)))
            goto error;
         if ((n = filestream_read(fd, buff, SHA1_FILE_BLOCK_SIZE)) < 0)
            goto error;
         ptr = buff;
      }
      if (!n)
         break;
      SHA1Input(&sha, ptr, (unsigned)n);
   }
   free(buff);
   buff = NULL;

   if (!SHA1Result(&sha, NULL))
      goto error;

   sprintf(result, "%08X%08X%08X%08X%08X",
         (unsigned)sha.digest[0],
         (unsigned)sha.digest[1],
         (unsigned)sha.digest[2],
         (unsigned)sha.digest[3], (unsigned)sha.digest[4]);

   filestream_close(fd);
   return 0;

error:
   free(buff);
   if (fd)
      filestream_close(fd);
   return -1;
}

#if defined(__SSE2__) || (defined(_MSC_VER) && (defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)))

#if _MSC_VER
#define DJB2_ALIGN(x) __declspec(align(x))
#else
#define DJB2_ALIGN(x) __attribute__((aligned(x)))
#endif

static const DJB2_ALIGN(16) uint32_t DJB2_W8[8] = {
   0xEC41D4E1, /* 33^7 */
   0x4CFA3CC1, /* 33^6 */
   0x025528A1, /* 33^5 */
   0x00121881, /* 33^4 */
   0x00008C61, /* 33^3 */
   0x00000441, /* 33^2 */
   0x00000021, /* 33^1 */
   0x00000001, /* 33^0 */
};
#endif

uint32_t djb2_calculate(const char *str)
{
   uint32_t h = 5381;
   const unsigned char *p = (const unsigned char*)str;
#if defined(__SSE2__) || (defined(_MSC_VER) && (defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)))
   __m128i w_lo = _mm_load_si128((const __m128i *)&DJB2_W8[0]);
   __m128i w_hi = _mm_load_si128((const __m128i *)&DJB2_W8[4]);
   size_t len   = strlen((const char*)p);
   const unsigned char *end8 = p + (len & ~(size_t)7);

   while (p < end8)
   {
      uint32_t sum = 0;
      __m128i raw  = _mm_loadl_epi64((const __m128i *)p);
      __m128i zero = _mm_setzero_si128();
      __m128i b16  = _mm_unpacklo_epi8(raw, zero);
      __m128i b_lo = _mm_unpacklo_epi16(b16, zero);
      __m128i b_hi = _mm_unpackhi_epi16(b16, zero);

     /* _mm_mul_epu32 multiplies lanes 0,2 → 64-bit results.
      * Shuffle to access lanes 1,3. */
      __m128i p02_lo = _mm_mul_epu32(b_lo, w_lo);
      __m128i p13_lo = _mm_mul_epu32(_mm_shuffle_epi32(b_lo, 0xF5),
                                     _mm_shuffle_epi32(w_lo, 0xF5));
      __m128i p02_hi = _mm_mul_epu32(b_hi, w_hi);
      __m128i p13_hi = _mm_mul_epu32(_mm_shuffle_epi32(b_hi, 0xF5),
                                     _mm_shuffle_epi32(w_hi, 0xF5));
      sum += (uint32_t)_mm_cvtsi128_si32(p02_lo);
      sum += (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(p02_lo, 8));
      sum += (uint32_t)_mm_cvtsi128_si32(p13_lo);
      sum += (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(p13_lo, 8));
      sum += (uint32_t)_mm_cvtsi128_si32(p02_hi);
      sum += (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(p02_hi, 8));
      sum += (uint32_t)_mm_cvtsi128_si32(p13_hi);
      sum += (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(p13_hi, 8));

      h    = h * UINT32_C(0x747C7101) + sum;
      p   += 8;
    }
#endif
    while (*p)
        h = (h << 5) + h + *p++;
    return h;
}

/* SHA-512 / SHA-384 */

static uint64_t sha512_load64(const uint8_t *p)
{
   unsigned i;
   uint64_t v = 0;
   for (i = 0; i < 8; i++)
      v = (v << 8) | p[i];
   return v;
}

static void sha512_store64(uint8_t *p, uint64_t v)
{
   unsigned i;
   for (i = 8; i-- > 0; )
   {
      p[i] = (uint8_t)v;
      v  >>= 8;
   }
}

#define U64(hi, lo) (((uint64_t)(hi) << 32) | (uint32_t)(lo))

static const uint64_t sha512_k[80] = {
   U64(0x428a2f98,0xd728ae22), U64(0x71374491,0x23ef65cd), U64(0xb5c0fbcf,0xec4d3b2f), U64(0xe9b5dba5,0x8189dbbc),
   U64(0x3956c25b,0xf348b538), U64(0x59f111f1,0xb605d019), U64(0x923f82a4,0xaf194f9b), U64(0xab1c5ed5,0xda6d8118),
   U64(0xd807aa98,0xa3030242), U64(0x12835b01,0x45706fbe), U64(0x243185be,0x4ee4b28c), U64(0x550c7dc3,0xd5ffb4e2),
   U64(0x72be5d74,0xf27b896f), U64(0x80deb1fe,0x3b1696b1), U64(0x9bdc06a7,0x25c71235), U64(0xc19bf174,0xcf692694),
   U64(0xe49b69c1,0x9ef14ad2), U64(0xefbe4786,0x384f25e3), U64(0x0fc19dc6,0x8b8cd5b5), U64(0x240ca1cc,0x77ac9c65),
   U64(0x2de92c6f,0x592b0275), U64(0x4a7484aa,0x6ea6e483), U64(0x5cb0a9dc,0xbd41fbd4), U64(0x76f988da,0x831153b5),
   U64(0x983e5152,0xee66dfab), U64(0xa831c66d,0x2db43210), U64(0xb00327c8,0x98fb213f), U64(0xbf597fc7,0xbeef0ee4),
   U64(0xc6e00bf3,0x3da88fc2), U64(0xd5a79147,0x930aa725), U64(0x06ca6351,0xe003826f), U64(0x14292967,0x0a0e6e70),
   U64(0x27b70a85,0x46d22ffc), U64(0x2e1b2138,0x5c26c926), U64(0x4d2c6dfc,0x5ac42aed), U64(0x53380d13,0x9d95b3df),
   U64(0x650a7354,0x8baf63de), U64(0x766a0abb,0x3c77b2a8), U64(0x81c2c92e,0x47edaee6), U64(0x92722c85,0x1482353b),
   U64(0xa2bfe8a1,0x4cf10364), U64(0xa81a664b,0xbc423001), U64(0xc24b8b70,0xd0f89791), U64(0xc76c51a3,0x0654be30),
   U64(0xd192e819,0xd6ef5218), U64(0xd6990624,0x5565a910), U64(0xf40e3585,0x5771202a), U64(0x106aa070,0x32bbd1b8),
   U64(0x19a4c116,0xb8d2d0c8), U64(0x1e376c08,0x5141ab53), U64(0x2748774c,0xdf8eeb99), U64(0x34b0bcb5,0xe19b48a8),
   U64(0x391c0cb3,0xc5c95a63), U64(0x4ed8aa4a,0xe3418acb), U64(0x5b9cca4f,0x7763e373), U64(0x682e6ff3,0xd6b2b8a3),
   U64(0x748f82ee,0x5defb2fc), U64(0x78a5636f,0x43172f60), U64(0x84c87814,0xa1f0ab72), U64(0x8cc70208,0x1a6439ec),
   U64(0x90befffa,0x23631e28), U64(0xa4506ceb,0xde82bde9), U64(0xbef9a3f7,0xb2c67915), U64(0xc67178f2,0xe372532b),
   U64(0xca273ece,0xea26619c), U64(0xd186b8c7,0x21c0c207), U64(0xeada7dd6,0xcde0eb1e), U64(0xf57d4f7f,0xee6ed178),
   U64(0x06f067aa,0x72176fba), U64(0x0a637dc5,0xa2c898a6), U64(0x113f9804,0xbef90dae), U64(0x1b710b35,0x131c471b),
   U64(0x28db77f5,0x23047d84), U64(0x32caab7b,0x40c72493), U64(0x3c9ebe0a,0x15c9bebc), U64(0x431d67c4,0x9c100d4c),
   U64(0x4cc5d4be,0xcb3e42b6), U64(0x597f299c,0xfc657e2a), U64(0x5fcb6fab,0x3ad6faec), U64(0x6c44198c,0x4a475817)
};

#define ROTR64(x, n) (((x) >> (n)) | ((x) << (64 - (n))))
#define CH(x, y, z)  (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define SHA512_BSIG0(x) (ROTR64(x, 28) ^ ROTR64(x, 34) ^ ROTR64(x, 39))
#define SHA512_BSIG1(x) (ROTR64(x, 14) ^ ROTR64(x, 18) ^ ROTR64(x, 41))
#define SHA512_SSIG0(x) (ROTR64(x,  1) ^ ROTR64(x,  8) ^ ((x) >> 7))
#define SHA512_SSIG1(x) (ROTR64(x, 19) ^ ROTR64(x, 61) ^ ((x) >> 6))

static void sha512_block(struct sha512_state *p, const uint8_t *d)
{
   uint64_t w[80];
   uint64_t a, b, c, dd, e, f, g, h;
   unsigned i;

   for (i = 0; i < 16; i++)
      w[i] = sha512_load64(d + 8 * i);
   for (i = 16; i < 80; i++)
      w[i] = SHA512_SSIG1(w[i - 2]) + w[i - 7] + SHA512_SSIG0(w[i - 15]) + w[i - 16];

   a = p->h[0]; b = p->h[1]; c = p->h[2]; dd = p->h[3];
   e = p->h[4]; f = p->h[5]; g = p->h[6]; h  = p->h[7];

#define SHA512_STEP(a, b, c, d, e, f, g, h, i)                         \
   do {                                                                \
      uint64_t t1 = h + SHA512_BSIG1(e) + CH(e, f, g) + sha512_k[i] + w[i];   \
      uint64_t t2 = SHA512_BSIG0(a) + MAJ(a, b, c);                            \
      d += t1;                                                         \
      h  = t1 + t2;                                                    \
   } while (0)

   /* Eight rounds per trip with the registers renamed in place of
    * rotating them. */
   for (i = 0; i < 80; i += 8)
   {
      SHA512_STEP(a, b, c, dd, e, f, g, h, i);
      SHA512_STEP(h, a, b, c, dd, e, f, g, i + 1);
      SHA512_STEP(g, h, a, b, c, dd, e, f, i + 2);
      SHA512_STEP(f, g, h, a, b, c, dd, e, i + 3);
      SHA512_STEP(e, f, g, h, a, b, c, dd, i + 4);
      SHA512_STEP(dd, e, f, g, h, a, b, c, i + 5);
      SHA512_STEP(c, dd, e, f, g, h, a, b, i + 6);
      SHA512_STEP(b, c, dd, e, f, g, h, a, i + 7);
   }
#undef SHA512_STEP

   p->h[0] += a; p->h[1] += b; p->h[2] += c; p->h[3] += dd;
   p->h[4] += e; p->h[5] += f; p->h[6] += g; p->h[7] += h;
}

void sha512_stream_init(struct sha512_state *p, unsigned is384)
{
   if (is384)
   {
      p->h[0] = U64(0xcbbb9d5d,0xc1059ed8); p->h[1] = U64(0x629a292a,0x367cd507);
      p->h[2] = U64(0x9159015a,0x3070dd17); p->h[3] = U64(0x152fecd8,0xf70e5939);
      p->h[4] = U64(0x67332667,0xffc00b31); p->h[5] = U64(0x8eb44a87,0x68581511);
      p->h[6] = U64(0xdb0c2e0d,0x64f98fa7); p->h[7] = U64(0x47b5481d,0xbefa4fa4);
   }
   else
   {
      p->h[0] = U64(0x6a09e667,0xf3bcc908); p->h[1] = U64(0xbb67ae85,0x84caa73b);
      p->h[2] = U64(0x3c6ef372,0xfe94f82b); p->h[3] = U64(0xa54ff53a,0x5f1d36f1);
      p->h[4] = U64(0x510e527f,0xade682d1); p->h[5] = U64(0x9b05688c,0x2b3e6c1f);
      p->h[6] = U64(0x1f83d9ab,0xfb41bd6b); p->h[7] = U64(0x5be0cd19,0x137e2179);
   }
   p->len    = 0;
   p->buflen = 0;
   p->is384  = is384;
}

void sha512_stream_update(struct sha512_state *p,
      const uint8_t *data, size_t len)
{
   /* An empty update may carry a NULL pointer (a PRF with no second
    * seed); nothing to copy, and memcpy must not see it. */
   if (!len)
      return;
   p->len += len;
   if (p->buflen)
   {
      size_t take = 128 - p->buflen;
      if (take > len)
         take = len;
      memcpy(p->buf + p->buflen, data, take);
      p->buflen += (unsigned)take;
      data      += take;
      len       -= take;
      if (p->buflen < 128)
         return;
      sha512_block(p, p->buf);
      p->buflen = 0;
   }
   while (len >= 128)
   {
      sha512_block(p, data);
      data += 128;
      len  -= 128;
   }
   if (len)
   {
      memcpy(p->buf, data, len);
      p->buflen = (unsigned)len;
   }
}

void sha512_stream_final(struct sha512_state *p, uint8_t *digest)
{
   unsigned i;
   unsigned n = p->is384 ? 6 : 8;
   uint64_t bits = p->len * 8;

   p->buf[p->buflen++] = 0x80;
   if (p->buflen > 112)
   {
      memset(p->buf + p->buflen, 0, 128 - p->buflen);
      sha512_block(p, p->buf);
      p->buflen = 0;
   }
   memset(p->buf + p->buflen, 0, 128 - p->buflen);
   /* 128-bit length; the high 64 bits are zero for anything we hash. */
   sha512_store64(p->buf + 120, bits);
   sha512_block(p, p->buf);

   for (i = 0; i < n; i++)
      sha512_store64(digest + 8 * i, p->h[i]);
   memset(p, 0, sizeof(*p));
}
