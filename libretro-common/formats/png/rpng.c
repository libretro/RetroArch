/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rpng.c).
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

/* rpng -- PNG decoder.
 *
 * What it implements: all PNG colour types at their legal bit depths
 * (greyscale 1-16, palette 1-8, RGB / greyscale+alpha / RGBA at 8 and
 * 16 bits), tRNS transparency, Adam7 interlacing, incremental decoding
 * over partially resident buffers (rpng_set_avail), and packed 32-bit
 * colour/alpha output in the requested channel order, with an optional
 * packed-XRGB2101010 path for 16-bit sources.
 * APNG animation streaming lives in rpng_apng.c and a PNG encoder in
 * rpng_encode.c.
 *
 * Colour management: an image tagged with iCCP (matrix/TRC
 * profiles), cHRM or gAMA is converted to sRGB - a palette once,
 * other pixels a row at a time as they are made; sRGB, cICP and
 * untagged images are left as they are.
 *
 * What it does not implement: 16-bit-per-channel output beyond the
 * XRGB2101010 path, and MNG/JNG.
 */

#ifdef DEBUG
#include <stdio.h>
#endif
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef GEKKO
#include <malloc.h>
#endif

/* SIMD acceleration: SSE2 on x86/x86-64, NEON on ARM.  MSVC does not
 * define __SSE2__ itself; retro_environment.h spells its x64 and
 * /arch:SSE2 targets that way, as pixconv.c and the audio converters
 * rely on.  Griffin includes it first, so this keeps the file compiled
 * on its own on the same path as the unity build. */
#include <retro_environment.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#define RPNG_SIMD_SSE2 1
/* SSSE3's byte shuffle turns the 8-bit RGB and RGBA row conversions
 * into one instruction per four pixels.  A stock x86-64 build has no
 * flag enabling it, so where the toolchain can build a function for
 * SSSE3 without one, the choice is made per decode at run time (see
 * rpng_process_init).  Same predicate shape as the CRC32 hash in
 * encoding_deflate.c, for the same reason: Clang reports itself as GCC
 * 4.2 forever, so a bare version comparison would reject every Clang
 * build. */
#if defined(__SSSE3__)
#include <tmmintrin.h>
#define RPNG_SSSE3 1
#define RPNG_SSSE3_TARGET
#elif defined(__has_attribute) && defined(__has_include)
#if __has_attribute(target) && __has_include(<tmmintrin.h>)
#include <tmmintrin.h>
#define RPNG_SSSE3 1
#define RPNG_SSSE3_RUNTIME 1
#define RPNG_SSSE3_TARGET __attribute__((target("ssse3")))
#endif
#elif !defined(__clang__) && defined(__GNUC__) \
   && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 9))
#include <tmmintrin.h>
#define RPNG_SSSE3 1
#define RPNG_SSSE3_RUNTIME 1
#define RPNG_SSSE3_TARGET __attribute__((target("ssse3")))
#endif
#if !defined(__ORBIS__) && defined(__has_attribute) && defined(__has_include)
#if __has_attribute(target) && __has_include(<immintrin.h>)
#include <immintrin.h>
#define RPNG_AVX2 1
#endif
#endif
#if defined(RPNG_SSSE3_RUNTIME) || defined(RPNG_AVX2)
#include <features/features_cpu.h>
#endif
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
#if !defined(VITA) && !defined(WEBOS) && !defined(HAVE_LIBNX)
#include <arm_neon.h>
#define RPNG_SIMD_NEON 1
#endif
#endif

#include <boolean.h>
#include <retro_endianness.h>
#include <formats/image.h>
#include <formats/rpng.h>
#include <streams/trans_stream.h>
#include <formats/image_cms.h>

#include "rpng_internal.h"

/* Branchless Paeth predictor.
 *
 * filters.h's paeth() is shared with the scaler and resampler and is
 * left alone; this is the same function written without the two
 * unpredictable branches.  Image data makes the a/b/c choice close to
 * random, so those branches mispredict constantly - dropping them is
 * worth 1.4x-1.8x on the scalar path depending on stride, which is what
 * platforms without SSE2 or NEON run.
 *
 * Distances used by the scalar predictor:
 *   pa = |b - c|, pb = |a - c|, pc = |(b - c) + (a - c)|
 * Selection order is a, then b, then c, matching the spec. */
static INLINE int rpng_paeth(int a, int b, int c)
{
   int pa   = b - c;
   int pb   = a - c;
   int pc   = pa + pb;
   int apa  = pa < 0 ? -pa : pa;
   int apb  = pb < 0 ? -pb : pb;
   int apc  = pc < 0 ? -pc : pc;
   /* All-ones masks: "do not pick a" and "pick c over b". */
   int nota = -(int)((apa > apb) | (apa > apc));
   int pick = -(int)(apb > apc);
   int bc   = (b & ~pick) | (c & pick);
   return (a & ~nota) | (bc & nota);
}

enum png_ihdr_color_type
{
   PNG_IHDR_COLOR_GRAY       = 0,
   PNG_IHDR_COLOR_RGB        = 2,
   PNG_IHDR_COLOR_PLT        = 3,
   PNG_IHDR_COLOR_GRAY_ALPHA = 4,
   PNG_IHDR_COLOR_RGBA       = 6
};

enum png_line_filter
{
   PNG_FILTER_NONE = 0,
   PNG_FILTER_SUB,
   PNG_FILTER_UP,
   PNG_FILTER_AVERAGE,
   PNG_FILTER_PAETH
};

enum png_chunk_type
{
   PNG_CHUNK_NOOP = 0,
   PNG_CHUNK_ERROR,
   PNG_CHUNK_IHDR,
   PNG_CHUNK_IDAT,
   PNG_CHUNK_PLTE,
   PNG_CHUNK_tRNS,
   PNG_CHUNK_cICP,
   PNG_CHUNK_cLLI,
   PNG_CHUNK_mDCV,
   PNG_CHUNK_gAMA,
   PNG_CHUNK_cHRM,
   PNG_CHUNK_sRGB,
   PNG_CHUNK_iCCP,
   PNG_CHUNK_IEND
};

struct adam7_pass
{
   unsigned x;
   unsigned y;
   unsigned stride_x;
   unsigned stride_y;
};

/* One IDAT payload's position in the caller's buffer.  The compressed
 * stream is no longer copied out of that buffer: the pointer handed to
 * rpng_set_buf_ptr is stable for the life of the decode (task_image
 * documents this - every nbio backend sizes or maps it up front, and
 * only the resident frontier moves), and the APNG path synthesises
 * each frame's PNG into a buffer that is only ever reallocated between
 * frames.  Offsets are kept relative to buff_start rather than as raw
 * pointers because buff_data advances as chunks are consumed. */
struct idat_span
{
   size_t   off;             /* payload start, relative to buff_start   */
   uint32_t len;
   uint32_t repeat;          /* additional equal-sized adjacent IDATs */
};

struct idat_spans
{
   struct idat_span *v;
   struct idat_span first[3];
   size_t n;
   size_t cap;               /* elements allocated                      */
   size_t total;             /* summed payload bytes across all spans   */
};

enum rpng_process_flags
{
   RPNG_PROCESS_FLAG_INFLATE_INITIALIZED    = (1 << 0),
   RPNG_PROCESS_FLAG_PASS_INITIALIZED       = (1 << 1),
   RPNG_PROCESS_FLAG_OUTPUT_INITIALIZED     = (1 << 2),
   RPNG_PROCESS_FLAG_FILTER_STARVED         = (1 << 3),
   RPNG_PROCESS_FLAG_TRNS_KEY               = (1 << 4)
};

/* Internal signal from the reverse-filter layer: not enough of the
 * stream has been inflated yet for the next scanline - come back after another inflate slice.
 * Deliberately -3: it travels the same int returns as
 * enum image_process_code, where -2 is already IMAGE_PROCESS_ERROR
 * and -1 IMAGE_PROCESS_ERROR_END. */
#define RPNG_FILTER_WAIT (-3)

struct rpng_process
{
   /* rpng_set_rows on an Adam7 image: passes 1-6 fill only even rows,
    * so they go to half, the even rows alone (its row r is the image's
    * 2r); pass 7's rows - the odd ones, whole - are unfiltered into
    * rows_out instead, and after each step p7_flush hands the new ones
    * out, each after the even row above it */
   uint32_t *half;
   uint32_t *rows_out;
   void    (*p7_flush)(void *user);
   /* Narrow even rows retain their PNG samples, including packed
    * indices. A zero pitch denotes rows already stored as pixels. */
   unsigned  half_pitch;
   unsigned  pass_line;
   void     *p7_user;
   const uint32_t *palette;
   /* tRNS colour key of a greyscale or truecolour image, resolved
    * in rpng_trns_key_resolve (RPNG_PROCESS_FLAG_TRNS_KEY): the
    * samples at the image's own depth, the three 8-bit samples of an
    * RGB8 row packed little-endian into trns_rgb8, and the output
    * word a matching pixel is stored as - the key colour, alpha 0. */
   uint16_t trns_key[3];
   uint32_t trns_rgb8;
   uint32_t trns_px;
#if defined(RPNG_SSSE3)
   /* the row conversions may use SSSE3; settled in rpng_process_init */
   bool ssse3;
#endif
#if defined(RPNG_AVX2)
   bool avx2;
#endif
   void *stream;
   const struct trans_stream_backend *stream_backend;
   /* In-place filters hold the previous row in the ring until its
    * successor has consumed it. Direct RGBA uses the output instead. */
   const uint8_t *prev_line;
   size_t         held;
   uint8_t *inflate_buf;      /* walking read cursor for the filters     */
   uint8_t *inflate_base;     /* fixed base shared by all Adam7 passes   */
   size_t restore_buf_size;
   /* Where the next unfiltered scanline's pixels land.  This is the
    * walking cursor that used to live in the CALLER'S pointer
    * (*data += width per line, subtracted back at the end): any
    * externally abandoned decode - a cancelled thumbnail task being
    * the everyday case - left the caller holding an interior
    * pointer, and freeing it corrupts the heap.  Manifested on
    * Windows as STATUS_HEAP_CORRUPTION (c0000374) at a later free in
    * task_image_load_free.  The caller's pointer now never moves. */
   uint32_t *out_cursor;
   size_t    out_stride;      /* pixels from one output row to the next:
                               * zero when scattering or rotating direct
                               * callback rows, twice the image stride
                               * for in-place Adam7 pass 7             */
   size_t    image_stride;    /* pixels from one row of the image to the
                               * next: its width, or what
                               * rpng_set_output was given               */
   size_t inflate_buf_size;   /* expected total inflated bytes (geometry) */
   size_t ring_size;          /* whole scanlines in the active pass, or
                               * the entire stream when it fits */
   size_t ring_capacity;      /* bytes before rounding to pass lines */
   size_t avail_in;
   size_t avail_out;
   size_t span_idx;          /* current IDAT span being fed             */
   uint32_t span_pos;        /* bytes of it already consumed            */
   unsigned image_width;     /* full width before Adam7 subdivision     */
   size_t inflate_alloc;     /* allocation includes any callback rows */
   size_t borrowed_end;      /* end of output kept intact across refills */
   size_t inflated_total;    /* monotone bytes produced by the stream   */
   size_t total_out;
   size_t pass_size;
   struct png_ihdr ihdr; /* uint32_t alignment */
   unsigned bpp;
   unsigned pitch;
   unsigned h;
   unsigned pass_pos;
   uint8_t flags;
   bool supports_rgba;
   bool want_10bit;
   struct rpng_pool *pool;   /* the rpng's, if it has one              */
   const image_cms_t *cms;   /* rpng's, for rows other than a palette's */
};

enum rpng_colour
{
   RPNG_COLOUR_GAMA = (1 << 0),
   RPNG_COLOUR_CHRM = (1 << 1),
   RPNG_COLOUR_SRGB = (1 << 2),
   RPNG_COLOUR_ICCP = (1 << 3),
   RPNG_COLOUR_CICP = (1 << 4)
};

enum rpng_flags
{
   RPNG_FLAG_HAS_IHDR = (1 << 0),
   RPNG_FLAG_HAS_IDAT = (1 << 1),
   RPNG_FLAG_HAS_IEND = (1 << 2),
   RPNG_FLAG_HAS_PLTE = (1 << 3),
   RPNG_FLAG_HAS_TRNS = (1 << 4),
   RPNG_FLAG_HAS_HDR  = (1 << 5),
   RPNG_FLAG_AVAIL_SET = (1 << 6), /* rpng_set_avail called: frontier
                                      is caller-driven, not whole-buffer */
   RPNG_FLAG_TRNS_KEY  = (1 << 7)  /* trns_key holds a colour key */
};

struct rpng
{
   /* In a still batch the decoder may live in the inflater's tail.
    * Only the decoder may release that stream, never the pool slot. */
   void *owned_stream;
   struct rpng_process *process;
   uint8_t *buff_data;
   uint8_t *buff_start;  /* fixed buffer base (buff_data advances)     */
   uint8_t *buff_end;
   /* Resident frontier for prefix decoding: the chunk walk reads only
    * bytes at or before avail_end, even when buff_end (the true file
    * end, known from the file size) lies further ahead.  A chunk that
    * extends past avail_end while more of the file is still to arrive
    * sets need_more instead of ending the walk, so a caller feeding a
    * growing buffer can retry.  Defaults to buff_end (whole buffer
    * resident) when never set. */
   uint8_t *avail_end;
   bool     need_more;   /* last iterate stopped at the resident wall */
   /* What the IDAT spans' offsets are relative to: buff_start, unless
    * rpng_add_idat_spans gave them a buffer of their own (an APNG
    * frame's data, read where it lies in the animation file). */
   const uint8_t *idat_base;
   struct rpng_pool *pool;     /* rpng_set_pool; NULL: plain malloc/free */
   struct idat_spans idat_buf; /* ptr alignment */
   uint32_t idat_left; /* payload still to offer in the current chunk */
   bool pixels_done;
   bool saw_actl;
   struct png_ihdr ihdr; /* uint32 alignment */
   uint16_t trns_key[3]; /* RPNG_FLAG_TRNS_KEY */
   /* Populated from cICP / cLLI / mDCV when present (RPNG_FLAG_HAS_HDR). */
   struct rpng_hdr_metadata hdr;
   /* Colour chunks before IDAT (RPNG_COLOUR_*), the iCCP profile's
    * compressed body where it lies, and the transform made from them */
   const uint8_t *iccp;
   uint32_t       iccp_len;
   uint32_t       gama;
   uint32_t       chrm[8];
   image_cms_t   *cms;
   const image_cms_t *cms_lent;  /* rpng_lend_cms */
   uint8_t        colour;
   uint8_t flags;
   bool supports_rgba;
   bool raw_colour;      /* rpng_set_raw_colour */
   /* rpng_set_output: the caller's memory the image decodes into, and its
    * row stride in pixels; NULL to allocate the image as usual. */
   uint32_t *out_dst;
   size_t    out_dst_stride;
   /* When set and the source is 16-bit, decode to packed XRGB2101010
    * (10-bit) instead of narrowing to 8-bit ARGB, so HDR PNGs can reach a
    * 10-bit display path. Ignored for 8-bit sources. */
   bool want_10bit;
   /* A row pair for callbacks, followed by any Adam7 storage. */
   const struct rpng_out_rows *rows;
   uint32_t *rows_buf;
   unsigned  rows_next;
   /* Zeroed with the decoder. process points here during a decode. */
   struct rpng_process state;
   uint32_t palette[256];
};

static const struct adam7_pass rpng_passes[] = {
   { 0, 0, 8, 8 },
   { 4, 0, 8, 8 },
   { 0, 4, 4, 8 },
   { 2, 0, 4, 4 },
   { 0, 2, 2, 4 },
   { 1, 0, 2, 2 },
   { 0, 1, 1, 2 },
};

static INLINE uint32_t rpng_dword_be(const uint8_t *buf)
{
   /* Each byte promotes to int, so a leading byte >= 0x80 shifted left by
    * 24 overflows a 32-bit signed int.  That is undefined behavior, and
    * UBSan flags it on the chunk-header path for any chunk whose length
    * or type byte has the high bit set.  Widen to uint32_t first. */
   return  ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16)
         | ((uint32_t)buf[2] <<  8) | ((uint32_t)buf[3] <<  0);
}

static INLINE uint16_t rpng_word_be(const uint8_t *buf)
{
   return (uint16_t)((buf[0] << 8) | (buf[1] << 0));
}

/* ---------------------------------------------------------------------------
 * SIMD-accelerated PNG filter reconstruction helpers
 * -------------------------------------------------------------------------*/

/* PNG Filter Up: out[i] = raw[i] + prior[i]
 * This is a pure vector add with no data dependency between bytes, making
 * it the most parallelisable of all PNG filters. */
static void rpng_filter_up(uint8_t *out,
      const uint8_t *raw,
      const uint8_t *prior,
      size_t len)
{
#if defined(RPNG_SIMD_SSE2)
   /* Four vectors per iteration: the loop is bound by load/store
    * throughput, and the wider body halves the per-16-byte loop
    * overhead against the single-vector form. */
   size_t i  = 0;
   for (; i + 64 <= len; i += 64)
   {
      __m128i r0 = _mm_loadu_si128((const __m128i*)(raw   + i));
      __m128i p0 = _mm_loadu_si128((const __m128i*)(prior + i));
      __m128i r1 = _mm_loadu_si128((const __m128i*)(raw   + i + 16));
      __m128i p1 = _mm_loadu_si128((const __m128i*)(prior + i + 16));
      __m128i r2 = _mm_loadu_si128((const __m128i*)(raw   + i + 32));
      __m128i p2 = _mm_loadu_si128((const __m128i*)(prior + i + 32));
      __m128i r3 = _mm_loadu_si128((const __m128i*)(raw   + i + 48));
      __m128i p3 = _mm_loadu_si128((const __m128i*)(prior + i + 48));
      _mm_storeu_si128((__m128i*)(out + i),      _mm_add_epi8(r0, p0));
      _mm_storeu_si128((__m128i*)(out + i + 16), _mm_add_epi8(r1, p1));
      _mm_storeu_si128((__m128i*)(out + i + 32), _mm_add_epi8(r2, p2));
      _mm_storeu_si128((__m128i*)(out + i + 48), _mm_add_epi8(r3, p3));
   }
   for (; i + 16 <= len; i += 16)
   {
      __m128i r  = _mm_loadu_si128((const __m128i*)(raw   + i));
      __m128i p  = _mm_loadu_si128((const __m128i*)(prior + i));
      _mm_storeu_si128((__m128i*)(out + i), _mm_add_epi8(r, p));
   }
   for (; i < len; i++)
      out[i] = raw[i] + prior[i];
#elif defined(RPNG_SIMD_NEON)
   size_t i  = 0;
   for (; i + 64 <= len; i += 64)
   {
      uint8x16_t r0 = vld1q_u8(raw   + i);
      uint8x16_t p0 = vld1q_u8(prior + i);
      uint8x16_t r1 = vld1q_u8(raw   + i + 16);
      uint8x16_t p1 = vld1q_u8(prior + i + 16);
      uint8x16_t r2 = vld1q_u8(raw   + i + 32);
      uint8x16_t p2 = vld1q_u8(prior + i + 32);
      uint8x16_t r3 = vld1q_u8(raw   + i + 48);
      uint8x16_t p3 = vld1q_u8(prior + i + 48);
      vst1q_u8(out + i,      vaddq_u8(r0, p0));
      vst1q_u8(out + i + 16, vaddq_u8(r1, p1));
      vst1q_u8(out + i + 32, vaddq_u8(r2, p2));
      vst1q_u8(out + i + 48, vaddq_u8(r3, p3));
   }
   for (; i + 16 <= len; i += 16)
   {
      uint8x16_t r  = vld1q_u8(raw   + i);
      uint8x16_t p  = vld1q_u8(prior + i);
      vst1q_u8(out + i, vaddq_u8(r, p));
   }
   for (; i < len; i++)
      out[i] = raw[i] + prior[i];
#else
   size_t i;
   for (i = 0; i < len; i++)
      out[i] = raw[i] + prior[i];
#endif
}

#if defined(RPNG_SIMD_SSE2) || defined(RPNG_SIMD_NEON)
/* Store exactly one pixel so the next raw sample stays intact. */
static INLINE void rpng_store_pixel(uint8_t *p, uint32_t v, unsigned bpp)
{
   if (bpp == 4)
      memcpy(p, &v, 4);
   else if (bpp == 3)
      memcpy(p, &v, 3);
   else if (bpp == 2)
      memcpy(p, &v, 2);
   else
      memcpy(p, &v, 1);
}

#endif

/* Sub, Average and Paeth depend on the previous pixel in the row.
 * Vector loads may span several pixels, but stores stop at the current
 * pixel so raw and decoded can alias. */
#if defined(RPNG_SIMD_SSE2)

/* Load 4 bytes (one RGBA pixel) and zero-extend each to 16 bits so that
 * the subsequent arithmetic has one byte of headroom (additions, shifts,
 * signed subtraction for Paeth) without overflowing. */
static INLINE __m128i rpng_load4_u8_to_u16(const uint8_t *p)
{
   /* memcpy into a properly-aligned temporary avoids UB from an
    * unaligned dereference of int32_t*.  The scanline buffer
    * (pngp->inflate_buf) is not guaranteed 4-byte aligned at the
    * start of every filter step, so casting directly would be
    * unsafe.  Compilers fold this to a single movd at -O2. */
   int32_t tmp;
   memcpy(&tmp, p, sizeof(tmp));
   return _mm_unpacklo_epi8(_mm_cvtsi32_si128(tmp), _mm_setzero_si128());
}

static INLINE void rpng_store_wide(uint8_t *p, __m128i v, unsigned bpp)
{
   if (bpp == 8)
      _mm_storel_epi64((__m128i*)p, v);
   else
   {
      uint32_t lo = (uint32_t)_mm_cvtsi128_si32(v);
      uint16_t hi = (uint16_t)_mm_extract_epi16(v, 2);
      memcpy(p, &lo, 4);
      memcpy(p + 4, &hi, 2);
   }
}

/* Write the low pixel lanes of a 16-bit-lane register back to memory
 * as packed u8. The predictor already wrapped each sum to a byte. */
static INLINE void rpng_store_pixel_u16_to_u8(uint8_t *p, __m128i v, unsigned bpp)
{
   __m128i packed = _mm_packus_epi16(v, _mm_setzero_si128());
   int32_t tmp    = _mm_cvtsi128_si32(packed);
   rpng_store_pixel(p, (uint32_t)tmp, bpp);
}

/* Load 8 bytes and zero-extend each to 16 bits, filling all 8 lanes.
 * Used by the Paeth kernel, which steps by the pixel stride (bpp) rather
 * than by the register width, so it wants the widest window it can get. */
static INLINE __m128i rpng_load8_u8_to_u16(const uint8_t *p)
{
   __m128i v = _mm_loadl_epi64((const __m128i*)p);
   return _mm_unpacklo_epi8(v, _mm_setzero_si128());
}

static INLINE void rpng_store8_u16_to_u8(uint8_t *p, __m128i v, unsigned bpp)
{
   rpng_store_wide(p, _mm_packus_epi16(v, v), bpp);
}

static INLINE void rpng_store_four(uint32_t *dst,
      size_t step, __m128i pixels)
{
   if (step == 1)
   {
      _mm_storeu_si128((__m128i*)dst, pixels);
      return;
   }
   dst[0]        = (uint32_t)_mm_cvtsi128_si32(pixels);
   dst[step]     = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(pixels, 4));
   dst[2 * step] = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(pixels, 8));
   dst[3 * step] = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(pixels, 12));
}

/* Sub and Average both fit in 8-bit lanes, so unlike Paeth they never
 * need the widening load.  Sub is a plain mod-256 add.  Average wants
 * floor((a + b) / 2). Carry complemented bytes so the rounding-up
 * average gives 255 - floor((a + b) / 2). Subtracting the residual
 * yields the complemented output, ready for the next pixel. Only
 * the store and the original upper row need a bitwise inversion.
 * Staying in u8 removes the unpack from the loop-carried chain and
 * doubles the useful lanes; see rpng_filter_paeth_simd for why a fixed
 * window may be stepped by an arbitrary stride. */
static INLINE __m128i rpng_load4_u8(const uint8_t *p)
{
   int32_t tmp;
   memcpy(&tmp, p, sizeof(tmp));
   return _mm_cvtsi32_si128(tmp);
}

static INLINE void rpng_store_pixel_u8(uint8_t *p, __m128i v, unsigned bpp)
{
   int32_t tmp = _mm_cvtsi128_si32(v);
   rpng_store_pixel(p, (uint32_t)tmp, bpp);
}

static void rpng_filter_sub_prefix1(uint8_t *decoded,
      const uint8_t *raw, size_t pitch)
{
   size_t i      = 0;
   __m128i carry = _mm_setzero_si128();
   for (; i + 16 <= pitch; i += 16)
   {
      __m128i x = _mm_loadu_si128((const __m128i*)(raw + i));
      x = _mm_add_epi8(x, _mm_slli_si128(x, 1));
      x = _mm_add_epi8(x, _mm_slli_si128(x, 2));
      x = _mm_add_epi8(x, _mm_slli_si128(x, 4));
      x = _mm_add_epi8(x, _mm_slli_si128(x, 8));
      x = _mm_add_epi8(x, carry);
      _mm_storeu_si128((__m128i*)(decoded + i), x);
      /* broadcast byte 15 (SSE2 has no byte splat) */
      carry = _mm_unpackhi_epi8(x, x);
      carry = _mm_shufflehi_epi16(carry, 0xFF);
      carry = _mm_shuffle_epi32(carry, 0xEE);
   }
   {
      uint8_t c = i ? decoded[i - 1] : 0;
      for (; i < pitch; i++)
      {
         c          = (uint8_t)(raw[i] + c);
         decoded[i] = c;
      }
   }
}

static void rpng_filter_sub_prefix2(uint8_t *decoded,
      const uint8_t *raw, size_t pitch)
{
   size_t i      = 0;
   __m128i carry = _mm_setzero_si128();
   for (; i + 16 <= pitch; i += 16)
   {
      __m128i x = _mm_loadu_si128((const __m128i*)(raw + i));
      x = _mm_add_epi8(x, _mm_slli_si128(x, 2));
      x = _mm_add_epi8(x, _mm_slli_si128(x, 4));
      x = _mm_add_epi8(x, _mm_slli_si128(x, 8));
      x = _mm_add_epi8(x, carry);
      _mm_storeu_si128((__m128i*)(decoded + i), x);
      carry = _mm_shufflehi_epi16(x, 0xFF);
      carry = _mm_shuffle_epi32(carry, 0xEE);
   }
   for (; i < pitch; i++)
      decoded[i] = (uint8_t)(raw[i] + (i >= 2 ? decoded[i - 2] : 0));
}

static void rpng_filter_sub_prefix4(uint8_t *decoded,
      const uint8_t *raw, size_t pitch)
{
   size_t i      = 0;
   __m128i carry = _mm_setzero_si128();
   for (; i + 16 <= pitch; i += 16)
   {
      __m128i x = _mm_loadu_si128((const __m128i*)(raw + i));
      x = _mm_add_epi8(x, _mm_slli_si128(x, 4));
      x = _mm_add_epi8(x, _mm_slli_si128(x, 8));
      x = _mm_add_epi8(x, carry);
      _mm_storeu_si128((__m128i*)(decoded + i), x);
      carry = _mm_shuffle_epi32(x, 0xFF);
   }
   for (; i < pitch; i++)
      decoded[i] = (uint8_t)(raw[i] + (i >= 4 ? decoded[i - 4] : 0));
}

static void rpng_filter_sub_simd(uint8_t *decoded,
      const uint8_t *raw, size_t pitch, unsigned bpp)
{
   size_t i           = 0;
   __m128i prev_pixel = _mm_setzero_si128();
   switch (bpp)
   {
      case 1:
         rpng_filter_sub_prefix1(decoded, raw, pitch);
         return;
      case 2:
         rpng_filter_sub_prefix2(decoded, raw, pitch);
         return;
      case 4:
         rpng_filter_sub_prefix4(decoded, raw, pitch);
         return;
   }
   if (bpp <= 4)
   {
      for (; i + 4 <= pitch; i += bpp)
      {
         __m128i out = _mm_add_epi8(rpng_load4_u8(raw + i), prev_pixel);
         rpng_store_pixel_u8(decoded + i, out, bpp);
         prev_pixel  = out;
      }
   }
   else
   {
      for (; i + 8 <= pitch; i += bpp)
      {
         __m128i out = _mm_add_epi8(
               _mm_loadl_epi64((const __m128i*)(raw + i)), prev_pixel);
         rpng_store_wide(decoded + i, out, bpp);
         prev_pixel  = out;
      }
   }
   if (decoded != raw)
      memcpy(decoded + i, raw + i, pitch - i);
   /* Leading bpp bytes have no left neighbour and stay as-is. */
   if (i < bpp)
      i = bpp < pitch ? bpp : pitch;
   for (; i < pitch; i++)
      decoded[i] += decoded[i - bpp];
}

static void rpng_filter_avg_simd(uint8_t *decoded,
      const uint8_t *raw, const uint8_t *prev, size_t pitch, unsigned bpp)
{
   size_t i           = 0;
   const __m128i inv = _mm_set1_epi8(-1);
   __m128i left      = inv;
   if (bpp <= 4)
   {
      for (; i + 4 <= pitch; i += bpp)
      {
         __m128i pv  = rpng_load4_u8(prev + i);
         __m128i avg = _mm_avg_epu8(left, _mm_xor_si128(pv, inv));
         left = _mm_sub_epi8(avg, rpng_load4_u8(raw + i));
         rpng_store_pixel_u8(decoded + i, _mm_xor_si128(left, inv), bpp);
      }
   }
   else
   {
      for (; i + 8 <= pitch; i += bpp)
      {
         __m128i pv  = _mm_loadl_epi64((const __m128i*)(prev + i));
         __m128i avg = _mm_avg_epu8(left, _mm_xor_si128(pv, inv));
         left = _mm_sub_epi8(avg, _mm_loadl_epi64((const __m128i*)(raw + i)));
         rpng_store_wide(decoded + i, _mm_xor_si128(left, inv), bpp);
      }
   }
   if (decoded != raw)
      memcpy(decoded + i, raw + i, pitch - i);
   for (; i < bpp && i < pitch; i++)
      decoded[i] += prev[i] >> 1;
   for (; i < pitch; i++)
      decoded[i] += (uint8_t)((decoded[i - bpp] + prev[i]) >> 1);
}

/* Let lo and hi be the endpoints a and b. Paeth picks the sample
 * closest to a + b - c. As c moves from lo to hi, the winner changes
 * from hi to c to lo at the one-third and two-thirds points. Outside
 * that interval the nearest endpoint still wins. Comparing 3c - a - b
 * with lo and hi avoids division. Ties go to the endpoint, so only
 * the open middle interval selects c. If lo == hi both endpoint masks
 * can be set, and OR still returns that same value.
 *
 * Signed saturating subtracts keep the compiler from reassociating
 * (3c - b) - a. Only the last subtraction waits on the previous pixel
 * a. The range [-510, 765] never reaches saturation. */
/* A macro rather than a function: it takes four vectors, and 32-bit
 * MSVC - which griffin builds with this path on, retro_environment.h
 * defining __SSE2__ for /arch:SSE2 - passes only three __m128i
 * arguments by value and rejects the rest (C2719).  Every input is read
 * into a temporary before `out` is assigned, so out may name a. */
#define RPNG_PAETH_STEP_EPI16(out, a, b, c, r) do { \
   __m128i lo_ = _mm_min_epi16((a), (b)); \
   __m128i hi_ = _mm_max_epi16((a), (b)); \
   __m128i t_  = _mm_add_epi16(_mm_add_epi16((c), (c)), (c)); \
   __m128i x_  = _mm_subs_epi16(_mm_subs_epi16(t_, (b)), (a)); \
   __m128i gt_ = _mm_cmpgt_epi16(x_, lo_); \
   __m128i lt_ = _mm_cmpgt_epi16(hi_, x_); \
   __m128i ends_ = _mm_or_si128(_mm_andnot_si128(gt_, hi_), \
                                 _mm_andnot_si128(lt_, lo_)); \
   __m128i mid_ = _mm_and_si128(_mm_and_si128(gt_, lt_), (c)); \
   (out) = _mm_add_epi8((r), _mm_or_si128(ends_, mid_)); \
} while (0)

/* Paeth reverse filter for any pixel stride from 1 to 8 bytes, i.e.
 * every bpp rpng can produce: 1 (gray/palette 8), 2 (gray+alpha 8,
 * gray 16), 3 (RGB8), 4 (RGBA8), 6 (RGB16), 8 (RGBA16).
 *
 * The loop advances by bpp but loads a fixed window (4 bytes for
 * bpp <= 4, 8 otherwise), so lanes at or past bpp
 * hold values that are not yet final.  That is harmless: byte j only
 * ever depends on decoded[j-bpp], prev[j] and prev[j-bpp], so lane
 * k < bpp of a step reads lane k of the *previous* step's output, which
 * was final.  Lanes >= bpp are discarded before the store.
 *
 * The window is also why the loop guard is i + 4 / i + 8 <= pitch rather
 * than i + bpp <= pitch - reading or writing past the scanline would be
 * out of bounds even though the extra lanes are discarded.
 *
 * A runtime stride lets all six pixel sizes share the same kernel. */
static void rpng_filter_paeth_simd(uint8_t *decoded,
      const uint8_t *raw, const uint8_t *prev, size_t pitch, unsigned bpp)
{
   size_t i                = 0;
   __m128i prev_pixel      = _mm_setzero_si128();  /* decoded[i-bpp] */
   __m128i prev_upper_left = _mm_setzero_si128();  /* prev[i-bpp]    */
   /* In-place narrow rows often start with transparent pixels.
    * With both inputs zero, the output and Paeth state stay zero.
    * Sixteen bytes always end on a pixel boundary here. */
   if (bpp <= 2 && decoded == raw)
   {
      while (pitch >= 16)
      {
         __m128i x = _mm_loadu_si128((const __m128i*)raw);
         __m128i y = _mm_loadu_si128((const __m128i*)prev);
         __m128i v = _mm_or_si128(x, y);
         if (_mm_movemask_epi8(_mm_cmpeq_epi8(v, _mm_setzero_si128())) != 0xffff)
            break;
         decoded += 16;
         raw += 16;
         prev += 16;
         pitch -= 16;
      }
   }
   if (bpp <= 4)
   {
      /* Only lanes below bpp are ever consumed, so a 4-byte window is
       * enough here and is measurably cheaper than the 8-byte one
       * (~4% end-to-end on RGBA8 Paeth). */
      for (; i + 4 <= pitch; i += bpp)
      {
         __m128i r    = rpng_load4_u8_to_u16(raw  + i);
         __m128i pv   = rpng_load4_u8_to_u16(prev + i);
         __m128i out;
         RPNG_PAETH_STEP_EPI16(out, prev_pixel, pv,
               prev_upper_left, r);
         rpng_store_pixel_u16_to_u8(decoded + i, out, bpp);
         prev_pixel      = out;
         prev_upper_left = pv;
      }
   }
   else
   {
      for (; i + 8 <= pitch; i += bpp)
      {
         __m128i r    = rpng_load8_u8_to_u16(raw  + i);
         __m128i pv   = rpng_load8_u8_to_u16(prev + i);
         __m128i out;
         RPNG_PAETH_STEP_EPI16(out, prev_pixel, pv,
               prev_upper_left, r);
         rpng_store8_u16_to_u8(decoded + i, out, bpp);
         prev_pixel      = out;
         prev_upper_left = pv;
      }
   }
   if (decoded != raw)
      memcpy(decoded + i, raw + i, pitch - i);
   /* A scanline shorter than the vector window leaves i == 0, so the
    * leading bpp bytes still have to go through the a == c == 0 case
    * (Paeth(0, b, 0) == b) before the general tail can index i - bpp. */
   for (; i < bpp && i < pitch; i++)
      decoded[i] += prev[i];
   for (; i < pitch; i++)
      decoded[i] += (uint8_t)rpng_paeth(decoded[i - bpp], prev[i],
            prev[i - bpp]);
}

#define RPNG_HAVE_PAIR_KERNELS 1

/* --- Wavefront pair kernels --------------------------------------------
 *
 * Average and Paeth are bound by the serial chain through the left
 * neighbour: one pixel per chain length, however wide the machine.
 * But two consecutive rows carrying the same filter can be unfiltered
 * in one interleaved pass along the classic diagonal wavefront: row 1
 * runs one pixel behind row 0, so its up neighbour is the row 0 output
 * produced in the *previous* iteration and the two carried chains
 * never wait on each other inside an iteration.  Two pixels per chain
 * length, on the two filters where the chain is the whole cost.
 * (A row-at-a-time decoder cannot do this, whatever its ISA level.)
 *
 * Window and stride semantics are exactly those of the single-row
 * kernels above: a fixed 4- or 8-byte window stepped by bpp, lanes past
 * the stride discarded.
 * Both rows share the frontier i at loop exit - row 1 trails by one
 * step inside the loop and settles its last window in the epilogue -
 * so both tails resume from i, row 0 first since row 1's tail reads
 * dec0. */
static void rpng_filter_paeth_pair(uint8_t *dec0, uint8_t *dec1,
      const uint8_t *raw0, const uint8_t *raw1, const uint8_t *prev,
      size_t pitch, unsigned bpp)
{
   size_t i           = 0;
   __m128i a0         = _mm_setzero_si128();
   __m128i c0         = _mm_setzero_si128();
   __m128i a1         = _mm_setzero_si128();
   __m128i c1         = _mm_setzero_si128();
   __m128i a0p        = _mm_setzero_si128();
   /* Both in-place rows can skip the same zero prefix only while
    * their common predecessor is zero as well. */
   if (bpp <= 2 && dec0 == raw0 && dec1 == raw1)
   {
      while (pitch >= 16)
      {
         __m128i x = _mm_loadu_si128((const __m128i*)raw0);
         __m128i y = _mm_loadu_si128((const __m128i*)raw1);
         __m128i z = _mm_loadu_si128((const __m128i*)prev);
         __m128i v = _mm_or_si128(_mm_or_si128(x, y), z);
         if (_mm_movemask_epi8(_mm_cmpeq_epi8(v, _mm_setzero_si128())) != 0xffff)
            break;
         dec0 += 16;
         dec1 += 16;
         raw0 += 16;
         raw1 += 16;
         prev += 16;
         pitch -= 16;
      }
   }
   if (bpp <= 4)
   {
      if (4 <= pitch)
      {
         __m128i b0 = rpng_load4_u8_to_u16(prev);
         __m128i r0 = rpng_load4_u8_to_u16(raw0);
         a0 = _mm_add_epi8(r0, b0);
         rpng_store_pixel_u16_to_u8(dec0, a0, bpp);
         c0  = b0;
         a0p = a0;
         for (i = bpp; i + 4 <= pitch; i += bpp)
         {
            __m128i r1;
            b0 = rpng_load4_u8_to_u16(prev + i);
            r0 = rpng_load4_u8_to_u16(raw0 + i);
            RPNG_PAETH_STEP_EPI16(a0, a0, b0, c0, r0);
            rpng_store_pixel_u16_to_u8(dec0 + i, a0, bpp);
            c0 = b0;
            r1 = rpng_load4_u8_to_u16(raw1 + i - bpp);
            RPNG_PAETH_STEP_EPI16(a1, a1, a0p, c1, r1);
            rpng_store_pixel_u16_to_u8(dec1 + i - bpp, a1, bpp);
            c1  = a0p;
            a0p = a0;
         }
         {
            __m128i r1 = rpng_load4_u8_to_u16(raw1 + i - bpp);
            RPNG_PAETH_STEP_EPI16(a1, a1, a0p, c1, r1);
            rpng_store_pixel_u16_to_u8(dec1 + i - bpp, a1, bpp);
         }
      }
   }
   else
   {
      if (8 <= pitch)
      {
         __m128i b0 = rpng_load8_u8_to_u16(prev);
         __m128i r0 = rpng_load8_u8_to_u16(raw0);
         a0 = _mm_add_epi8(r0, b0);
         rpng_store8_u16_to_u8(dec0, a0, bpp);
         c0  = b0;
         a0p = a0;
         for (i = bpp; i + 8 <= pitch; i += bpp)
         {
            __m128i r1;
            b0 = rpng_load8_u8_to_u16(prev + i);
            r0 = rpng_load8_u8_to_u16(raw0 + i);
            RPNG_PAETH_STEP_EPI16(a0, a0, b0, c0, r0);
            rpng_store8_u16_to_u8(dec0 + i, a0, bpp);
            c0 = b0;
            r1 = rpng_load8_u8_to_u16(raw1 + i - bpp);
            RPNG_PAETH_STEP_EPI16(a1, a1, a0p, c1, r1);
            rpng_store8_u16_to_u8(dec1 + i - bpp, a1, bpp);
            c1  = a0p;
            a0p = a0;
         }
         {
            __m128i r1 = rpng_load8_u8_to_u16(raw1 + i - bpp);
            RPNG_PAETH_STEP_EPI16(a1, a1, a0p, c1, r1);
            rpng_store8_u16_to_u8(dec1 + i - bpp, a1, bpp);
         }
      }
   }
   {
      size_t j;
      for (j = i; j < pitch; j++)
      {
         if (j < bpp)
            dec0[j] = (uint8_t)(raw0[j] + prev[j]);
         else
            dec0[j] = (uint8_t)(raw0[j] + rpng_paeth(dec0[j - bpp],
                  prev[j], prev[j - bpp]));
      }
      for (j = i; j < pitch; j++)
      {
         if (j < bpp)
            dec1[j] = (uint8_t)(raw1[j] + dec0[j]);
         else
            dec1[j] = (uint8_t)(raw1[j] + rpng_paeth(dec1[j - bpp],
                  dec0[j], dec0[j - bpp]));
      }
   }
}

static void rpng_filter_avg_pair(uint8_t *dec0, uint8_t *dec1,
      const uint8_t *raw0, const uint8_t *raw1, const uint8_t *prev,
      size_t pitch, unsigned bpp)
{
   size_t i          = 0;
   const __m128i inv = _mm_set1_epi8(-1);
   __m128i a0        = inv;
   __m128i a1        = inv;
   __m128i a0p       = inv;
   if (bpp <= 4)
   {
      if (4 <= pitch)
      {
         __m128i b0 = rpng_load4_u8(prev);
         __m128i av = _mm_avg_epu8(a0, _mm_xor_si128(b0, inv));
         a0 = _mm_sub_epi8(av, rpng_load4_u8(raw0));
         rpng_store_pixel_u8(dec0, _mm_xor_si128(a0, inv), bpp);
         a0p = a0;
         for (i = bpp; i + 4 <= pitch; i += bpp)
         {
            b0 = rpng_load4_u8(prev + i);
            av = _mm_avg_epu8(a0, _mm_xor_si128(b0, inv));
            a0 = _mm_sub_epi8(av, rpng_load4_u8(raw0 + i));
            rpng_store_pixel_u8(dec0 + i, _mm_xor_si128(a0, inv), bpp);
            av = _mm_avg_epu8(a1, a0p);
            a1 = _mm_sub_epi8(av, rpng_load4_u8(raw1 + i - bpp));
            rpng_store_pixel_u8(dec1 + i - bpp, _mm_xor_si128(a1, inv), bpp);
            a0p = a0;
         }
         {
            __m128i av1 = _mm_avg_epu8(a1, a0p);
            a1 = _mm_sub_epi8(av1, rpng_load4_u8(raw1 + i - bpp));
            rpng_store_pixel_u8(dec1 + i - bpp, _mm_xor_si128(a1, inv), bpp);
         }
      }
   }
   else
   {
      if (8 <= pitch)
      {
         __m128i b0 = _mm_loadl_epi64((const __m128i*)prev);
         __m128i av = _mm_avg_epu8(a0, _mm_xor_si128(b0, inv));
         a0 = _mm_sub_epi8(av, _mm_loadl_epi64((const __m128i*)raw0));
         rpng_store_wide(dec0, _mm_xor_si128(a0, inv), bpp);
         a0p = a0;
         for (i = bpp; i + 8 <= pitch; i += bpp)
         {
            b0 = _mm_loadl_epi64((const __m128i*)(prev + i));
            av = _mm_avg_epu8(a0, _mm_xor_si128(b0, inv));
            a0 = _mm_sub_epi8(av, _mm_loadl_epi64((const __m128i*)(raw0 + i)));
            rpng_store_wide(dec0 + i, _mm_xor_si128(a0, inv), bpp);
            av = _mm_avg_epu8(a1, a0p);
            a1 = _mm_sub_epi8(av, _mm_loadl_epi64((const __m128i*)(raw1 + i - bpp)));
            rpng_store_wide(dec1 + i - bpp, _mm_xor_si128(a1, inv), bpp);
            a0p = a0;
         }
         {
            __m128i av1 = _mm_avg_epu8(a1, a0p);
            a1 = _mm_sub_epi8(av1, _mm_loadl_epi64((const __m128i*)(raw1 + i - bpp)));
            rpng_store_wide(dec1 + i - bpp, _mm_xor_si128(a1, inv), bpp);
         }
      }
   }
   {
      size_t j;
      for (j = i; j < pitch; j++)
      {
         if (j < bpp)
            dec0[j] = (uint8_t)(raw0[j] + (prev[j] >> 1));
         else
            dec0[j] = (uint8_t)(raw0[j]
                  + ((dec0[j - bpp] + prev[j]) >> 1));
      }
      for (j = i; j < pitch; j++)
      {
         if (j < bpp)
            dec1[j] = (uint8_t)(raw1[j] + (dec0[j] >> 1));
         else
            dec1[j] = (uint8_t)(raw1[j]
                  + ((dec1[j - bpp] + dec0[j]) >> 1));
      }
   }
}

#elif defined(RPNG_SIMD_NEON)

static INLINE uint16x4_t rpng_load4_u8_to_u16(const uint8_t *p)
{
   uint32_t v;
   memcpy(&v, p, 4);
   return vget_low_u16(vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(v))));
}

static INLINE void rpng_store_wide(uint8_t *p, uint8x8_t v, unsigned bpp)
{
   if (bpp == 8)
      vst1_u8(p, v);
   else
   {
      uint8_t bytes[8];
      vst1_u8(bytes, v);
      memcpy(p, bytes, 6);
   }
}

/* u8-lane Sub/Average, mirroring the SSE2 side.  NEON's vhadd_u8 is
 * already floor((a + b) / 2), so Average needs no rounding correction
 * here. */
static INLINE uint8x8_t rpng_load4_u8(const uint8_t *p)
{
   uint32_t v;
   memcpy(&v, p, sizeof(v));
   return vreinterpret_u8_u32(vdup_n_u32(v));
}

static INLINE void rpng_store4_u8(uint8_t *p, uint8x8_t v, unsigned bpp)
{
   uint32_t word = vget_lane_u32(vreinterpret_u32_u8(v), 0);
   rpng_store_pixel(p, word, bpp);
}

static INLINE void rpng_store4_u16_to_u8(uint8_t *p, uint16x4_t v, unsigned bpp)
{
   rpng_store4_u8(p, vmovn_u16(vcombine_u16(v, v)), bpp);
}

static void rpng_filter_sub_prefix1(uint8_t *decoded,
      const uint8_t *raw, size_t pitch)
{
   size_t i         = 0;
   uint8x16_t carry = vdupq_n_u8(0);
   const uint8x16_t zero = vdupq_n_u8(0);
   for (; i + 16 <= pitch; i += 16)
   {
      uint8x16_t x = vld1q_u8(raw + i);
      x = vaddq_u8(x, vextq_u8(zero, x, 15));
      x = vaddq_u8(x, vextq_u8(zero, x, 14));
      x = vaddq_u8(x, vextq_u8(zero, x, 12));
      x = vaddq_u8(x, vextq_u8(zero, x, 8));
      x = vaddq_u8(x, carry);
      vst1q_u8(decoded + i, x);
      carry = vdupq_lane_u8(vget_high_u8(x), 7);
   }
   {
      uint8_t c = i ? decoded[i - 1] : 0;
      for (; i < pitch; i++)
      {
         c          = (uint8_t)(raw[i] + c);
         decoded[i] = c;
      }
   }
}

static void rpng_filter_sub_prefix2(uint8_t *decoded,
      const uint8_t *raw, size_t pitch)
{
   size_t i         = 0;
   uint8x16_t carry = vdupq_n_u8(0);
   const uint8x16_t zero = vdupq_n_u8(0);
   for (; i + 16 <= pitch; i += 16)
   {
      uint8x16_t x = vld1q_u8(raw + i);
      x = vaddq_u8(x, vextq_u8(zero, x, 14));
      x = vaddq_u8(x, vextq_u8(zero, x, 12));
      x = vaddq_u8(x, vextq_u8(zero, x, 8));
      x = vaddq_u8(x, carry);
      vst1q_u8(decoded + i, x);
      carry = vreinterpretq_u8_u16(vdupq_lane_u16(
            vreinterpret_u16_u8(vget_high_u8(x)), 3));
   }
   for (; i < pitch; i++)
      decoded[i] = (uint8_t)(raw[i] + (i >= 2 ? decoded[i - 2] : 0));
}

#if defined(__aarch64__) && !defined(MSB_FIRST)
static INLINE uint8x16_t rpng_swap_rb_neon(uint8x16_t x)
{
   static const uint8_t order[16] = {2,1,0,3, 6,5,4,7, 10,9,8,11, 14,13,12,15};
   return vqtbl1q_u8(x, vld1q_u8(order));
}
#endif

static INLINE void rpng_filter_sub_prefix4(uint8_t *decoded, uint32_t *dst,
      const uint8_t *raw, size_t pitch)
{
   size_t i         = 0;
   uint8x16_t carry = vdupq_n_u8(0);
   const uint8x16_t zero = vdupq_n_u8(0);
   for (; i + 16 <= pitch; i += 16)
   {
      uint8x16_t x = vld1q_u8(raw + i);
      x = vaddq_u8(x, vextq_u8(zero, x, 12));
      x = vaddq_u8(x, vextq_u8(zero, x, 8));
      x = vaddq_u8(x, carry);
      vst1q_u8(decoded + i, x);
#if defined(__aarch64__) && !defined(MSB_FIRST)
      if (dst)
         vst1q_u8((uint8_t*)dst + i, rpng_swap_rb_neon(x));
#else
      (void)dst;
#endif
      carry = vreinterpretq_u8_u32(vdupq_lane_u32(
            vreinterpret_u32_u8(vget_high_u8(x)), 1));
   }
   for (; i < pitch; i++)
      decoded[i] = (uint8_t)(raw[i] + (i >= 4 ? decoded[i - 4] : 0));
#if defined(__aarch64__) && !defined(MSB_FIRST)
   if (dst)
      for (i = pitch & ~(size_t)15; i < pitch; i += 4)
         dst[i / 4] = ((uint32_t)decoded[i + 3] << 24)
               | ((uint32_t)decoded[i] << 16)
               | ((uint32_t)decoded[i + 1] << 8) | decoded[i + 2];
#endif
}

static void rpng_filter_sub_simd(uint8_t *decoded,
      const uint8_t *raw, size_t pitch, unsigned bpp)
{
   size_t i             = 0;
   uint8x8_t prev_pixel = vdup_n_u8(0);
   switch (bpp)
   {
      case 1:
         rpng_filter_sub_prefix1(decoded, raw, pitch);
         return;
      case 2:
         rpng_filter_sub_prefix2(decoded, raw, pitch);
         return;
      case 4:
         rpng_filter_sub_prefix4(decoded, NULL, raw, pitch);
         return;
   }
   if (bpp <= 4)
   {
      for (; i + 4 <= pitch; i += bpp)
      {
         uint8x8_t out = vadd_u8(rpng_load4_u8(raw + i), prev_pixel);
         rpng_store4_u8(decoded + i, out, bpp);
         prev_pixel    = out;
      }
   }
   else
   {
      for (; i + 8 <= pitch; i += bpp)
      {
         uint8x8_t out = vadd_u8(vld1_u8(raw + i), prev_pixel);
         rpng_store_wide(decoded + i, out, bpp);
         prev_pixel    = out;
      }
   }
   if (decoded != raw)
      memcpy(decoded + i, raw + i, pitch - i);
   if (i < bpp)
      i = bpp < pitch ? bpp : pitch;
   for (; i < pitch; i++)
      decoded[i] += decoded[i - bpp];
}

static void rpng_filter_avg_simd(uint8_t *decoded,
      const uint8_t *raw, const uint8_t *prev, size_t pitch, unsigned bpp)
{
   size_t i             = 0;
   uint8x8_t prev_pixel = vdup_n_u8(0);
   if (bpp <= 4)
   {
      for (; i + 4 <= pitch; i += bpp)
      {
         uint8x8_t pv  = rpng_load4_u8(prev + i);
         uint8x8_t out = vadd_u8(rpng_load4_u8(raw + i),
               vhadd_u8(prev_pixel, pv));
         rpng_store4_u8(decoded + i, out, bpp);
         prev_pixel    = out;
      }
   }
   else
   {
      for (; i + 8 <= pitch; i += bpp)
      {
         uint8x8_t pv  = vld1_u8(prev + i);
         uint8x8_t out = vadd_u8(vld1_u8(raw + i),
               vhadd_u8(prev_pixel, pv));
         rpng_store_wide(decoded + i, out, bpp);
         prev_pixel    = out;
      }
   }
   if (decoded != raw)
      memcpy(decoded + i, raw + i, pitch - i);
   for (; i < bpp && i < pitch; i++)
      decoded[i] += prev[i] >> 1;
   for (; i < pitch; i++)
      decoded[i] += (uint8_t)((decoded[i - bpp] + prev[i]) >> 1);
}

/* One Paeth pixel, selecting among speculative sums; see the SSE2
 * side for the derivation.  The masked sums sb = (r + b) & FF and
 * sc = (r + c) & FF do not involve a, so they run off the carried
 * chain, and pa > min(pb, pc) replaces the two-compare-plus-or
 * "don't pick a" test. */
static INLINE uint16x4_t rpng_paeth_step_u16(
      uint16x4_t a, uint16x4_t b, uint16x4_t c,
      uint16x4_t r, uint16x4_t sb, uint16x4_t sc, uint16x4_t mask)
{
   int16x4_t bc = vsub_s16(vreinterpret_s16_u16(b), vreinterpret_s16_u16(c));
   int16x4_t ac = vsub_s16(vreinterpret_s16_u16(a), vreinterpret_s16_u16(c));
   int16x4_t sm = vadd_s16(bc, ac);
   uint16x4_t pa = vreinterpret_u16_s16(vabs_s16(bc));
   uint16x4_t pb = vreinterpret_u16_s16(vabs_s16(ac));
   uint16x4_t pc = vreinterpret_u16_s16(vabs_s16(sm));
   uint16x4_t not_a  = vcgt_u16(pa, vmin_u16(pb, pc));
   uint16x4_t pick_c = vcgt_u16(pb, pc);
   uint16x4_t sa     = vand_u16(vadd_u16(r, a), mask);
   uint16x4_t bc_sel = vbsl_u16(pick_c, sc, sb);
   return              vbsl_u16(not_a,  bc_sel, sa);
}

/* 8-lane forms of the load/store/predict trio, mirroring the SSE2 side. */
static INLINE uint16x8_t rpng_load8_u8_to_u16(const uint8_t *p)
{
   return vmovl_u8(vld1_u8(p));
}

static INLINE void rpng_store8_u16_to_u8(uint8_t *p, uint16x8_t v, unsigned bpp)
{
   rpng_store_wide(p, vmovn_u16(v), bpp);
}

static INLINE uint16x8_t rpng_paeth_step_u16q(
      uint16x8_t a, uint16x8_t b, uint16x8_t c,
      uint16x8_t r, uint16x8_t sb, uint16x8_t sc, uint16x8_t mask)
{
   int16x8_t bc      = vsubq_s16(vreinterpretq_s16_u16(b),
                                 vreinterpretq_s16_u16(c));
   int16x8_t ac      = vsubq_s16(vreinterpretq_s16_u16(a),
                                 vreinterpretq_s16_u16(c));
   int16x8_t sm      = vaddq_s16(bc, ac);
   uint16x8_t pa     = vreinterpretq_u16_s16(vabsq_s16(bc));
   uint16x8_t pb     = vreinterpretq_u16_s16(vabsq_s16(ac));
   uint16x8_t pc     = vreinterpretq_u16_s16(vabsq_s16(sm));
   uint16x8_t not_a  = vcgtq_u16(pa, vminq_u16(pb, pc));
   uint16x8_t pick_c = vcgtq_u16(pb, pc);
   uint16x8_t sa     = vandq_u16(vaddq_u16(r, a), mask);
   uint16x8_t bc_sel = vbslq_u16(pick_c, sc, sb);
   return              vbslq_u16(not_a,  bc_sel, sa);
}

/* See the SSE2 rpng_filter_paeth_simd above for why an 8-byte window can
 * be stepped by an arbitrary stride, and why the guard is i + 8. */
static void rpng_filter_paeth_simd(uint8_t *decoded,
      const uint8_t *raw, const uint8_t *prev, size_t pitch, unsigned bpp)
{
   size_t i                   = 0;
   uint16x8_t prev_pixel      = vdupq_n_u16(0);
   uint16x8_t prev_upper_left = vdupq_n_u16(0);
   const uint16x8_t mask      = vdupq_n_u16(0xFF);
   if (bpp <= 4)
   {
      uint16x4_t pp  = vdup_n_u16(0);
      uint16x4_t pul = vdup_n_u16(0);
      const uint16x4_t m4 = vdup_n_u16(0xFF);
      for (; i + 4 <= pitch; i += bpp)
      {
         uint16x4_t r    = rpng_load4_u8_to_u16(raw  + i);
         uint16x4_t pv   = rpng_load4_u8_to_u16(prev + i);
         uint16x4_t sb   = vand_u16(vadd_u16(r, pv),  m4);
         uint16x4_t sc   = vand_u16(vadd_u16(r, pul), m4);
         uint16x4_t out  = rpng_paeth_step_u16(pp, pv, pul, r, sb, sc, m4);
         rpng_store4_u16_to_u8(decoded + i, out, bpp);
         pp  = out;
         pul = pv;
      }
   }
   else
   {
      for (; i + 8 <= pitch; i += bpp)
      {
         uint16x8_t r    = rpng_load8_u8_to_u16(raw  + i);
         uint16x8_t pv   = rpng_load8_u8_to_u16(prev + i);
         uint16x8_t sb   = vandq_u16(vaddq_u16(r, pv), mask);
         uint16x8_t sc   = vandq_u16(vaddq_u16(r, prev_upper_left), mask);
         uint16x8_t out  = rpng_paeth_step_u16q(
               prev_pixel, pv, prev_upper_left, r, sb, sc, mask);
         rpng_store8_u16_to_u8(decoded + i, out, bpp);
         prev_pixel      = out;
         prev_upper_left = pv;
      }
   }
   if (decoded != raw)
      memcpy(decoded + i, raw + i, pitch - i);
   /* A scanline shorter than the vector window leaves i == 0, so the
    * leading bpp bytes still have to go through the a == c == 0 case
    * (Paeth(0, b, 0) == b) before the general tail can index i - bpp. */
   for (; i < bpp && i < pitch; i++)
      decoded[i] += prev[i];
   for (; i < pitch; i++)
      decoded[i] += (uint8_t)rpng_paeth(decoded[i - bpp], prev[i],
            prev[i - bpp]);
}

#define RPNG_HAVE_PAIR_KERNELS 1

/* Wavefront pair kernels; see the SSE2 side for the derivation.  Row 1
 * trails row 0 by one step, so its up neighbour comes from a register
 * written in the previous iteration and the two serial chains overlap.
 * NEON's vhadd_u8 is floor((a + b) / 2) directly, so the Average pair
 * needs no rounding correction. */
static void rpng_filter_paeth_pair(uint8_t *dec0, uint8_t *dec1,
      const uint8_t *raw0, const uint8_t *raw1, const uint8_t *prev,
      size_t pitch, unsigned bpp)
{
   size_t i = 0;
   if (bpp <= 4)
   {
      const uint16x4_t m4 = vdup_n_u16(0xFF);
      uint16x4_t a0  = vdup_n_u16(0);
      uint16x4_t c0  = vdup_n_u16(0);
      uint16x4_t a1  = vdup_n_u16(0);
      uint16x4_t c1  = vdup_n_u16(0);
      uint16x4_t a0p = vdup_n_u16(0);
      if (4 <= pitch)
      {
         uint16x4_t b0 = rpng_load4_u8_to_u16(prev);
         uint16x4_t r0 = rpng_load4_u8_to_u16(raw0);
         uint16x4_t sb = vand_u16(vadd_u16(r0, b0), m4);
         uint16x4_t sc = vand_u16(vadd_u16(r0, c0), m4);
         a0  = rpng_paeth_step_u16(a0, b0, c0, r0, sb, sc, m4);
         rpng_store4_u16_to_u8(dec0, a0, bpp);
         c0  = b0;
         a0p = a0;
         for (i = bpp; i + 4 <= pitch; i += bpp)
         {
            uint16x4_t r1;
            b0 = rpng_load4_u8_to_u16(prev + i);
            r0 = rpng_load4_u8_to_u16(raw0 + i);
            sb = vand_u16(vadd_u16(r0, b0), m4);
            sc = vand_u16(vadd_u16(r0, c0), m4);
            a0 = rpng_paeth_step_u16(a0, b0, c0, r0, sb, sc, m4);
            rpng_store4_u16_to_u8(dec0 + i, a0, bpp);
            c0 = b0;
            r1 = rpng_load4_u8_to_u16(raw1 + i - bpp);
            sb = vand_u16(vadd_u16(r1, a0p), m4);
            sc = vand_u16(vadd_u16(r1, c1),  m4);
            a1 = rpng_paeth_step_u16(a1, a0p, c1, r1, sb, sc, m4);
            rpng_store4_u16_to_u8(dec1 + i - bpp, a1, bpp);
            c1  = a0p;
            a0p = a0;
         }
         {
            uint16x4_t r1 = rpng_load4_u8_to_u16(raw1 + i - bpp);
            uint16x4_t s1 = vand_u16(vadd_u16(r1, a0p), m4);
            uint16x4_t s2 = vand_u16(vadd_u16(r1, c1),  m4);
            a1 = rpng_paeth_step_u16(a1, a0p, c1, r1, s1, s2, m4);
            rpng_store4_u16_to_u8(dec1 + i - bpp, a1, bpp);
         }
      }
   }
   else
   {
      const uint16x8_t m8 = vdupq_n_u16(0xFF);
      uint16x8_t a0  = vdupq_n_u16(0);
      uint16x8_t c0  = vdupq_n_u16(0);
      uint16x8_t a1  = vdupq_n_u16(0);
      uint16x8_t c1  = vdupq_n_u16(0);
      uint16x8_t a0p = vdupq_n_u16(0);
      if (8 <= pitch)
      {
         uint16x8_t b0 = rpng_load8_u8_to_u16(prev);
         uint16x8_t r0 = rpng_load8_u8_to_u16(raw0);
         uint16x8_t sb = vandq_u16(vaddq_u16(r0, b0), m8);
         uint16x8_t sc = vandq_u16(vaddq_u16(r0, c0), m8);
         a0  = rpng_paeth_step_u16q(a0, b0, c0, r0, sb, sc, m8);
         rpng_store8_u16_to_u8(dec0, a0, bpp);
         c0  = b0;
         a0p = a0;
         for (i = bpp; i + 8 <= pitch; i += bpp)
         {
            uint16x8_t r1;
            b0 = rpng_load8_u8_to_u16(prev + i);
            r0 = rpng_load8_u8_to_u16(raw0 + i);
            sb = vandq_u16(vaddq_u16(r0, b0), m8);
            sc = vandq_u16(vaddq_u16(r0, c0), m8);
            a0 = rpng_paeth_step_u16q(a0, b0, c0, r0, sb, sc, m8);
            rpng_store8_u16_to_u8(dec0 + i, a0, bpp);
            c0 = b0;
            r1 = rpng_load8_u8_to_u16(raw1 + i - bpp);
            sb = vandq_u16(vaddq_u16(r1, a0p), m8);
            sc = vandq_u16(vaddq_u16(r1, c1),  m8);
            a1 = rpng_paeth_step_u16q(a1, a0p, c1, r1, sb, sc, m8);
            rpng_store8_u16_to_u8(dec1 + i - bpp, a1, bpp);
            c1  = a0p;
            a0p = a0;
         }
         {
            uint16x8_t r1 = rpng_load8_u8_to_u16(raw1 + i - bpp);
            uint16x8_t s1 = vandq_u16(vaddq_u16(r1, a0p), m8);
            uint16x8_t s2 = vandq_u16(vaddq_u16(r1, c1),  m8);
            a1 = rpng_paeth_step_u16q(a1, a0p, c1, r1, s1, s2, m8);
            rpng_store8_u16_to_u8(dec1 + i - bpp, a1, bpp);
         }
      }
   }
   {
      size_t j;
      for (j = i; j < pitch; j++)
      {
         if (j < bpp)
            dec0[j] = (uint8_t)(raw0[j] + prev[j]);
         else
            dec0[j] = (uint8_t)(raw0[j] + rpng_paeth(dec0[j - bpp],
                  prev[j], prev[j - bpp]));
      }
      for (j = i; j < pitch; j++)
      {
         if (j < bpp)
            dec1[j] = (uint8_t)(raw1[j] + dec0[j]);
         else
            dec1[j] = (uint8_t)(raw1[j] + rpng_paeth(dec1[j - bpp],
                  dec0[j], dec0[j - bpp]));
      }
   }
}

static void rpng_filter_avg_pair(uint8_t *dec0, uint8_t *dec1,
      const uint8_t *raw0, const uint8_t *raw1, const uint8_t *prev,
      size_t pitch, unsigned bpp)
{
   size_t i       = 0;
   uint8x8_t a0   = vdup_n_u8(0);
   uint8x8_t a1   = vdup_n_u8(0);
   uint8x8_t a0p  = vdup_n_u8(0);
   if (bpp <= 4)
   {
      if (4 <= pitch)
      {
         uint8x8_t b0 = rpng_load4_u8(prev);
         a0  = vadd_u8(rpng_load4_u8(raw0), vhadd_u8(a0, b0));
         rpng_store4_u8(dec0, a0, bpp);
         a0p = a0;
         for (i = bpp; i + 4 <= pitch; i += bpp)
         {
            b0 = rpng_load4_u8(prev + i);
            a0 = vadd_u8(rpng_load4_u8(raw0 + i), vhadd_u8(a0, b0));
            rpng_store4_u8(dec0 + i, a0, bpp);
            a1 = vadd_u8(rpng_load4_u8(raw1 + i - bpp),
                  vhadd_u8(a1, a0p));
            rpng_store4_u8(dec1 + i - bpp, a1, bpp);
            a0p = a0;
         }
         a1 = vadd_u8(rpng_load4_u8(raw1 + i - bpp), vhadd_u8(a1, a0p));
         rpng_store4_u8(dec1 + i - bpp, a1, bpp);
      }
   }
   else
   {
      if (8 <= pitch)
      {
         uint8x8_t b0 = vld1_u8(prev);
         a0  = vadd_u8(vld1_u8(raw0), vhadd_u8(a0, b0));
         rpng_store_wide(dec0, a0, bpp);
         a0p = a0;
         for (i = bpp; i + 8 <= pitch; i += bpp)
         {
            b0 = vld1_u8(prev + i);
            a0 = vadd_u8(vld1_u8(raw0 + i), vhadd_u8(a0, b0));
            rpng_store_wide(dec0 + i, a0, bpp);
            a1 = vadd_u8(vld1_u8(raw1 + i - bpp), vhadd_u8(a1, a0p));
            rpng_store_wide(dec1 + i - bpp, a1, bpp);
            a0p = a0;
         }
         a1 = vadd_u8(vld1_u8(raw1 + i - bpp), vhadd_u8(a1, a0p));
         rpng_store_wide(dec1 + i - bpp, a1, bpp);
      }
   }
   {
      size_t j;
      for (j = i; j < pitch; j++)
      {
         if (j < bpp)
            dec0[j] = (uint8_t)(raw0[j] + (prev[j] >> 1));
         else
            dec0[j] = (uint8_t)(raw0[j]
                  + ((dec0[j - bpp] + prev[j]) >> 1));
      }
      for (j = i; j < pitch; j++)
      {
         if (j < bpp)
            dec1[j] = (uint8_t)(raw1[j] + (dec0[j] >> 1));
         else
            dec1[j] = (uint8_t)(raw1[j]
                  + ((dec1[j - bpp] + dec0[j]) >> 1));
      }
   }
}

#endif /* RPNG_SIMD_SSE2 / RPNG_SIMD_NEON */

/* ---------------------------------------------------------------------------
 * SIMD pixel format conversion helpers
 * -------------------------------------------------------------------------*/

/* Pack 8-bit RGB triples into ARGB32/ABGR32 words (alpha = 0xFF).
 * SSE2 version expands 4 pixels (12 input bytes) per 16-byte load:
 * SSE2 has no byte shuffle (pshufb is SSSE3), but the fixed 3->4 byte
 * expansion falls out of whole-register byte shifts plus dword masks -
 *    w = (v & M0) | (v<<1B & M1) | (v<<2B & M2) | (v<<3B & M3)
 * places triple k at output byte 4k, giving memory order R,G,B after
 * the alpha OR (the ABGR32 supports_rgba layout on LE); the ARGB
 * layout additionally swaps R and B inside each word. The load reads
 * 4 bytes past the 12 consumed, so the vector loop requires at least
 * 6 pixels (18 bytes) of remaining scanline. */
#if defined(RPNG_SIMD_SSE2)
static void rpng_copy_line_rgb_sse2(uint32_t *data,
      const uint8_t *src, unsigned width, bool supports_rgba)
{
   unsigned i = 0;
   const __m128i m0   = _mm_setr_epi32((int)0x00FFFFFF, 0, 0, 0);
   const __m128i m1   = _mm_setr_epi32(0, (int)0x00FFFFFF, 0, 0);
   const __m128i m2   = _mm_setr_epi32(0, 0, (int)0x00FFFFFF, 0);
   const __m128i m3   = _mm_setr_epi32(0, 0, 0, (int)0x00FFFFFF);
   const __m128i ma   = _mm_set1_epi32((int)0xFF000000u);
   const __m128i keep = _mm_set1_epi32((int)0xFF00FF00u);
   const __m128i lowm = _mm_set1_epi32(0xFF);

   for (; (int)(width - i) >= 6; i += 4)
   {
      __m128i v = _mm_loadu_si128((const __m128i*)(src + (size_t)i * 3));
      __m128i w = _mm_or_si128(
            _mm_or_si128(_mm_and_si128(v, m0),
                         _mm_and_si128(_mm_slli_si128(v, 1), m1)),
            _mm_or_si128(_mm_and_si128(_mm_slli_si128(v, 2), m2),
                         _mm_and_si128(_mm_slli_si128(v, 3), m3)));
      if (!supports_rgba)
      {
         /* memory R,G,B -> B,G,R: swap the low and high channel bytes */
         __m128i lo = _mm_slli_epi32(_mm_and_si128(w, lowm), 16);
         __m128i hi = _mm_and_si128(_mm_srli_epi32(w, 16), lowm);
         w = _mm_or_si128(_mm_and_si128(w, keep), _mm_or_si128(lo, hi));
      }
      _mm_storeu_si128((__m128i*)(data + i), _mm_or_si128(w, ma));
   }

   if (supports_rgba)
   {
      for (; i < width; i++)
         data[i] = 0xFF000000u
                 | ((unsigned)src[i*3+2] << 16)
                 | ((unsigned)src[i*3+1] <<  8)
                 | ((unsigned)src[i*3+0]      );
   }
   else
   {
      for (; i < width; i++)
         data[i] = 0xFF000000u
                 | ((unsigned)src[i*3+0] << 16)
                 | ((unsigned)src[i*3+1] <<  8)
                 | ((unsigned)src[i*3+2]      );
   }
}
#endif /* RPNG_SIMD_SSE2 */

/* Pack 8-bit RGBA bytes into ARGB32 or ABGR32 words.
 * Each input pixel is 4 bytes: R G B A
 * ARGB output: (A<<24)|(R<<16)|(G<<8)|B
 * ABGR output: (A<<24)|(B<<16)|(G<<8)|R  (when supports_rgba)
 * On LE (implied by SSE2/x86) the ABGR layout is the input bytes
 * verbatim, so that case is a straight row copy; the ARGB layout is a
 * vectorized R/B swap within each word. */
#if defined(RPNG_SIMD_SSE2)
static void rpng_copy_line_rgba_sse2(uint32_t *data,
      const uint8_t *src, unsigned width, bool supports_rgba)
{
   unsigned i = 0;
   if (supports_rgba)
   {
      memcpy(data, src, (size_t)width * 4);
      return;
   }
   {
      const __m128i keep = _mm_set1_epi32((int)0xFF00FF00u);
      const __m128i lowm = _mm_set1_epi32(0xFF);
      for (; (int)(width - i) >= 4; i += 4)
      {
         __m128i w  = _mm_loadu_si128((const __m128i*)(src + (size_t)i * 4));
         __m128i lo = _mm_slli_epi32(_mm_and_si128(w, lowm), 16);
         __m128i hi = _mm_and_si128(_mm_srli_epi32(w, 16), lowm);
         _mm_storeu_si128((__m128i*)(data + i),
               _mm_or_si128(_mm_and_si128(w, keep), _mm_or_si128(lo, hi)));
      }
   }
   for (; i < width; i++)
      data[i] = ((unsigned)src[i*4+3] << 24) | ((unsigned)src[i*4+0] << 16)
              | ((unsigned)src[i*4+1] <<  8) | ((unsigned)src[i*4+2]);
}
#endif /* RPNG_SIMD_SSE2 */

/* The same two conversions with SSSE3's byte shuffle: each output word
 * is picked straight out of the 16-byte load, alpha ORed in for RGB -
 * one shuffle per four pixels where SSE2 takes four shifts and masks
 * plus a channel swap.  Bounds and scalar tails as the SSE2 versions,
 * so the output is identical. */
#if defined(RPNG_SSSE3)
static RPNG_SSSE3_TARGET INLINE __m128i rpng_rgb8_mask(bool supports_rgba)
{
   /* ABGR32 wants R,G,B in memory order, ARGB32 B,G,R; -1 zeroes */
   return supports_rgba
         ? _mm_setr_epi8(0, 1, 2, -1, 3, 4, 5, -1,
                         6, 7, 8, -1, 9, 10, 11, -1)
         : _mm_setr_epi8(2, 1, 0, -1, 5, 4, 3, -1,
                         8, 7, 6, -1, 11, 10, 9, -1);
}

/* Average keeps the predictors inverted. The shuffle clears alpha,
 * so complementing the displayed pixel also sets it opaque. Only
 * the second row has to remain in the ring for the next predictor. */
static RPNG_SSSE3_TARGET void rpng_rgb8_avg_pair(uint32_t *dst0, uint32_t *dst1,
      const uint8_t *raw0, uint8_t *raw1, const uint8_t *prev,
      unsigned width, bool rgba)
{
   const __m128i inv = _mm_set1_epi8(-1);
   const __m128i mask = rpng_rgb8_mask(rgba);
   __m128i a0 = inv;
   __m128i a1 = inv;
   size_t i = 0;
   unsigned x;
   for (x = 0; x + 1 < width; x++, i += 3)
   {
      __m128i b = _mm_xor_si128(rpng_load4_u8(prev + i), inv);
      a0 = _mm_sub_epi8(_mm_avg_epu8(a0, b), rpng_load4_u8(raw0 + i));
      a1 = _mm_sub_epi8(_mm_avg_epu8(a1, a0), rpng_load4_u8(raw1 + i));
      dst0[x] = ~_mm_cvtsi128_si32(_mm_shuffle_epi8(a0, mask));
      dst1[x] = ~_mm_cvtsi128_si32(_mm_shuffle_epi8(a1, mask));
      rpng_store_pixel_u8(raw1 + i, _mm_xor_si128(a1, inv), 3);
   }
   /* The final pixel has no fourth byte to load. */
   {
      uint32_t b = 0, r0 = 0, r1 = 0;
      memcpy(&b, prev + i, 3);
      memcpy(&r0, raw0 + i, 3);
      memcpy(&r1, raw1 + i, 3);
      a0 = _mm_sub_epi8(_mm_avg_epu8(a0, _mm_cvtsi32_si128(~b)),
            _mm_cvtsi32_si128(r0));
      a1 = _mm_sub_epi8(_mm_avg_epu8(a1, a0), _mm_cvtsi32_si128(r1));
      dst0[x] = ~_mm_cvtsi128_si32(_mm_shuffle_epi8(a0, mask));
      dst1[x] = ~_mm_cvtsi128_si32(_mm_shuffle_epi8(a1, mask));
      rpng_store_pixel_u8(raw1 + i, _mm_xor_si128(a1, inv), 3);
   }
}

static RPNG_SSSE3_TARGET void rpng_rgb16_avg_pair(uint32_t *dst0, uint32_t *dst1,
      const uint8_t *raw0, uint8_t *raw1, const uint8_t *prev,
      unsigned width, bool rgba)
{
   const __m128i inv = _mm_set1_epi8(-1);
   const __m128i rgb = rpng_rgb8_mask(rgba);
   const __m128i mask = _mm_add_epi8(rgb, rgb);
   /* Each unpack places the second pixel at byte eight. */
   const __m128i two = _mm_add_epi8(mask, _mm_setr_epi8(
         0,0,0,0,2,2,2,0,0,0,0,0,0,0,0,0));
   const __m128i tail = _mm_setr_epi8(4,5,8,9,10,11,12,13,0,0,0,0,0,0,0,0);
   __m128i a0 = inv;
   __m128i a1 = inv;
   size_t i = 0;
   unsigned x;
   /* The shuffle selects the high bytes of the big-endian samples.
    * Keep both bytes of each sample in the second row for prediction. */
   for (x = 0; x + 2 < width; x += 2, i += 12)
   {
      __m128i b = _mm_xor_si128(_mm_loadu_si128((const __m128i*)(prev + i)), inv);
      __m128i r0 = _mm_loadu_si128((const __m128i*)(raw0 + i));
      __m128i r1 = _mm_loadu_si128((const __m128i*)(raw1 + i));
      __m128i p0 = _mm_sub_epi8(_mm_avg_epu8(a0, b), r0);
      __m128i p1 = _mm_sub_epi8(_mm_avg_epu8(a1, p0), r1);
      __m128i v0, v1;
      a0 = _mm_sub_epi8(_mm_avg_epu8(p0, _mm_srli_si128(b, 6)),
            _mm_srli_si128(r0, 6));
      a1 = _mm_sub_epi8(_mm_avg_epu8(p1, a0), _mm_srli_si128(r1, 6));
      v0 = _mm_unpacklo_epi64(p0, a0);
      v1 = _mm_unpacklo_epi64(p1, a1);
      _mm_storel_epi64((__m128i*)(dst0 + x),
            _mm_xor_si128(_mm_shuffle_epi8(v0, two), inv));
      _mm_storel_epi64((__m128i*)(dst1 + x),
            _mm_xor_si128(_mm_shuffle_epi8(v1, two), inv));
      /* Two overlapping stores cover exactly twelve reconstructed bytes. */
      v1 = _mm_xor_si128(v1, inv);
      _mm_storel_epi64((__m128i*)(raw1 + i), v1);
      _mm_storel_epi64((__m128i*)(raw1 + i + 4), _mm_shuffle_epi8(v1, tail));
   }
   for (; x < width; x++, i += 6)
   {
      uint64_t b = 0, r0 = 0, r1 = 0;
      memcpy(&b, prev + i, 6);
      memcpy(&r0, raw0 + i, 6);
      memcpy(&r1, raw1 + i, 6);
      a0 = _mm_sub_epi8(_mm_avg_epu8(a0, _mm_xor_si128(
            _mm_loadl_epi64((const __m128i*)&b), inv)),
            _mm_loadl_epi64((const __m128i*)&r0));
      a1 = _mm_sub_epi8(_mm_avg_epu8(a1, a0), _mm_loadl_epi64((const __m128i*)&r1));
      rpng_store_wide(raw1 + i, _mm_xor_si128(a1, inv), 6);
      dst0[x] = ~_mm_cvtsi128_si32(_mm_shuffle_epi8(a0, mask));
      dst1[x] = ~_mm_cvtsi128_si32(_mm_shuffle_epi8(a1, mask));
   }
}

static RPNG_SSSE3_TARGET void rpng_copy_line_rgb_ssse3(uint32_t *data,
      const uint8_t *src, unsigned width, bool supports_rgba)
{
   unsigned i = 0;
   const __m128i shuf = rpng_rgb8_mask(supports_rgba);
   const __m128i ma   = _mm_set1_epi32((int)0xFF000000u);

   /* the load reads 4 bytes past the 12 consumed */
   for (; (int)(width - i) >= 6; i += 4)
      _mm_storeu_si128((__m128i*)(data + i), _mm_or_si128(_mm_shuffle_epi8(
            _mm_loadu_si128((const __m128i*)(src + (size_t)i * 3)), shuf),
            ma));

   if (supports_rgba)
   {
      for (; i < width; i++)
         data[i] = 0xFF000000u
                 | ((unsigned)src[i*3+2] << 16)
                 | ((unsigned)src[i*3+1] <<  8)
                 | ((unsigned)src[i*3+0]      );
   }
   else
   {
      for (; i < width; i++)
         data[i] = 0xFF000000u
                 | ((unsigned)src[i*3+0] << 16)
                 | ((unsigned)src[i*3+1] <<  8)
                 | ((unsigned)src[i*3+2]      );
   }
}

/* RGBA -> ARGB32 (the supports_rgba case is a plain copy and never
 * gets here): R and B trade places in every word. */
static RPNG_SSSE3_TARGET void rpng_copy_line_rgba_argb_ssse3(uint32_t *data,
      const uint8_t *src, unsigned width)
{
   unsigned i = 0;
   const __m128i shuf = _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7,
                                      10, 9, 8, 11, 14, 13, 12, 15);
   for (; (int)(width - i) >= 4; i += 4)
      _mm_storeu_si128((__m128i*)(data + i), _mm_shuffle_epi8(
            _mm_loadu_si128((const __m128i*)(src + (size_t)i * 4)), shuf));
   for (; i < width; i++)
      data[i] = ((unsigned)src[i*4+3] << 24) | ((unsigned)src[i*4+0] << 16)
              | ((unsigned)src[i*4+1] <<  8) | ((unsigned)src[i*4+2]);
}

/* Retain RGBA predictors in the inflate ring, and output ARGB while
 * the reconstructed pixels are still in registers. */
static RPNG_SSSE3_TARGET void rpng_sub_rgba_argb_ssse3(uint32_t *dst,
      uint8_t *raw, unsigned width)
{
   const __m128i swap = _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7,
         10, 9, 8, 11, 14, 13, 12, 15);
   __m128i carry = _mm_setzero_si128();
   unsigned i = 0;
   for (; width - i >= 4; i += 4)
   {
      uint8_t *p = raw + (size_t)i * 4;
      __m128i x = _mm_loadu_si128((const __m128i*)p);
      x = _mm_add_epi8(x, _mm_slli_si128(x, 4));
      x = _mm_add_epi8(x, _mm_slli_si128(x, 8));
      x = _mm_add_epi8(x, carry);
      _mm_storeu_si128((__m128i*)p, x);
      _mm_storeu_si128((__m128i*)(dst + i), _mm_shuffle_epi8(x, swap));
      carry = _mm_shuffle_epi32(x, 0xff);
   }
   if (i < width)
   {
      uint8_t *p = raw + (size_t)i * 4;
      unsigned j;
      for (j = 0; j < (width - i) * 4; j++)
         p[j] += (p - 4)[j];
      rpng_copy_line_rgba_argb_ssse3(dst + i, p, width - i);
   }
}

#if defined(RPNG_AVX2)
/* Reconstruct the RGBA bytes in the ring for the next row while
 * converting the same samples to output pixels. */
__attribute__((target("avx2")))
static void rpng_filter_up_rgba_argb_avx2(uint32_t *dst,
      uint8_t *raw, const uint8_t *prev, unsigned width)
{
   const __m256i swap = _mm256_setr_epi8(
         2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15,
         2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
   unsigned i = 0;
   for (; width - i >= 16; i += 16)
   {
      size_t off = (size_t)i * 4;
      __m256i a = _mm256_add_epi8(_mm256_loadu_si256((const __m256i*)(raw + off)),
            _mm256_loadu_si256((const __m256i*)(prev + off)));
      __m256i b = _mm256_add_epi8(_mm256_loadu_si256((const __m256i*)(raw + off + 32)),
            _mm256_loadu_si256((const __m256i*)(prev + off + 32)));
      _mm256_storeu_si256((__m256i*)(raw + off), a);
      _mm256_storeu_si256((__m256i*)(raw + off + 32), b);
      _mm256_storeu_si256((__m256i*)(dst + i), _mm256_shuffle_epi8(a, swap));
      _mm256_storeu_si256((__m256i*)(dst + i + 8), _mm256_shuffle_epi8(b, swap));
   }
   if (i < width)
   {
      size_t off = (size_t)i * 4;
      rpng_filter_up(raw + off, raw + off, prev + off, (width - i) * 4);
      rpng_copy_line_rgba_argb_ssse3(dst + i, raw + off, width - i);
   }
}
#endif
#endif /* RPNG_SSSE3 */

/* NEON RGBA → ARGB32/ABGR32 conversion: vld4_u8 de-interleaves all 4 channels. */
#if defined(RPNG_SIMD_NEON)
static void rpng_copy_line_rgba_neon(uint32_t *data,
      const uint8_t *src, unsigned width, bool supports_rgba)
{
   unsigned i = 0;
#if defined(__aarch64__) && !defined(MSB_FIRST)
   for (; width - i >= 4; i += 4)
   {
      uint8x16_t x = vld1q_u8(src + (size_t)i * 4);
      vst1q_u8((uint8_t*)(data + i), supports_rgba ? x : rpng_swap_rb_neon(x));
   }
#else
   for (; (int)(width - i) >= 8; i += 8)
   {
      uint8x8x4_t px  = vld4_u8(src + i * 4); /* de-interleave R,G,B,A */
      /* When supports_rgba, swap r and b to produce ABGR instead of ARGB */
      uint8x8_t   hi  = supports_rgba ? px.val[2] : px.val[0]; /* R or B → byte 2 */
      uint8x8_t   g   = px.val[1];
      uint8x8_t   lo  = supports_rgba ? px.val[0] : px.val[2]; /* B or R → byte 0 */
      uint8x8_t   a   = px.val[3];
      uint32x4_t lo_a  = vshlq_n_u32(vmovl_u16(vget_low_u16(vmovl_u8(a))),  24);
      uint32x4_t lo_hi = vshll_n_u16(vget_low_u16(vmovl_u8(hi)), 16);
      uint32x4_t lo_g  = vshll_n_u16(vget_low_u16(vmovl_u8(g)),   8);
      uint32x4_t lo_lo = vmovl_u16(vget_low_u16(vmovl_u8(lo)));
      uint32x4_t lo_px = vorrq_u32(vorrq_u32(lo_a, lo_hi), vorrq_u32(lo_g, lo_lo));
      uint32x4_t hi_a  = vshlq_n_u32(vmovl_u16(vget_high_u16(vmovl_u8(a))), 24);
      uint32x4_t hi_hi = vshll_n_u16(vget_high_u16(vmovl_u8(hi)), 16);
      uint32x4_t hi_g  = vshll_n_u16(vget_high_u16(vmovl_u8(g)),  8);
      uint32x4_t hi_lo = vmovl_u16(vget_high_u16(vmovl_u8(lo)));
      uint32x4_t hi_px = vorrq_u32(vorrq_u32(hi_a, hi_hi), vorrq_u32(hi_g, hi_lo));
      vst1q_u32(data + i,     lo_px);
      vst1q_u32(data + i + 4, hi_px);
   }
#endif
   if (supports_rgba)
   {
      for (; i < width; i++)
         data[i] = ((unsigned)src[i*4+3] << 24) | ((unsigned)src[i*4+2] << 16)
                 | ((unsigned)src[i*4+1] <<  8) | ((unsigned)src[i*4+0]);
   }
   else
   {
      for (; i < width; i++)
         data[i] = ((unsigned)src[i*4+3] << 24) | ((unsigned)src[i*4+0] << 16)
                 | ((unsigned)src[i*4+1] <<  8) | ((unsigned)src[i*4+2]);
   }
}

/* NEON RGB → ARGB32/ABGR32 conversion using vld3 de-interleave */
static void rpng_copy_line_rgb_neon(uint32_t *data,
      const uint8_t *src, unsigned width, bool supports_rgba)
{
   unsigned i = 0;
   for (; (int)(width - i) >= 8; i += 8)
   {
      uint8x8x3_t px  = vld3_u8(src + i * 3);
      uint8x8_t   hi  = supports_rgba ? px.val[2] : px.val[0];
      uint8x8_t   g   = px.val[1];
      uint8x8_t   lo  = supports_rgba ? px.val[0] : px.val[2];
      uint32x4_t lo_hi_v = vshll_n_u16(vget_low_u16(vmovl_u8(hi)),  16);
      uint32x4_t lo_g    = vshll_n_u16(vget_low_u16(vmovl_u8(g)),    8);
      uint32x4_t lo_lo_v = vmovl_u16(vget_low_u16(vmovl_u8(lo)));
      uint32x4_t lo_a    = vdupq_n_u32(0xFF000000u);
      uint32x4_t lo_px   = vorrq_u32(vorrq_u32(lo_a, lo_hi_v), vorrq_u32(lo_g, lo_lo_v));
      uint32x4_t hi_hi_v = vshll_n_u16(vget_high_u16(vmovl_u8(hi)), 16);
      uint32x4_t hi_g    = vshll_n_u16(vget_high_u16(vmovl_u8(g)),   8);
      uint32x4_t hi_lo_v = vmovl_u16(vget_high_u16(vmovl_u8(lo)));
      uint32x4_t hi_a    = vdupq_n_u32(0xFF000000u);
      uint32x4_t hi_px   = vorrq_u32(vorrq_u32(hi_a, hi_hi_v), vorrq_u32(hi_g, hi_lo_v));
      vst1q_u32(data + i,     lo_px);
      vst1q_u32(data + i + 4, hi_px);
   }
   if (supports_rgba)
   {
      for (; i < width; i++)
         data[i] = 0xFF000000u
                 | ((unsigned)src[i*3+2] << 16)
                 | ((unsigned)src[i*3+1] <<  8)
                 | ((unsigned)src[i*3+0]      );
   }
   else
   {
      for (; i < width; i++)
         data[i] = 0xFF000000u
                 | ((unsigned)src[i*3+0] << 16)
                 | ((unsigned)src[i*3+1] <<  8)
                 | ((unsigned)src[i*3+2]      );
   }
}
#endif /* RPNG_SIMD_NEON */

#if defined(DEBUG) || defined(RPNG_TEST)
#include <stdio.h>

static bool rpng_process_ihdr(struct png_ihdr *ihdr)
{
   uint8_t ihdr_depth = ihdr->depth;

   switch (ihdr->color_type)
   {
      case PNG_IHDR_COLOR_RGB:
      case PNG_IHDR_COLOR_GRAY_ALPHA:
      case PNG_IHDR_COLOR_RGBA:
         if (ihdr_depth != 8 && ihdr_depth != 16)
         {
            fprintf(stderr, "[RPNG] Error in line %d.\n", __LINE__);
            return false;
         }
         break;
      case PNG_IHDR_COLOR_GRAY:
         /* Valid bitdepths are: 1, 2, 4, 8, 16 */
         if (ihdr_depth > 16 || (0x977F7FFF << ihdr_depth) & 0x80000000)
         {
            fprintf(stderr, "[RPNG] Error in line %d.\n", __LINE__);
            return false;
         }
         break;
      case PNG_IHDR_COLOR_PLT:
         /* Valid bitdepths are: 1, 2, 4, 8 */
         if (ihdr_depth > 8 || (0x977F7FFF << ihdr_depth)  & 0x80000000)
         {
            fprintf(stderr, "[RPNG] Error in line %d.\n", __LINE__);
            return false;
         }
         break;
      default:
         fprintf(stderr, "[RPNG] Error in line %d.\n", __LINE__);
         return false;
   }

   /* On 32-bit hosts the per-row decode mallocs cannot fit much
    * more than 1 GiB of decoded RGBA, and an undersized malloc
    * combined with attacker-controlled dimensions has historically
    * been the heap-overflow primitive prompting the 0x4000 caps
    * in rbmp.c, rtga.c and rwebp.c.  Keep the tight cap there.
    *
    * On 64-bit the (size_t) casts in rpng_reverse_filter_init and
    * the final allocator make the per-row arithmetic overflow-safe
    * regardless of dimensions, and the 4 GiB output guard further
    * down in rpng_iterate_image already rejects images whose
    * decoded buffer cannot be addressed.  Loading a 30000x30000
    * RGBA image on a desktop with the RAM to spare is a legitimate
    * use case (cf. IrfanView), so do not impose the 0x4000 cap
    * there. */
#if SIZE_MAX <= 0xFFFFFFFFu
   if (ihdr->width > 0x4000u || ihdr->height > 0x4000u)
   {
      fprintf(stderr, "[RPNG] Error in line %d.\n", __LINE__);
      return false;
   }
#endif

#ifdef RPNG_TEST
   fprintf(stderr, "IHDR: (%u x %u), bpc = %u, palette = %s, color = %s, alpha = %s, adam7 = %s.\n",
         ihdr->width, ihdr->height,
         ihdr_depth, (ihdr->color_type == PNG_IHDR_COLOR_PLT) ? "yes" : "no",
         (ihdr->color_type & PNG_IHDR_COLOR_RGB)              ? "yes" : "no",
         (ihdr->color_type & PNG_IHDR_COLOR_GRAY_ALPHA)       ? "yes" : "no",
         ihdr->interlace == 1 ? "yes" : "no");
#endif

   return true;
}
#else
static bool rpng_process_ihdr(struct png_ihdr *ihdr)
{
   uint8_t ihdr_depth = ihdr->depth;

   switch (ihdr->color_type)
   {
      case PNG_IHDR_COLOR_RGB:
      case PNG_IHDR_COLOR_GRAY_ALPHA:
      case PNG_IHDR_COLOR_RGBA:
         if (ihdr_depth != 8 && ihdr_depth != 16)
            return false;
         break;
      case PNG_IHDR_COLOR_GRAY:
         /* Valid bitdepths are: 1, 2, 4, 8, 16 */
         if (ihdr_depth > 16 || (0x977F7FFF << ihdr_depth) & 0x80000000)
            return false;
         break;
      case PNG_IHDR_COLOR_PLT:
         /* Valid bitdepths are: 1, 2, 4, 8 */
         if (ihdr_depth > 8 || (0x977F7FFF << ihdr_depth)  & 0x80000000)
            return false;
         break;
      default:
         return false;
   }

   /* See the matching comment in the RPNG_TEST/DEBUG variant
    * above.  Cap only on 32-bit; 64-bit lets the (size_t)
    * widening + 4 GiB output guard handle large legitimate
    * images. */
#if SIZE_MAX <= 0xFFFFFFFFu
   if (ihdr->width > 0x4000u || ihdr->height > 0x4000u)
      return false;
#endif

   return true;
}
#endif

static void rpng_reverse_filter_copy_line_rgb(uint32_t *data,
      const uint8_t *decoded, unsigned width, unsigned bpp,
      bool supports_rgba, bool want_10bit)
{
   int i;

   /* bpp here is ihdr->depth: bits per SAMPLE (8 or 16), not bits per
    * pixel - the scalar loop below strides bpp/8 bytes per channel.
    * Fast path for 8-bit depth: each pixel is exactly 3 bytes. */
   if (bpp == 8)
   {
#if defined(RPNG_SIMD_NEON)
      rpng_copy_line_rgb_neon(data, decoded, width, supports_rgba);
      return;
#elif defined(RPNG_SIMD_SSE2)
      rpng_copy_line_rgb_sse2(data, decoded, width, supports_rgba);
      return;
#endif
   }

   /* 16-bit source requested as 10-bit output: pack XRGB2101010
    * (R in bits [29:20], G [19:10], B [9:0]) from the full 16-bit samples,
    * scaled 16->10 bit by >> 6. Independent of supports_rgba: the packed
    * layout is a fixed R-high ordering the 10-bit upload paths expect. */
   if (want_10bit && bpp == 16)
   {
      for (i = 0; i < (int)width; i++, decoded += 6)
      {
         uint32_t r = (((uint32_t)decoded[0] << 8) | decoded[1]) >> 6;
         uint32_t g = (((uint32_t)decoded[2] << 8) | decoded[3]) >> 6;
         uint32_t b = (((uint32_t)decoded[4] << 8) | decoded[5]) >> 6;
         /* Top 2 bits = alpha 3 (opaque), matching the video 10-bit blit;
          * A2R10G10B10_UNORM samples these as alpha, so leaving them 0 would
          * render the image fully transparent. */
         data[i]    = (r << 20) | (g << 10) | b | 0xC0000000u;
      }
      return;
   }

   bpp /= 8;

   if (supports_rgba)
   {
      for (i = 0; i < (int)width; i++)
      {
         uint32_t r, g, b;
         r        = *decoded;
         decoded += bpp;
         g        = *decoded;
         decoded += bpp;
         b        = *decoded;
         decoded += bpp;
         data[i]  = (0xffu << 24) | (b << 16) | (g << 8) | (r << 0);
      }
   }
   else
   {
      for (i = 0; i < (int)width; i++)
      {
         uint32_t r, g, b;
         r        = *decoded;
         decoded += bpp;
         g        = *decoded;
         decoded += bpp;
         b        = *decoded;
         decoded += bpp;
         data[i]  = (0xffu << 24) | (r << 16) | (g << 8) | (b << 0);
      }
   }
}

#if defined(RPNG_SSSE3)
/* Four RGB16 pixels occupy 24 bytes. Overlapping loads at offsets 0
 * and 8 stay inside the group. Select each channel's high byte and
 * leave the alpha lanes clear for the opaque mask. */
static RPNG_SSSE3_TARGET INLINE __m128i rpng_rgb16_pixels(
      __m128i lo, __m128i hi, bool rgba)
{
   const __m128i opaque = _mm_set1_epi32((int)0xff000000);
   const __m128i low_mask = rgba
         ? _mm_setr_epi8(0, 2, 4, -1, 6, 8, 10, -1, 12, 14, -1, -1, -1, -1, -1, -1)
         : _mm_setr_epi8(4, 2, 0, -1, 10, 8, 6, -1, -1, 14, 12, -1, -1, -1, -1, -1);
   const __m128i high_mask = rgba
         ? _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 8, -1, 10, 12, 14, -1)
         : _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, 8, -1, -1, -1, 14, 12, 10, -1);
   return _mm_or_si128(opaque, _mm_or_si128(_mm_shuffle_epi8(lo, low_mask),
         _mm_shuffle_epi8(hi, high_mask)));
}

static RPNG_SSSE3_TARGET void rpng_copy_line_rgb16_ssse3(uint32_t *dst,
      const uint8_t *src, unsigned width, bool rgba)
{
   while (width >= 4)
   {
      __m128i lo = _mm_loadu_si128((const __m128i*)src);
      __m128i hi = _mm_loadu_si128((const __m128i*)(src + 8));
      _mm_storeu_si128((__m128i*)dst, rpng_rgb16_pixels(lo, hi, rgba));
      width -= 4;
      src += 24;
      dst += 4;
   }
   if (width)
      rpng_reverse_filter_copy_line_rgb(dst, src, width, 16, rgba, false);
}

/* Retain the reconstructed bytes for the next row's predictor. */
static RPNG_SSSE3_TARGET INLINE __m128i rpng_up_vector(uint8_t *raw,
      const uint8_t *prev)
{
   __m128i v = _mm_add_epi8(_mm_loadu_si128((const __m128i*)raw),
         _mm_loadu_si128((const __m128i*)prev));
   _mm_storeu_si128((__m128i*)raw, v);
   return v;
}

static RPNG_SSSE3_TARGET INLINE void rpng_store_rgb8_block(
      uint32_t *dst, __m128i a, __m128i b, __m128i c, __m128i mask)
{
   const __m128i alpha = _mm_set1_epi32((int)0xff000000);
   _mm_storeu_si128((__m128i*)dst,
         _mm_or_si128(alpha, _mm_shuffle_epi8(a, mask)));
   _mm_storeu_si128((__m128i*)(dst + 4),
         _mm_or_si128(alpha, _mm_shuffle_epi8(_mm_alignr_epi8(b, a, 12), mask)));
   _mm_storeu_si128((__m128i*)(dst + 8),
         _mm_or_si128(alpha, _mm_shuffle_epi8(_mm_alignr_epi8(c, b, 8), mask)));
   _mm_storeu_si128((__m128i*)(dst + 12),
         _mm_or_si128(alpha, _mm_shuffle_epi8(_mm_srli_si128(c, 4), mask)));
}

/* Three vectors hold sixteen RGB8 pixels. Align four 12-byte
 * groups in registers without loading beyond the end of the row. */
static RPNG_SSSE3_TARGET void rpng_filter_up_rgb8_ssse3(uint32_t *dst,
      uint8_t *raw, const uint8_t *prev, unsigned width, bool rgba)
{
   const __m128i mask = rpng_rgb8_mask(rgba);
   while (width >= 16)
   {
      __m128i a = rpng_up_vector(raw, prev);
      __m128i b = rpng_up_vector(raw + 16, prev + 16);
      __m128i c = rpng_up_vector(raw + 32, prev + 32);
      rpng_store_rgb8_block(dst, a, b, c, mask);
      dst += 16;
      raw += 48;
      prev += 48;
      width -= 16;
   }
   if (width)
   {
      rpng_filter_up(raw, raw, prev, width * 3);
      rpng_copy_line_rgb_ssse3(dst, raw, width, rgba);
   }
}

static RPNG_SSSE3_TARGET INLINE void rpng_store_rgb16_block(
      uint32_t *dst, __m128i a, __m128i b, __m128i c, bool rgba)
{
   _mm_storeu_si128((__m128i*)dst,
         rpng_rgb16_pixels(a, _mm_alignr_epi8(b, a, 8), rgba));
   _mm_storeu_si128((__m128i*)(dst + 4),
         rpng_rgb16_pixels(_mm_alignr_epi8(c, b, 8), c, rgba));
}

/* Eight RGB16 pixels occupy exactly three vectors. Reconstruct each
 * byte once for the next row and align the two four-pixel windows
 * in registers for display. */
static RPNG_SSSE3_TARGET void rpng_filter_up_rgb16_ssse3(uint32_t *dst,
      uint8_t *raw, const uint8_t *prev, unsigned width, bool rgba)
{
   while (width >= 8)
   {
      __m128i a = rpng_up_vector(raw, prev);
      __m128i b = rpng_up_vector(raw + 16, prev + 16);
      __m128i c = rpng_up_vector(raw + 32, prev + 32);
      rpng_store_rgb16_block(dst, a, b, c, rgba);
      dst += 8;
      raw += 48;
      prev += 48;
      width -= 8;
   }
   if (width)
   {
      rpng_filter_up(raw, raw, prev, width * 6);
      rpng_copy_line_rgb16_ssse3(dst, raw, width, rgba);
   }
}

/* Form each prefix independently. Only the shuffle of the previous
 * vector's final pixel and the last add are serial. */
static RPNG_SSSE3_TARGET INLINE __m128i rpng_sub_rgb_vector(uint8_t *row,
      unsigned bpp, __m128i repeat, __m128i *carry)
{
   __m128i x = _mm_loadu_si128((const __m128i*)row);
   if (bpp == 3)
      x = _mm_add_epi8(x, _mm_slli_si128(x, 3));
   x = _mm_add_epi8(x, _mm_slli_si128(x, 6));
   x = _mm_add_epi8(x, _mm_slli_si128(x, 12));
   x = _mm_add_epi8(x, *carry);
   _mm_storeu_si128((__m128i*)row, x);
   *carry = _mm_shuffle_epi8(x, repeat);
   return x;
}

/* A null destination leaves conversion to the normal row path. */
static RPNG_SSSE3_TARGET void rpng_sub_rgb(uint8_t *row, size_t pitch,
      unsigned bpp, uint32_t *dst, bool rgba)
{
   size_t i = 0;
   size_t converted = 0;
   __m128i carry = _mm_setzero_si128();
   const __m128i repeat = bpp == 3
      ? _mm_setr_epi8(13,14,15,13,14,15,13,14,15,13,14,15,13,14,15,13)
      : _mm_setr_epi8(10,11,12,13,14,15,10,11,12,13,14,15,10,11,12,13);
   if (dst)
   {
      const __m128i mask = rpng_rgb8_mask(rgba);
      for (; pitch - i >= 48; i += 48)
      {
         __m128i a = rpng_sub_rgb_vector(row + i, bpp, repeat, &carry);
         __m128i b = rpng_sub_rgb_vector(row + i + 16, bpp, repeat, &carry);
         __m128i c = rpng_sub_rgb_vector(row + i + 32, bpp, repeat, &carry);
         if (bpp == 3)
         {
            rpng_store_rgb8_block(dst, a, b, c, mask);
            dst += 16;
         }
         else
         {
            rpng_store_rgb16_block(dst, a, b, c, rgba);
            dst += 8;
         }
      }
      converted = i;
   }
   for (; pitch - i >= 16; i += 16)
      rpng_sub_rgb_vector(row + i, bpp, repeat, &carry);
   if (!i)
      i = bpp;
   for (; i < pitch; i++)
      row[i] += row[i - bpp];
   if (dst && converted < pitch)
   {
      unsigned bytes = (unsigned)(pitch - converted);
      if (bpp == 3)
         rpng_copy_line_rgb_ssse3(dst, row + converted, bytes / 3, rgba);
      else
         rpng_copy_line_rgb16_ssse3(dst, row + converted, bytes / 6, rgba);
   }
}

/* Each load covers two complete RGB16 pixels. Shuffle the big-endian
 * samples into native words, then pack the ten high bits of each.
 * The multiply-add combines adjacent blue and green words as B + 1024*G. */
static RPNG_SSSE3_TARGET INLINE void rpng_rgb16_channels(
      __m128i lo, __m128i hi, __m128i *bg, __m128i *red)
{
   const __m128i bg0 = _mm_setr_epi8(5, 4, 3, 2, 11, 10, 9, 8,
         -1, -1, -1, -1, -1, -1, -1, -1);
   const __m128i bg1 = _mm_setr_epi8(9, 8, 7, 6, 15, 14, 13, 12,
         -1, -1, -1, -1, -1, -1, -1, -1);
   const __m128i red0 = _mm_setr_epi8(1, 0, -1, -1, 7, 6, -1, -1,
         -1, -1, -1, -1, -1, -1, -1, -1);
   const __m128i red1 = _mm_setr_epi8(5, 4, -1, -1, 11, 10, -1, -1,
         -1, -1, -1, -1, -1, -1, -1, -1);
   *bg = _mm_unpacklo_epi64(_mm_shuffle_epi8(lo, bg0),
         _mm_shuffle_epi8(hi, bg1));
   *red = _mm_unpacklo_epi64(_mm_shuffle_epi8(lo, red0),
         _mm_shuffle_epi8(hi, red1));
}

static RPNG_SSSE3_TARGET INLINE __m128i rpng_pack_rgb10(__m128i bg, __m128i red)
{
   const __m128i weights = _mm_set1_epi32((1024 << 16) | 1);
   bg = _mm_madd_epi16(_mm_srli_epi16(bg, 6), weights);
   red = _mm_slli_epi32(_mm_srli_epi32(red, 6), 20);
   return _mm_or_si128(red, bg);
}

static RPNG_SSSE3_TARGET void rpng_copy_line_rgb10_ssse3(uint32_t *dst,
      const uint8_t *src, unsigned width)
{
   const __m128i opaque = _mm_set1_epi32((int)0xc0000000u);
   while (width >= 4)
   {
      __m128i lo = _mm_loadu_si128((const __m128i*)src);
      __m128i hi = _mm_loadu_si128((const __m128i*)(src + 8));
      __m128i bg, red;
      rpng_rgb16_channels(lo, hi, &bg, &red);
      _mm_storeu_si128((__m128i*)dst, _mm_or_si128(opaque, rpng_pack_rgb10(bg, red)));
      src += 24;
      dst += 4;
      width -= 4;
   }
   if (width)
      rpng_reverse_filter_copy_line_rgb(dst, src, width, 16, false, true);
}

/* Compare all 48 source bits before either output format drops precision. */
static RPNG_SSSE3_TARGET unsigned rpng_rgb16_key_ssse3(uint32_t *dst,
      const uint8_t *src, unsigned width,
      const struct rpng_process *pngp, size_t step)
{
   const uint16_t *key = pngp->trns_key;
   const __m128i key_bg = _mm_set1_epi32((int)(((uint32_t)key[1] << 16) | key[2]));
   const __m128i key_red = _mm_set1_epi32(key[0]);
   const __m128i alpha = _mm_set1_epi32(pngp->want_10bit
         ? (int)0xc0000000u : (int)0xff000000u);
   unsigned i = 0;
   for (; width - i >= 4; i += 4, src += 24)
   {
      __m128i lo = _mm_loadu_si128((const __m128i*)src);
      __m128i hi = _mm_loadu_si128((const __m128i*)(src + 8));
      __m128i bg, red, match, pixels;
      rpng_rgb16_channels(lo, hi, &bg, &red);
      match = _mm_and_si128(_mm_cmpeq_epi32(bg, key_bg), _mm_cmpeq_epi32(red, key_red));
      pixels = pngp->want_10bit ? _mm_or_si128(alpha, rpng_pack_rgb10(bg, red))
            : rpng_rgb16_pixels(lo, hi, pngp->supports_rgba);
      rpng_store_four(dst + i * step, step,
            _mm_andnot_si128(_mm_and_si128(match, alpha), pixels));
   }
   return i;
}
#endif

static void rpng_reverse_filter_copy_line_rgba(uint32_t *data,
      const uint8_t *decoded, unsigned width, unsigned bpp,
      bool supports_rgba)
{
   int i;

   /* bpp here is ihdr->depth: bits per SAMPLE (8 or 16), not bits per
    * pixel - the scalar loop below strides bpp/8 bytes per channel.
    * Fast paths for 8-bit depth: each pixel is exactly 4 bytes. */
   if (bpp == 8)
   {
#if !defined(MSB_FIRST)
      /* The unfiltered scanline bytes are already R,G,B,A in memory
       * order, which on a little-endian host is exactly the ABGR32
       * word layout the supports_rgba output wants: the conversion is
       * the identity, so copy the row wholesale. */
      if (supports_rgba)
      {
         memcpy(data, decoded, (size_t)width * 4);
         return;
      }
#endif
#if defined(RPNG_SIMD_NEON)
      rpng_copy_line_rgba_neon(data, decoded, width, supports_rgba);
      return;
#elif defined(RPNG_SIMD_SSE2)
      rpng_copy_line_rgba_sse2(data, decoded, width, supports_rgba);
      return;
#endif
   }

   bpp /= 8;

   if (supports_rgba)
   {
      for (i = 0; i < (int)width; i++)
      {
         uint32_t r, g, b, a;
         r        = *decoded;
         decoded += bpp;
         g        = *decoded;
         decoded += bpp;
         b        = *decoded;
         decoded += bpp;
         a        = *decoded;
         decoded += bpp;
         data[i]  = (a << 24) | (b << 16) | (g << 8) | (r << 0);
      }
   }
   else
   {
      for (i = 0; i < (int)width; i++)
      {
         uint32_t r, g, b, a;
         r        = *decoded;
         decoded += bpp;
         g        = *decoded;
         decoded += bpp;
         b        = *decoded;
         decoded += bpp;
         a        = *decoded;
         decoded += bpp;
         data[i]  = (a << 24) | (r << 16) | (g << 8) | (b << 0);
      }
   }
}

#if defined(RPNG_SSSE3)
/* Each 16-byte load holds two RGBA16 pixels in PNG byte order. */
static RPNG_SSSE3_TARGET INLINE __m128i rpng_rgba16_mask(bool rgba)
{
   return rgba
         ? _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1)
         : _mm_setr_epi8(4, 2, 0, 6, 12, 10, 8, 14, -1, -1, -1, -1, -1, -1, -1, -1);
}

static RPNG_SSSE3_TARGET void rpng_copy_line_rgba16_ssse3(uint32_t *dst,
      const uint8_t *src, unsigned width, bool rgba)
{
   const __m128i mask = rpng_rgba16_mask(rgba);
   while (width >= 2)
   {
      __m128i samples = _mm_loadu_si128((const __m128i*)src);
      _mm_storel_epi64((__m128i*)dst, _mm_shuffle_epi8(samples, mask));
      src += 16;
      dst += 2;
      width -= 2;
   }
   if (width)
      rpng_reverse_filter_copy_line_rgba(dst, src, width, 16, rgba);
}

/* Sub propagates the final sample across the next vector. */
static RPNG_SSSE3_TARGET INLINE __m128i rpng_gray_sub_vector(uint8_t *raw,
      __m128i *carry, unsigned step)
{
   __m128i v = _mm_loadu_si128((const __m128i*)raw);
   if (step == 1)
      v = _mm_add_epi8(v, _mm_slli_si128(v, 1));
   if (step <= 2)
      v = _mm_add_epi8(v, _mm_slli_si128(v, 2));
   v = _mm_add_epi8(v, _mm_slli_si128(v, 4));
   v = _mm_add_epi8(v, _mm_slli_si128(v, 8));
   v = _mm_add_epi8(v, *carry);
   if (step == 4)
      *carry = _mm_shuffle_epi32(v, 0xff);
   else
      *carry = _mm_shuffle_epi8(v, step == 1 ? _mm_set1_epi8(15) : _mm_set1_epi16(0x0f0e));
   _mm_storeu_si128((__m128i*)raw, v);
   return v;
}
#endif

#if defined(RPNG_AVX2) && defined(RPNG_SSSE3)
/* Expand eight gray samples per shuffle. Repeat the input in both
 * lanes so each half can select four consecutive samples. */
__attribute__((target("avx2")))
static INLINE void rpng_store_gray_avx2(uint32_t *dst, __m128i samples, unsigned depth)
{
   const __m256i alpha = _mm256_set1_epi32((int)0xff000000);
   const __m256i indices = _mm256_setr_epi8(
         0,0,0,0, 1,1,1,1, 2,2,2,2, 3,3,3,3,
         4,4,4,4, 5,5,5,5, 6,6,6,6, 7,7,7,7);
   const __m256i high = _mm256_add_epi8(indices, _mm256_set1_epi8(8));
   const __m256i even = _mm256_add_epi8(indices, indices);
   __m256i g = _mm256_broadcastsi128_si256(samples);
   _mm256_storeu_si256((__m256i*)dst, _mm256_or_si256(alpha,
         _mm256_shuffle_epi8(g, depth == 8 ? indices : even)));
   if (depth == 8)
      _mm256_storeu_si256((__m256i*)(dst + 8),
            _mm256_or_si256(alpha, _mm256_shuffle_epi8(g, high)));
}

/* A null previous row selects Sub. Keep the filter and sample size
 * decisions outside the scanline loops. */
__attribute__((target("avx2")))
static void rpng_gray_avx2(uint32_t *dst, uint8_t *raw,
      const uint8_t *prev, unsigned width, unsigned depth)
{
   __m128i carry = _mm_setzero_si128();
   size_t i = 0;
   unsigned x = 0;
   if (depth == 8)
   {
      if (prev)
         for (; width - x >= 16; x += 16, i += 16)
            rpng_store_gray_avx2(dst + x, rpng_up_vector(raw + i, prev + i), 8);
      else
         for (; width - x >= 16; x += 16, i += 16)
            rpng_store_gray_avx2(dst + x, rpng_gray_sub_vector(raw + i, &carry, 1), 8);
   }
   else
   {
      if (prev)
         for (; width - x >= 8; x += 8, i += 16)
            rpng_store_gray_avx2(dst + x, rpng_up_vector(raw + i, prev + i), 16);
      else
         for (; width - x >= 8; x += 8, i += 16)
            rpng_store_gray_avx2(dst + x, rpng_gray_sub_vector(raw + i, &carry, 2), 16);
   }
   /* A complete block precedes the tail, so Sub can borrow its last sample. */
   if (!prev)
      prev = raw + i - depth / 8;
   else
      prev += i;
   for (; x < width; x++, i += depth / 8, prev += depth / 8)
   {
      raw[i] += prev[0];
      if (depth == 16)
         raw[i + 1] += prev[1];
      dst[x] = 0xff000000u | (raw[i] * 0x010101u);
   }
}

__attribute__((target("avx2")))
static void rpng_filter_up_rgba16_avx2(uint32_t *dst, uint8_t *raw,
      const uint8_t *prev, unsigned width, bool rgba)
{
   const __m256i mask = _mm256_set1_epi16(255);
   const __m256i swap = _mm256_broadcastsi128_si256(_mm_setr_epi8(
         2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15));
   while (width >= 8)
   {
      __m256i a = _mm256_add_epi8(_mm256_loadu_si256((const __m256i*)raw),
            _mm256_loadu_si256((const __m256i*)prev));
      __m256i b = _mm256_add_epi8(_mm256_loadu_si256((const __m256i*)(raw + 32)),
            _mm256_loadu_si256((const __m256i*)(prev + 32)));
      /* Keep each big-endian sample's first byte for display, but
       * retain both reconstructed bytes for the next row. */
      __m256i pixels = _mm256_packus_epi16(_mm256_and_si256(a, mask),
            _mm256_and_si256(b, mask));
      _mm256_storeu_si256((__m256i*)raw, a);
      _mm256_storeu_si256((__m256i*)(raw + 32), b);
      pixels = _mm256_permute4x64_epi64(pixels, 0xd8);
      if (!rgba)
         pixels = _mm256_shuffle_epi8(pixels, swap);
      _mm256_storeu_si256((__m256i*)dst, pixels);
      dst += 8;
      raw += 64;
      prev += 64;
      width -= 8;
   }
   if (width)
   {
      rpng_filter_up(raw, raw, prev, width * 8);
      rpng_copy_line_rgba16_ssse3(dst, raw, width, rgba);
   }
}
#endif

/* Greyscale expansion, vector fast paths for the byte-aligned depths.
 * A grey sample g becomes the word (0xFF<<24)|(g<<16)|(g<<8)|g; ORing
 * the splatted word with 0xFF000000 forces the alpha lane regardless
 * of g.  Depth 16 keeps the high byte only, matching the scalar path
 * (PNG stores samples big-endian, so the high byte is the even one).
 * Packed depths use the palette path below. */
#if defined(RPNG_SIMD_SSE2)
static unsigned rpng_copy_line_bw8_sse2(uint32_t *data,
      const uint8_t *decoded, unsigned width)
{
   unsigned i = 0;
   const __m128i amask = _mm_set1_epi32((int)0xFF000000u);
   for (; (int)(width - i) >= 16; i += 16)
   {
      __m128i g  = _mm_loadu_si128((const __m128i*)(decoded + i));
      __m128i lo = _mm_unpacklo_epi8(g, g);  /* g0 g0 g1 g1 ..  */
      __m128i hi = _mm_unpackhi_epi8(g, g);
      _mm_storeu_si128((__m128i*)(data + i + 0),
            _mm_or_si128(_mm_unpacklo_epi16(lo, lo), amask));
      _mm_storeu_si128((__m128i*)(data + i + 4),
            _mm_or_si128(_mm_unpackhi_epi16(lo, lo), amask));
      _mm_storeu_si128((__m128i*)(data + i + 8),
            _mm_or_si128(_mm_unpacklo_epi16(hi, hi), amask));
      _mm_storeu_si128((__m128i*)(data + i + 12),
            _mm_or_si128(_mm_unpackhi_epi16(hi, hi), amask));
   }
   return i;
}

static unsigned rpng_copy_line_bw16_sse2(uint32_t *data,
      const uint8_t *decoded, unsigned width)
{
   unsigned i = 0;
   const __m128i amask = _mm_set1_epi32((int)0xFF000000u);
   const __m128i bmask = _mm_set1_epi16(0x00FF);
   for (; (int)(width - i) >= 8; i += 8)
   {
      /* 8 big-endian 16-bit samples: high bytes sit in the low byte
       * of each LE 16-bit lane. */
      __m128i v  = _mm_loadu_si128((const __m128i*)(decoded + (size_t)i * 2));
      __m128i g  = _mm_packus_epi16(_mm_and_si128(v, bmask), _mm_setzero_si128());
      __m128i lo = _mm_unpacklo_epi8(g, g);
      _mm_storeu_si128((__m128i*)(data + i + 0),
            _mm_or_si128(_mm_unpacklo_epi16(lo, lo), amask));
      _mm_storeu_si128((__m128i*)(data + i + 4),
            _mm_or_si128(_mm_unpackhi_epi16(lo, lo), amask));
   }
   return i;
}
#elif defined(RPNG_SIMD_NEON)
static unsigned rpng_copy_line_bw8_neon(uint32_t *data,
      const uint8_t *decoded, unsigned width)
{
   unsigned i = 0;
   for (; (int)(width - i) >= 8; i += 8)
   {
      uint8x8x4_t o;
      uint8x8_t g = vld1_u8(decoded + i);
      o.val[0]    = g;
      o.val[1]    = g;
      o.val[2]    = g;
      o.val[3]    = vdup_n_u8(0xFF);
      vst4_u8((uint8_t*)(data + i), o);
   }
   return i;
}

static unsigned rpng_copy_line_bw16_neon(uint32_t *data,
      const uint8_t *decoded, unsigned width)
{
   unsigned i = 0;
   for (; (int)(width - i) >= 8; i += 8)
   {
      /* De-interleave (hi,lo) byte pairs; val[0] is the high bytes. */
      uint8x8x2_t v = vld2_u8(decoded + (size_t)i * 2);
      uint8x8x4_t o;
      o.val[0]      = v.val[0];
      o.val[1]      = v.val[0];
      o.val[2]      = v.val[0];
      o.val[3]      = vdup_n_u8(0xFF);
      vst4_u8((uint8_t*)(data + i), o);
   }
   return i;
}
#endif /* RPNG_SIMD_SSE2 / RPNG_SIMD_NEON */

static void rpng_reverse_filter_copy_line_bw(uint32_t *data,
      const uint8_t *decoded, unsigned width, unsigned depth)
{
   int i;

   if (depth == 16)
   {
      unsigned j = 0;
#if defined(RPNG_SIMD_SSE2)
      j = rpng_copy_line_bw16_sse2(data, decoded, width);
#elif defined(RPNG_SIMD_NEON)
      j = rpng_copy_line_bw16_neon(data, decoded, width);
#endif
      for (i = (int)j; i < (int)width; i++)
      {
         uint32_t val = decoded[i << 1];
         data[i]      = (val * 0x010101) | (0xffu << 24);
      }
   }
   else
   {
      unsigned j = 0;
#if defined(RPNG_SIMD_SSE2)
      j = rpng_copy_line_bw8_sse2(data, decoded, width);
#elif defined(RPNG_SIMD_NEON)
      j = rpng_copy_line_bw8_neon(data, decoded, width);
#endif
      for (i = (int)j; i < (int)width; i++)
         data[i] = ((uint32_t)decoded[i] * 0x010101) | (0xffu << 24);
   }
}

static void rpng_reverse_filter_copy_line_gray_alpha(uint32_t *data,
      const uint8_t *decoded, unsigned width,
      unsigned bpp)
{
   int i;

   bpp /= 8;

   for (i = 0; i < (int)width; i++)
   {
      uint32_t gray, alpha;

      gray     = *decoded;
      decoded += bpp;
      alpha    = *decoded;
      decoded += bpp;

      data[i]  = (gray * 0x010101) | (alpha << 24);
   }
}

#if defined(RPNG_SSSE3)
static RPNG_SSSE3_TARGET INLINE void rpng_store_gray_alpha(
      uint32_t *data, __m128i v, unsigned depth)
{
   if (depth == 16)
   {
      /* Each big-endian gray/alpha pair contributes its two high bytes. */
      const __m128i mask = _mm_setr_epi8(0,0,0,2, 4,4,4,6, 8,8,8,10, 12,12,12,14);
      _mm_storeu_si128((__m128i*)data, _mm_shuffle_epi8(v, mask));
   }
   else
   {
      const __m128i lo = _mm_setr_epi8(0,0,0,1, 2,2,2,3, 4,4,4,5, 6,6,6,7);
      const __m128i hi = _mm_setr_epi8(8,8,8,9, 10,10,10,11,
            12,12,12,13, 14,14,14,15);
      _mm_storeu_si128((__m128i*)data, _mm_shuffle_epi8(v, lo));
      _mm_storeu_si128((__m128i*)(data + 4), _mm_shuffle_epi8(v, hi));
   }
}

static RPNG_SSSE3_TARGET void rpng_copy_line_gray_alpha_ssse3(
      uint32_t *data, const uint8_t *src, unsigned width, unsigned depth)
{
   /* Load the whole block before either store: on the last row
    * the source can overlap the output. */
   if (depth == 8)
      for (; width >= 8; width -= 8, src += 16, data += 8)
         rpng_store_gray_alpha(data, _mm_loadu_si128((const __m128i*)src), 8);
   else
      for (; width >= 4; width -= 4, src += 16, data += 4)
         rpng_store_gray_alpha(data, _mm_loadu_si128((const __m128i*)src), 16);
   rpng_reverse_filter_copy_line_gray_alpha(data, src, width, depth);
}

/* Retain both channels in the ring for prediction. A null prev selects Sub. */
static RPNG_SSSE3_TARGET void rpng_filter_gray_alpha_ssse3(uint32_t *dst,
      uint8_t *raw, const uint8_t *prev, unsigned width, unsigned depth)
{
   __m128i carry = _mm_setzero_si128();
   size_t i = 0;
   unsigned x = 0;
   if (depth == 8)
   {
      if (prev)
         for (; width - x >= 8; x += 8, i += 16)
            rpng_store_gray_alpha(dst + x, rpng_up_vector(raw + i, prev + i), 8);
      else
         for (; width - x >= 8; x += 8, i += 16)
            rpng_store_gray_alpha(dst + x, rpng_gray_sub_vector(raw + i, &carry, 2), 8);
   }
   else
   {
      if (prev)
         for (; width - x >= 4; x += 4, i += 16)
            rpng_store_gray_alpha(dst + x, rpng_up_vector(raw + i, prev + i), 16);
      else
         for (; width - x >= 4; x += 4, i += 16)
            rpng_store_gray_alpha(dst + x, rpng_gray_sub_vector(raw + i, &carry, 4), 16);
   }
   if (x < width)
   {
      unsigned step = 2 * (depth / 8);
      /* Sub has at least one complete block to its left. */
      const uint8_t *prediction = prev ? prev + i : raw + i - step;
      for (; x < width; x++, i += step, prediction += step)
      {
         raw[i] += prediction[0];
         raw[i + 1] += prediction[1];
         if (depth == 16)
         {
            raw[i + 2] += prediction[2];
            raw[i + 3] += prediction[3];
         }
         dst[x] = raw[i] * 0x010101u | ((uint32_t)raw[i + depth / 8] << 24);
      }
   }
}
#endif

/* Broadcast uniform runs directly into the output. Mixed blocks
 * retain scalar palette lookups to avoid the cost of gathers. */
#if defined(RPNG_AVX2)
__attribute__((target("avx2")))
static void rpng_palette_avx2(uint32_t *dst, const uint8_t *src,
      unsigned width, const uint32_t *palette)
{
   while (width >= 32)
   {
      __m256i indices = _mm256_loadu_si256((const __m256i*)src);
      __m256i first = _mm256_set1_epi8((char)src[0]);
      __m256i diff = _mm256_xor_si256(indices, first);
      if (_mm256_testz_si256(diff, diff))
      {
         __m256i color = _mm256_set1_epi32((int)palette[src[0]]);
         unsigned i;
         /* Keep the same broadcast while the next block matches.
          * Leave the last full block for the stores below. */
         while (width >= 64)
         {
            __m256i next = _mm256_loadu_si256((const __m256i*)(src + 32));
            __m256i delta = _mm256_xor_si256(indices, next);
            if (!_mm256_testz_si256(delta, delta))
               break;
            for (i = 0; i < 32; i += 8)
               _mm256_storeu_si256((__m256i*)(dst + i), color);
            src += 32;
            dst += 32;
            width -= 32;
         }
         for (i = 0; i < 32; i += 8)
            _mm256_storeu_si256((__m256i*)(dst + i), color);
      }
      else
      {
         unsigned i;
         for (i = 0; i < 32; i += 8)
         {
            uint64_t block;
            memcpy(&block, src + i, sizeof(block));
            if (((block << 8) | (block >> 56)) == block)
            {
               __m256i color = _mm256_set1_epi32((int)palette[src[i]]);
               _mm256_storeu_si256((__m256i*)(dst + i), color);
            }
            else
            {
               unsigned j;
               for (j = 0; j < 8; j++)
                  dst[i + j] = palette[src[i + j]];
            }
         }
      }
      src += 32;
      dst += 32;
      width -= 32;
   }
   for (; width; width--)
      *dst++ = palette[*src++];
}
#endif

#if defined(RPNG_AVX2)
/* Repeat the palette across eight lanes so only the low one or two
 * index bits affect each permutation. PNG packs the left pixel first,
 * starting at the high bit of each byte. */
__attribute__((target("avx2")))
static unsigned rpng_palette_small_avx2(uint32_t *dst, const uint8_t *src,
      unsigned width, unsigned depth, const uint32_t *palette)
{
   unsigned x = 0;
   if (depth == 1)
   {
      const __m256i colors = _mm256_broadcastq_epi64(
            _mm_loadl_epi64((const __m128i*)palette));
      const __m256i shifts = _mm256_setr_epi32(7,6,5,4,3,2,1,0);
      for (; width - x >= 8; x += 8, src++)
      {
         __m256i indices = _mm256_srlv_epi32(_mm256_set1_epi32(*src), shifts);
         _mm256_storeu_si256((__m256i*)(dst + x),
               _mm256_permutevar8x32_epi32(colors, indices));
      }
   }
   else
   {
      const __m256i colors = _mm256_broadcastsi128_si256(
            _mm_loadu_si128((const __m128i*)palette));
      /* The first PNG byte occupies the low half of the x86 word. */
      const __m256i shifts = _mm256_setr_epi32(6,4,2,0,14,12,10,8);
      for (; width - x >= 8; x += 8, src += 2)
      {
         uint16_t packed;
         __m256i indices;
         memcpy(&packed, src, sizeof(packed));
         indices = _mm256_srlv_epi32(_mm256_set1_epi32(packed), shifts);
         _mm256_storeu_si256((__m256i*)(dst + x),
               _mm256_permutevar8x32_epi32(colors, indices));
      }
   }
   return x;
}

/* Keep all sixteen colors in two registers. The low three index bits
 * select a color in each half and bit three selects the half. */
__attribute__((target("avx2")))
static INLINE __m256i rpng_palette4_lookup(__m256i low, __m256i high, __m128i indices)
{
   __m256i v = _mm256_cvtepu8_epi32(indices);
   return _mm256_castps_si256(_mm256_blendv_ps(
         _mm256_castsi256_ps(_mm256_permutevar8x32_epi32(low, v)),
         _mm256_castsi256_ps(_mm256_permutevar8x32_epi32(high, v)),
         _mm256_castsi256_ps(_mm256_slli_epi32(v, 28))));
}

__attribute__((target("avx2")))
static unsigned rpng_palette4_avx2(uint32_t *dst, const uint8_t *src,
      unsigned width, const uint32_t *palette)
{
   const __m256i low = _mm256_loadu_si256((const __m256i*)palette);
   const __m256i high = _mm256_loadu_si256((const __m256i*)(palette + 8));
   unsigned x = 0;
   for (; width - x >= 16; x += 16, src += 8, dst += 16)
   {
      uint64_t block;
      __m128i bytes, indices;
      /* Repeating index pairs include solid fills. */
      memcpy(&block, src, sizeof(block));
      if (((block << 8) | (block >> 56)) == block)
      {
         __m128i pair = _mm_set_epi32(0, 0, (int)palette[src[0] & 15],
               (int)palette[src[0] >> 4]);
         __m256i colors = _mm256_broadcastq_epi64(pair);
         _mm256_storeu_si256((__m256i*)dst, colors);
         _mm256_storeu_si256((__m256i*)(dst + 8), colors);
         continue;
      }
      /* Only the low nibble matters, so the shifts need no mask. */
      bytes = _mm_loadl_epi64((const __m128i*)src);
      indices = _mm_unpacklo_epi8(_mm_srli_epi16(bytes, 4), bytes);
      _mm256_storeu_si256((__m256i*)dst, rpng_palette4_lookup(low, high, indices));
      _mm256_storeu_si256((__m256i*)(dst + 8),
            rpng_palette4_lookup(low, high, _mm_srli_si128(indices, 8)));
   }
   return x;
}
#endif

static void rpng_reverse_filter_copy_line_plt(uint32_t *data,
      const uint8_t *decoded, unsigned width,
      unsigned depth, const uint32_t *palette)
{
   switch (depth)
   {
      case 1:
         {
            int i;
            unsigned w = width / 8;
            for (i = 0; i < (int)w; i++, decoded++)
            {
               *data++ = palette[(*decoded >> 7) & 1];
               *data++ = palette[(*decoded >> 6) & 1];
               *data++ = palette[(*decoded >> 5) & 1];
               *data++ = palette[(*decoded >> 4) & 1];
               *data++ = palette[(*decoded >> 3) & 1];
               *data++ = palette[(*decoded >> 2) & 1];
               *data++ = palette[(*decoded >> 1) & 1];
               *data++ = palette[*decoded & 1];
            }

            /* Read the last packed byte before the output covers it. */
            if (width & 7)
            {
               uint8_t tail = *decoded;
               unsigned j;
               for (j = 0; j < (width & 7); j++)
                  data[j] = palette[(tail >> (7 - j)) & 1];
            }
         }
         break;

      case 2:
         {
            int i;
            unsigned w = width / 4;
            for (i = 0; i < (int)w; i++, decoded++)
            {
               *data++ = palette[(*decoded >> 6) & 3];
               *data++ = palette[(*decoded >> 4) & 3];
               *data++ = palette[(*decoded >> 2) & 3];
               *data++ = palette[*decoded & 3];
            }

            /* Read the last packed byte before the output covers it. */
            if (width & 3)
            {
               uint8_t tail = *decoded;
               unsigned j;
               for (j = 0; j < (width & 3); j++)
                  data[j] = palette[(tail >> (6 - 2 * j)) & 3];
            }
         }
         break;

      case 4:
         {
            /* Each byte holds two palette indices. Repeated bytes
             * represent a repeating pair, including solid runs. */
            while (width >= 16)
            {
               uint64_t indices;
               unsigned i;
               memcpy(&indices, decoded, sizeof(indices));
               if (((indices << 8) | (indices >> 56)) == indices)
               {
                  uint32_t first  = palette[decoded[0] >> 4];
                  uint32_t second = palette[decoded[0] & 15];
                  for (i = 0; i < 8; i++)
                  {
                     data[2 * i]     = first;
                     data[2 * i + 1] = second;
                  }
               }
               else
               {
                  for (i = 0; i < 8; i++)
                  {
                     data[2 * i]     = palette[decoded[i] >> 4];
                     data[2 * i + 1] = palette[decoded[i] & 15];
                  }
               }
               decoded += 8;
               data    += 16;
               width   -= 16;
            }
            for (; width >= 2; width -= 2, decoded++)
            {
               *data++ = palette[*decoded >> 4];
               *data++ = palette[*decoded & 15];
            }
            if (width & 1)
               *data = palette[*decoded >> 4];
         }
         break;

      case 8:
         {
            /* A block unchanged by rotating one byte is a single
             * colour. Expand it with one lookup, in either byte order. */
            while (width >= 8)
            {
               uint64_t indices;
               unsigned i;
               memcpy(&indices, decoded, sizeof(indices));
               if (((indices << 8) | (indices >> 56)) == indices)
               {
                  uint32_t color = palette[decoded[0]];
                  /* For long flat runs, emit 24 pixels and retain
                   * the last eight as the known prefix of the next
                   * block. The final store consumes that prefix. */
                  while (width >= 32)
                  {
                     uint64_t b, c, d;
                     memcpy(&b, decoded + 8, 8);
                     memcpy(&c, decoded + 16, 8);
                     memcpy(&d, decoded + 24, 8);
                     if (((b ^ indices) | (c ^ indices) | (d ^ indices)) != 0)
                        break;
                     for (i = 0; i < 24; i++)
                        data[i] = color;
                     decoded += 24;
                     data    += 24;
                     width   -= 24;
                  }
                  for (i = 0; i < 8; i++)
                     data[i] = color;
               }
               else
                  for (i = 0; i < 8; i++)
                     data[i] = palette[decoded[i]];
               decoded += 8;
               data    += 8;
               width   -= 8;
            }
            for (; width; width--)
               *data++ = palette[*decoded++];
         }
         break;
   }
}

/* Packed grayscale uses the same indices as indexed PNG. The fixed
 * ramps match the scalar expansion before color management and tRNS. */
static const uint32_t rpng_gray1[] = { 0xff000000, 0xffffffff };
static const uint32_t rpng_gray2[] = {
   0xff000000, 0xff555555, 0xffaaaaaa, 0xffffffff
};
static const uint32_t rpng_gray4[] = {
   0xff000000, 0xff111111, 0xff222222, 0xff333333,
   0xff444444, 0xff555555, 0xff666666, 0xff777777,
   0xff888888, 0xff999999, 0xffaaaaaa, 0xffbbbbbb,
   0xffcccccc, 0xffdddddd, 0xffeeeeee, 0xffffffff
};

#if defined(RPNG_AVX2)
static void rpng_expand_packed(uint32_t *dst, const uint8_t *src,
      unsigned width, unsigned depth, const uint32_t *palette)
{
   unsigned x = depth == 4
         ? rpng_palette4_avx2(dst, src, width, palette)
         : rpng_palette_small_avx2(dst, src, width, depth, palette);
   if (x < width)
      rpng_reverse_filter_copy_line_plt(dst + x, src + (x / 8) * depth,
            width - x, depth, palette);
}
#endif

static void rpng_pass_geom(const struct png_ihdr *ihdr,
      unsigned width, unsigned height,
      unsigned *bpp_out, unsigned *pitch_out, size_t *pass_size)
{
   /* Perform pitch and pass_size arithmetic in size_t.  Previously these
    * were done in unsigned int, which can silently wrap on 32-bit at a
    * width of ~67M for 16bpc RGBA (pitch = width*8) or, more plausibly,
    * at a pitch*height product exceeding ~4 GiB — reachable today with
    * a 30000x30000 16bpc-RGBA image that passes the IHDR output-size
    * cap (based on the RGBA-8 output buffer) but whose 16bpc intermediate
    * scanline buffer is ~6.7 GiB.  A wrapped pass_size underallocates the
    * inflate buffer and exposes a heap overflow during decode.
    *
    * The `(size_t)ihdr->width * ihdr->depth` leading term forces the
    * whole expression to size_t width.  Callers with `unsigned *pitch_out`
    * still receive a narrowed value — safe on 64-bit where size_t is 64
    * bits, since realistic pitches fit comfortably.  On 32-bit targets
    * pitch_out itself has no headroom beyond UINT32_MAX, but the caller
    * won't reach any allocation using pitch if the IHDR check further
    * down rejects such images for their overall size. */
   size_t   bpp   = 0;
   size_t   pitch = 0;

   switch (ihdr->color_type)
   {
      case PNG_IHDR_COLOR_GRAY:
         bpp   = ((size_t)ihdr->depth + 7) / 8;
         pitch = ((size_t)ihdr->width * ihdr->depth + 7) / 8;
         break;
      case PNG_IHDR_COLOR_RGB:
         bpp   = ((size_t)ihdr->depth * 3 + 7) / 8;
         pitch = ((size_t)ihdr->width * ihdr->depth * 3 + 7) / 8;
         break;
      case PNG_IHDR_COLOR_PLT:
         bpp   = ((size_t)ihdr->depth + 7) / 8;
         pitch = ((size_t)ihdr->width * ihdr->depth + 7) / 8;
         break;
      case PNG_IHDR_COLOR_GRAY_ALPHA:
         bpp   = ((size_t)ihdr->depth * 2 + 7) / 8;
         pitch = ((size_t)ihdr->width * ihdr->depth * 2 + 7) / 8;
         break;
      case PNG_IHDR_COLOR_RGBA:
         bpp   = ((size_t)ihdr->depth * 4 + 7) / 8;
         pitch = ((size_t)ihdr->width * ihdr->depth * 4 + 7) / 8;
         break;
      default:
         break;
   }

   if (pass_size)
      *pass_size = (pitch + 1) * (size_t)ihdr->height;
   if (bpp_out)
      *bpp_out   = (unsigned)bpp;
   if (pitch_out)
      *pitch_out = (unsigned)pitch;
}

static bool rpng_adam7_geometry(struct png_ihdr *sub,
      const struct png_ihdr *ihdr, unsigned index)
{
   const struct adam7_pass *pass = &rpng_passes[index];
   if (ihdr->width <= pass->x || ihdr->height <= pass->y)
      return false;
   *sub = *ihdr;
   sub->width  = 1 + (ihdr->width - pass->x - 1) / pass->stride_x;
   sub->height = 1 + (ihdr->height - pass->y - 1) / pass->stride_y;
   return true;
}

/* Exact size of an Adam7 stream: the seven passes are seven independent
 * sub-images, each with its own scanline rounded up to a whole byte and
 * its own filter byte per row, so the total is not the non-interlaced
 * size and cannot be approximated from it.
 *
 * It used to be approximated - the non-interlaced size doubled, "to be
 * sure".  That holds at 8 bits and up, where the per-pass rounding adds
 * a byte or two per row, but not below: a 16x1 1-bit image is 3 bytes
 * non-interlaced and 8 interlaced, because all four non-empty passes
 * round their 2-to-8 pixel scanlines up to one byte apiece.  The
 * undersized buffer failed the decode outright, so 1- and 2-bit
 * interlaced images at a range of sizes did not load at all. */
static size_t rpng_adam7_buf_size(const struct png_ihdr *ihdr)
{
   size_t total = 0;
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(rpng_passes); i++)
   {
      struct png_ihdr sub;
      size_t pass_size = 0;
      if (!rpng_adam7_geometry(&sub, ihdr, i))
         continue;
      rpng_pass_geom(&sub, sub.width, sub.height, NULL, NULL, &pass_size);
      total += pass_size;
   }
   return total;
}

/* Buffer pool (rpng_internal.h).  take hands out the slot's buffer when
 * it is at least size bytes and empties the slot, else NULL and the
 * caller allocates as it always did; give keeps a released buffer for
 * the next take, or frees it.  With no pool, give is free(). */
void *rpng_pool_take(struct rpng_pool *pool, int slot, size_t size)
{
   void *p;
   if (!pool || !pool->buf[slot] || pool->cap[slot] < size)
      return NULL;
   p               = pool->buf[slot];
   pool->buf[slot] = NULL;
   pool->cap[slot] = 0;
   return p;
}

void rpng_pool_give(struct rpng_pool *pool, int slot, void *p, size_t size)
{
   if (!p)
      return;
   if (!pool)
   {
      free(p);
      return;
   }
   if (pool->buf[slot])
   {
      if (pool->cap[slot] >= size)
      {
         free(p);
         return;
      }
      free(pool->buf[slot]);
   }
   pool->buf[slot] = p;
   pool->cap[slot] = size;
}

/* Recycle cleared decoders and resettable streams. Never attach the
 * stack pool to a decoder, which may outlive the worker. Explicit APNG
 * pools take priority and pixel buffers retain their normal ownership. */
#ifdef RPNG_WORKER_POOL
#ifdef _MSC_VER
static __declspec(thread) struct rpng_worker *rpng_worker_pool;
#else
static __thread struct rpng_worker *rpng_worker_pool;
#endif

struct rpng_worker *rpng_swap_worker_pool(struct rpng_worker *pool)
{
   struct rpng_worker *prev = rpng_worker_pool;
   rpng_worker_pool = pool;
   return prev;
}
#endif

/* The inflate stream: kept only where its backend can reset it, and
 * reset as it is taken, so a decode starts from exactly what
 * stream_new would have given it. */
static void *rpng_pool_take_stream(rpng_t *rpng, struct rpng_pool *pool,
      const struct trans_stream_backend *backend)
{
   void *st;
   if (rpng->owned_stream)
   {
      backend->reset(rpng->owned_stream);
      return rpng->owned_stream;
   }
#ifdef RPNG_WORKER_POOL
   if (!pool && rpng_worker_pool)
      pool = &rpng_worker_pool->pool;
#endif
   if (   !pool || !pool->stream || pool->stream_backend != backend
       || !backend->reset)
      return NULL;
   st           = pool->stream;
   pool->stream = NULL;
   backend->reset(st);
   return st;
}

static void rpng_pool_give_stream(rpng_t *rpng, struct rpng_pool *pool,
      const struct trans_stream_backend *backend, void *st)
{
   if (!st || st == rpng->owned_stream)
      return;
#ifdef RPNG_WORKER_POOL
   if (!pool && rpng_worker_pool)
      pool = &rpng_worker_pool->pool;
#endif
   if (!pool || !backend->reset)
   {
      backend->stream_free(st);
      return;
   }
   if (pool->stream)
      pool->stream_backend->stream_free(pool->stream);
   pool->stream         = st;
   pool->stream_backend = backend;
}

static void rpng_release_decoder(rpng_t *rpng)
{
   if (rpng && rpng->owned_stream)
      trans_stream_get_zlib_inflate_backend()->stream_free(rpng->owned_stream);
   else
      free(rpng);
}

void rpng_pool_recycle_output(struct rpng_pool *pool, void *pixels)
{
   if (!pool || !pool->output_bytes)
      free(pixels);
   else
   {
      rpng_pool_give(pool, RPNG_POOL_OUT, pixels, pool->output_bytes);
      pool->output_bytes = 0;
   }
}

void rpng_pool_release(struct rpng_pool *pool)
{
   int i;
   if (!pool)
      return;
   rpng_release_decoder(pool->idle);
   pool->idle = NULL;
   pool->output_bytes = 0;
   if (pool->stream)
      pool->stream_backend->stream_free(pool->stream);
   pool->stream         = NULL;
   pool->stream_backend = NULL;
   for (i = 0; i < RPNG_POOL_SLOTS; i++)
   {
      free(pool->buf[i]);
      pool->buf[i] = NULL;
      pool->cap[i] = 0;
   }
}

void rpng_set_pool(rpng_t *rpng, struct rpng_pool *pool)
{
   if (rpng)
      rpng->pool = pool;
}

static void rpng_reverse_filter_deinit(struct rpng_process *pngp)
{
   if (!pngp)
      return;
   pngp->prev_line  = NULL;

   pngp->flags           &= ~RPNG_PROCESS_FLAG_PASS_INITIALIZED;
   pngp->h                = 0;
}

static int rpng_reverse_filter_init(const struct png_ihdr *ihdr,
      struct rpng_process *pngp)
{
   rpng_pass_geom(ihdr, ihdr->width, ihdr->height, &pngp->bpp,
         &pngp->pitch, &pngp->pass_size);
   if (pngp->total_out < pngp->pass_size
         && (pngp->flags & RPNG_PROCESS_FLAG_INFLATE_INITIALIZED))
      return -1;

   pngp->restore_buf_size      = 0;
   pngp->held                  = 0;
   pngp->h                    = 0;
   pngp->flags               |= RPNG_PROCESS_FLAG_PASS_INITIALIZED;

   return 0;
}

/* ---------------------------------------------------------------------------*/

/* Resolve the entire packed grayscale range once per decode. Borrow
 * the fixed ramp when possible, otherwise use the decoder's unused
 * palette storage. A matching key keeps its original RGB with alpha
 * cleared, just as when tRNS is applied after row color conversion. */
static void rpng_prepare_gray_palette(rpng_t *rpng, struct rpng_process *pngp)
{
   unsigned depth = rpng->ihdr.depth;
   unsigned count = 1u << depth;
   const uint32_t *ramp = depth == 1 ? rpng_gray1
         : depth == 2 ? rpng_gray2 : rpng_gray4;
   bool keyed = (rpng->flags & RPNG_FLAG_TRNS_KEY) && rpng->trns_key[0] < count;

   pngp->palette = ramp;
   if (!pngp->cms && !keyed)
      return;
   memcpy(rpng->palette, ramp, count * sizeof(*ramp));
   if (pngp->cms)
   {
      image_cms_row(pngp->cms, rpng->palette, count, pngp->supports_rgba);
      pngp->cms = NULL;
   }
   if (keyed)
   {
      unsigned key = rpng->trns_key[0];
      rpng->palette[key] = ramp[key] & 0x00ffffffu;
   }
   pngp->palette = rpng->palette;
}

/* Resolve the tRNS colour key once per decode.  A key sample outside
 * the image's depth can never match (libpng likewise leaves such a key
 * unmatched), so the key is dropped and rows take no extra pass.
 * Otherwise the word a matching pixel decodes to is built here, in the
 * layout the row conversions emit, with its alpha cleared: the pass
 * then only stores it, and never reads the output back - which may be
 * caller memory (rpng_set_output, an APNG sink slot). */
static void rpng_trns_key_resolve(struct rpng_process *pngp,
      const struct png_ihdr *ihdr, const uint16_t *key)
{
   unsigned depth = ihdr->depth;
   unsigned maxv  = (depth == 16) ? 0xffffu : ((1u << depth) - 1);
   uint32_t r, g, b;

   if (ihdr->color_type == PNG_IHDR_COLOR_GRAY)
   {
      if (key[0] > maxv)
         return;
      g = key[0];
      if (depth == 16)
         g >>= 8;
      pngp->trns_px = g * 0x010101u;
   }
   else
   {
      if (key[0] > maxv || key[1] > maxv || key[2] > maxv)
         return;
      r = key[0];
      g = key[1];
      b = key[2];
      pngp->trns_rgb8 = r | (g << 8) | (b << 16);
      /* XRGB2101010: the samples scaled 16->10 bit, alpha bits clear */
      if (depth == 16 && pngp->want_10bit)
         pngp->trns_px = ((r >> 6) << 20) | ((g >> 6) << 10) | (b >> 6);
      else
      {
         if (depth == 16)
         {
            r >>= 8;
            g >>= 8;
            b >>= 8;
         }
         pngp->trns_px = pngp->supports_rgba
            ? ((b << 16) | (g << 8) | r)
            : ((r << 16) | (g << 8) | b);
      }
   }

   memcpy(pngp->trns_key, key, sizeof(pngp->trns_key));
   pngp->flags |= RPNG_PROCESS_FLAG_TRNS_KEY;
}

/* Compare the original samples before reducing gray16 to display bytes.
 * The key is in PNG byte order in the SIMD lanes. */
static void rpng_gray_key_row(uint32_t *dst, const uint8_t *src,
      unsigned width, unsigned depth, unsigned key, size_t step)
{
   unsigned i = 0;
#if defined(RPNG_SIMD_SSE2)
   __m128i match = _mm_set1_epi16((short)(depth == 8 ? key
         : ((key >> 8) | ((key & 255) << 8))));
   for (; width - i >= 8; i += 8)
   {
      __m128i v, gray, ga;
      if (depth == 8)
         v = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)(src + i)),
               _mm_setzero_si128());
      else
         v = _mm_loadu_si128((const __m128i*)(src + (size_t)i * 2));
      gray = _mm_and_si128(v, _mm_set1_epi16(255));
      ga = _mm_or_si128(gray, _mm_andnot_si128(_mm_cmpeq_epi16(v, match),
            _mm_set1_epi16(-256)));
      gray = _mm_or_si128(gray, _mm_slli_epi16(gray, 8));
      rpng_store_four(dst + i * step, step, _mm_unpacklo_epi16(gray, ga));
      rpng_store_four(dst + (i + 4) * step, step, _mm_unpackhi_epi16(gray, ga));
   }
#endif
   for (; i < width; i++)
   {
      unsigned sample = depth == 8 ? src[i] : rpng_word_be(src + (size_t)i * 2);
      unsigned gray = depth == 8 ? sample : sample >> 8;
      dst[i * step] = gray * 0x010101u | (sample == key ? 0u : 0xff000000u);
   }
}

#if defined(RPNG_SSSE3)
static RPNG_SSSE3_TARGET unsigned rpng_rgb8_key_ssse3(uint32_t *dst,
      const uint8_t *src, unsigned width, bool rgba, uint32_t key, size_t step)
{
   const __m128i mask = rpng_rgb8_mask(rgba);
   const __m128i match = _mm_set1_epi32((int)key);
   const __m128i alpha = _mm_set1_epi32((int)0xff000000);
   unsigned i = 0;
   /* Four pixels consume twelve bytes of the sixteen-byte load. */
   for (; width - i >= 6; i += 4, src += 12)
   {
      __m128i rgb = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)src), mask);
      __m128i a = _mm_andnot_si128(_mm_cmpeq_epi32(rgb, match), alpha);
      rpng_store_four(dst + i * step, step, _mm_or_si128(rgb, a));
   }
   return i;
}
#endif

/* Store the key colour, alpha 0, over every pixel of the converted row
 * whose samples, compared at the image's own depth, match the tRNS
 * colour key.  One loop per layout: no per-pixel depth dispatch. */
static void rpng_apply_trns_key(uint32_t *data,
      const struct png_ihdr *ihdr,
      const struct rpng_process *pngp, const uint8_t *decoded)
{
   unsigned i;
   unsigned width = ihdr->width;
   uint32_t px    = pngp->trns_px;

   if (ihdr->color_type == PNG_IHDR_COLOR_GRAY)
   {
      unsigned key = pngp->trns_key[0];
      switch (ihdr->depth)
      {
         case 16:
         {
            uint8_t hi = (uint8_t)(key >> 8);
            uint8_t lo = (uint8_t)key;
            for (i = 0; i < width; i++, decoded += 2)
               if (decoded[0] == hi && decoded[1] == lo)
                  data[i] = px;
            break;
         }
         case 8:
            for (i = 0; i < width; i++)
               if (decoded[i] == key)
                  data[i] = px;
            break;
      }
   }
   else if (ihdr->depth == 8)
   {
      uint32_t key = pngp->trns_rgb8;
      for (i = 0; i < width; i++, decoded += 3)
         if ((decoded[0] | ((uint32_t)decoded[1] << 8)
                  | ((uint32_t)decoded[2] << 16)) == key)
            data[i] = px;
   }
   else
   {
      unsigned r = pngp->trns_key[0];
      unsigned g = pngp->trns_key[1];
      unsigned b = pngp->trns_key[2];
      for (i = 0; i < width; i++, decoded += 6)
         if (     rpng_word_be(decoded)     == r
               && rpng_word_be(decoded + 2) == g
               && rpng_word_be(decoded + 4) == b)
            data[i] = px;
   }
}

/* The same full-precision key comparison serves both a contiguous
 * row and Adam7's strided destinations. */
static void rpng_key_row(uint32_t *data, const struct png_ihdr *ihdr,
      struct rpng_process *pngp, const uint8_t *decoded, size_t step)
{
   if (ihdr->color_type == PNG_IHDR_COLOR_GRAY)
   {
      rpng_gray_key_row(data, decoded, ihdr->width, ihdr->depth,
            pngp->trns_key[0], step);
      return;
   }
   if (ihdr->depth == 8)
   {
      unsigned i = 0;
#if defined(RPNG_SSSE3)
      if (pngp->ssse3)
         i = rpng_rgb8_key_ssse3(data, decoded, ihdr->width,
               pngp->supports_rgba, pngp->trns_px, step);
#endif
      decoded += (size_t)i * 3;
      for (; i < ihdr->width; i++, decoded += 3)
      {
         uint32_t rgb = pngp->supports_rgba
               ? decoded[0] | (decoded[1] << 8) | (decoded[2] << 16)
               : decoded[2] | (decoded[1] << 8) | (decoded[0] << 16);
         data[i * step] = rgb | (rgb == pngp->trns_px ? 0u : 0xff000000u);
      }
      return;
   }
   else
   {
      unsigned i = 0;
      const uint16_t *key = pngp->trns_key;
#if defined(RPNG_SSSE3)
      if (pngp->ssse3)
         i = rpng_rgb16_key_ssse3(data, decoded, ihdr->width, pngp, step);
#endif
      decoded += (size_t)i * 6;
      for (; i < ihdr->width; i++, decoded += 6)
      {
         uint32_t r = rpng_word_be(decoded);
         uint32_t g = rpng_word_be(decoded + 2);
         uint32_t b = rpng_word_be(decoded + 4);
         if (r == key[0] && g == key[1] && b == key[2])
            data[i * step] = pngp->trns_px;
         else if (pngp->want_10bit)
            data[i * step] = 0xc0000000u | ((r >> 6) << 20) | ((g >> 6) << 10) | (b >> 6);
         else
            data[i * step] = 0xff000000u | (g & 0xff00u) | (pngp->supports_rgba
                  ? ((b >> 8) << 16) | (r >> 8) : ((r >> 8) << 16) | (b >> 8));
      }
      return;
   }
}

static INLINE void rpng_expand_indices(uint32_t *dst, const uint8_t *src,
      unsigned width, unsigned depth, const struct rpng_process *p)
{
#if defined(RPNG_AVX2)
   if (p->avx2 && depth <= 4 && width >= 32)
   {
      rpng_expand_packed(dst, src, width, depth, p->palette);
      return;
   }
#endif
   rpng_reverse_filter_copy_line_plt(dst, src, width, depth, p->palette);
}

/* Pixel-format conversion of one unfiltered scanline into the 32-bit
 * output row, factored out of the per-line path so the wavefront pair
 * path below can convert two rows from two buffers. */
static void rpng_reverse_filter_convert_line(uint32_t *data,
      const struct png_ihdr *ihdr,
      struct rpng_process *pngp, const uint8_t *decoded)
{
   /* With color management the original key RGB must be restored
    * after the transform. Otherwise set alpha during expansion. */
   if ((pngp->flags & RPNG_PROCESS_FLAG_TRNS_KEY) && !pngp->cms)
   {
      rpng_key_row(data, ihdr, pngp, decoded, 1);
      return;
   }
   switch (ihdr->color_type)
   {
      case PNG_IHDR_COLOR_GRAY:
         if (ihdr->depth >= 8)
         {
            rpng_reverse_filter_copy_line_bw(data, decoded, ihdr->width,
                  ihdr->depth);
            break;
         }
         /* Fall through: packed gray uses a precomputed palette. */
      case PNG_IHDR_COLOR_PLT:
         rpng_expand_indices(data, decoded, ihdr->width, ihdr->depth, pngp);
         break;
      case PNG_IHDR_COLOR_RGB:
#if defined(RPNG_SSSE3)
         if (pngp->ssse3 && ihdr->depth == 16 && ihdr->width >= 4)
         {
            if (pngp->want_10bit)
               rpng_copy_line_rgb10_ssse3(data, decoded, ihdr->width);
            else
               rpng_copy_line_rgb16_ssse3(data, decoded, ihdr->width,
                     pngp->supports_rgba);
            break;
         }
         if (pngp->ssse3 && ihdr->depth == 8)
         {
            rpng_copy_line_rgb_ssse3(data, decoded, ihdr->width,
                  pngp->supports_rgba);
            break;
         }
#endif
         rpng_reverse_filter_copy_line_rgb(data, decoded, ihdr->width,
               ihdr->depth, pngp->supports_rgba, pngp->want_10bit);
         break;
      case PNG_IHDR_COLOR_GRAY_ALPHA:
#if defined(RPNG_SSSE3)
         if (pngp->ssse3 && ihdr->width >= (ihdr->depth == 8 ? 8u : 4u))
         {
            rpng_copy_line_gray_alpha_ssse3(data, decoded, ihdr->width, ihdr->depth);
            break;
         }
#endif
         rpng_reverse_filter_copy_line_gray_alpha(
               data, decoded, ihdr->width, ihdr->depth);
         break;
      case PNG_IHDR_COLOR_RGBA:
#if !defined(MSB_FIRST)
         /* Where the line is the RGBA words byte for byte, converted
          * as it is copied rather than copied then converted */
         if (pngp->cms && ihdr->depth == 8 && pngp->supports_rgba)
         {
            image_cms_row_rgba8(pngp->cms, data, decoded, ihdr->width);
            return;
         }
#endif
#if defined(RPNG_SSSE3)
         if (pngp->ssse3 && ihdr->depth == 16 && ihdr->width >= 2)
         {
            rpng_copy_line_rgba16_ssse3(data, decoded, ihdr->width,
                  pngp->supports_rgba);
            break;
         }
         if (pngp->ssse3 && ihdr->depth == 8 && !pngp->supports_rgba)
         {
            rpng_copy_line_rgba_argb_ssse3(data, decoded, ihdr->width);
            break;
         }
#endif
         rpng_reverse_filter_copy_line_rgba(
               data, decoded, ihdr->width, ihdr->depth,
               pngp->supports_rgba);
         break;
   }

   /* To sRGB in place, the line still in cache; a palette was done
    * once at the start and has no transform here */
   if (pngp->cms)
   {
      if (     pngp->want_10bit && ihdr->depth == 16
            && ihdr->color_type == PNG_IHDR_COLOR_RGB)
         image_cms_row_2101010(pngp->cms, data, ihdr->width);
      else
         image_cms_row(pngp->cms, data, ihdr->width, pngp->supports_rgba);
   }

   if (pngp->flags & RPNG_PROCESS_FLAG_TRNS_KEY)
      rpng_apply_trns_key(data, ihdr, pngp, decoded);
}

#if defined(RPNG_SSSE3)
/* Shuffle full groups directly into their output slots. An RGB8
 * load needs six pixels left even though it produces just four. */
static RPNG_SSSE3_TARGET unsigned rpng_scatter_color_ssse3(uint32_t *dst,
      const uint8_t *src, unsigned n, size_t step, unsigned bpp,
      bool rgba, bool ten, unsigned type)
{
   unsigned x = 0;
   if (bpp == 6)
   {
      for (; n - x >= 4; x += 4, src += 24)
      {
         __m128i lo = _mm_loadu_si128((const __m128i*)src);
         __m128i hi = _mm_loadu_si128((const __m128i*)(src + 8));
         __m128i pixels;
         if (ten)
         {
            __m128i bg, red;
            rpng_rgb16_channels(lo, hi, &bg, &red);
            pixels = _mm_or_si128(_mm_set1_epi32((int)0xc0000000u),
                  rpng_pack_rgb10(bg, red));
         }
         else
            pixels = rpng_rgb16_pixels(lo, hi, rgba);
         rpng_store_four(dst + x * step, step, pixels);
      }
   }
   else if (bpp == 8)
   {
      const __m128i mask = rpng_rgba16_mask(rgba);
      for (; n - x >= 2; x += 2, src += 16)
      {
         __m128i v = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)src), mask);
         dst[x * step] = (uint32_t)_mm_cvtsi128_si32(v);
         dst[(x + 1) * step] = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(v, 4));
      }
   }
   else
   {
      __m128i mask;
      __m128i alpha = _mm_setzero_si128();
      unsigned limit = 4;
      if (type == PNG_IHDR_COLOR_GRAY)
      {
         mask = bpp == 1
              ? _mm_setr_epi8(0,0,0,-1, 1,1,1,-1, 2,2,2,-1, 3,3,3,-1)
              : _mm_setr_epi8(0,0,0,-1, 2,2,2,-1, 4,4,4,-1, 6,6,6,-1);
         alpha = _mm_set1_epi32((int)0xff000000);
      }
      else if (type == PNG_IHDR_COLOR_GRAY_ALPHA)
         mask = bpp == 2
              ? _mm_setr_epi8(0,0,0,1, 2,2,2,3, 4,4,4,5, 6,6,6,7)
              : _mm_setr_epi8(0,0,0,2, 4,4,4,6, 8,8,8,10, 12,12,12,14);
      else if (bpp == 3)
      {
         mask = rpng_rgb8_mask(rgba);
         alpha = _mm_set1_epi32((int)0xff000000);
         limit = 6;
      }
      else
         mask = _mm_setr_epi8(2,1,0,3, 6,5,4,7, 10,9,8,11, 14,13,12,15);
      for (; n - x >= limit; x += 4, src += 4 * bpp)
      {
         __m128i data = bpp == 1 ? rpng_load4_u8(src)
                      : bpp == 2 ? _mm_loadl_epi64((const __m128i*)src)
                      : _mm_loadu_si128((const __m128i*)src);
         __m128i v = _mm_shuffle_epi8(data, mask);
         rpng_store_four(dst + x * step, step, _mm_or_si128(v, alpha));
      }
   }
   return x;
}
#endif

static void rpng_scatter_color(uint32_t *dst, const uint8_t *src,
      unsigned n, size_t step, const struct rpng_process *p, unsigned type)
{
   unsigned x = 0;
   unsigned bpp = p->bpp;
   unsigned d = bpp > 4 ? 2 : 1;
   unsigned low = p->supports_rgba ? 0 : 2 * d;
   unsigned high = 2 * d - low;
   bool ten = bpp == 6 && p->want_10bit;
#if defined(RPNG_SSSE3)
   if (p->ssse3)
      x = rpng_scatter_color_ssse3(dst, src, n, step, bpp, p->supports_rgba, ten, type);
#endif
   src += (size_t)x * bpp;
   if (type == PNG_IHDR_COLOR_GRAY)
   {
      for (; x < n; x++, src += bpp)
         dst[x * step] = 0xff000000u | (*src * 0x010101u);
   }
   else if (type == PNG_IHDR_COLOR_GRAY_ALPHA)
   {
      for (; x < n; x++, src += bpp)
         dst[x * step] = src[0] * 0x010101u | ((uint32_t)src[bpp / 2] << 24);
   }
   else if (ten)
   {
      for (; x < n; x++, src += 6)
         dst[x * step] = 0xc0000000u | ((uint32_t)(rpng_word_be(src) >> 6) << 20)
               | ((rpng_word_be(src + 2) >> 6) << 10) | (rpng_word_be(src + 4) >> 6);
   }
   else
      for (; x < n; x++, src += bpp)
      {
         uint32_t alpha = bpp == 4 * d ? src[3 * d] : 255;
         dst[x * step] = src[low] | (src[d] << 8) | (src[high] << 16) | (alpha << 24);
      }
}

/* Insert a zero sample between successive packed samples. */
static INLINE unsigned rpng_spread_samples(unsigned v, unsigned depth)
{
   v = (v | (v << 4)) & 0x0f0f;
   if (depth < 4)
      v = (v | (v << 2)) & 0x3333;
   if (depth == 1)
      v = (v | (v << 1)) & 0x5555;
   return v;
}

/* Expand four bytes in parallel, retaining the source byte order.
 * Each 16-bit lane then holds two interleaved output bytes. */
static INLINE uint64_t rpng_spread_four(uint32_t samples, unsigned depth)
{
   uint64_t v = samples;
   v = (v | (v << 16)) & UINT64_C(0x0000ffff0000ffff);
   v = (v | (v << 8))  & UINT64_C(0x00ff00ff00ff00ff);
   v = (v | (v << 4))  & UINT64_C(0x0f0f0f0f0f0f0f0f);
   if (depth < 4)
      v = (v | (v << 2)) & UINT64_C(0x3333333333333333);
   if (depth == 1)
      v = (v | (v << 1)) & UINT64_C(0x5555555555555555);
   return v;
}

/* Each pass either starts a row or supplies the odd samples between
 * those already present. Merge backwards so the packed prefix can
 * grow in place. The previous pass may have one extra sample. */
static void rpng_merge_samples(uint8_t *dst, const uint8_t *src,
      unsigned depth, size_t count)
{
   size_t bytes = ((count / 2) * depth + 7) / 8;
   size_t total = (count * depth + 7) / 8;
   if (total > bytes * 2)
      dst[bytes * 2] = dst[bytes] & (0xffu << (8 - depth));
   else if (total < bytes * 2)
   {
      unsigned pair;
      bytes--;
      pair = (rpng_spread_samples(dst[bytes], depth) << depth)
           | rpng_spread_samples(src[bytes], depth);
      dst[bytes * 2] = (uint8_t)(pair >> 8);
   }
   while (bytes >= 4)
   {
      uint32_t even, odd;
      uint64_t pairs;
      bytes -= 4;
      memcpy(&even, dst + bytes, sizeof(even));
      memcpy(&odd, src + bytes, sizeof(odd));
      pairs = (rpng_spread_four(even, depth) << depth)
            | rpng_spread_four(odd, depth);
#ifndef MSB_FIRST
      pairs = ((pairs >> 8) & UINT64_C(0x00ff00ff00ff00ff))
            | ((pairs << 8) & UINT64_C(0xff00ff00ff00ff00));
#endif
      memcpy(dst + bytes * 2, &pairs, sizeof(pairs));
   }
   while (bytes)
   {
      unsigned pair;
      bytes--;
      pair = (rpng_spread_samples(dst[bytes], depth) << depth)
           | rpng_spread_samples(src[bytes], depth);
      dst[bytes * 2] = (uint8_t)(pair >> 8);
      dst[bytes * 2 + 1] = (uint8_t)pair;
   }
}

/* Adam7 passes 1-6 write only even rows. Keep packed samples at the
 * tail of their destination so forward expansion can reuse the row. */
static void rpng_adam7_scatter(const struct png_ihdr *ihdr,
      struct rpng_process *pngp, const uint8_t *decoded)
{
   const struct adam7_pass *ps = &rpng_passes[pngp->pass_pos];
   size_t   w  = pngp->image_stride;
   size_t   y  = ps->y + (size_t)pngp->pass_line++ * ps->stride_y;
   unsigned n  = ihdr->width;
   unsigned x;
   if (pngp->half)
      y /= 2;
   if (ihdr->depth < 8)
   {
      size_t width = pngp->image_width;
      size_t pitch = (width * ihdr->depth + 7) / 8;
      uint32_t *pixels = pngp->half ? NULL : pngp->out_cursor + y * w;
      uint8_t *row = pixels ? (uint8_t*)(pixels + width) - pitch
                            : (uint8_t*)pngp->half + y * pitch;
      if (!ps->x)
         memcpy(row, decoded, pngp->pitch);
      else
         rpng_merge_samples(row, decoded, ihdr->depth,
               (width + ps->x - 1) / ps->x);
      if (pixels && (width == 1 || ps->x == 1))
         rpng_expand_indices(pixels, row, pngp->image_width, ihdr->depth, pngp);
      return;
   }
   if (pngp->half_pitch)
   {
      unsigned b    = pngp->bpp;
      size_t   step = (size_t)ps->stride_x * b;
      uint8_t *out  = (uint8_t*)pngp->half + (y * w + ps->x) * b;
      switch (b)
      {
         case 1:
            for (x = 0; x < n; x++)
               out[x * step] = decoded[x];
            break;
         case 2:
            for (x = 0; x < n; x++, decoded += 2)
               memcpy(out + x * step, decoded, 2);
            break;
         default:
            for (x = 0; x < n; x++, decoded += 3)
               memcpy(out + x * step, decoded, 3);
            break;
      }
   }
   else
   {
      uint32_t *out = pngp->out_cursor + y * w + ps->x;
      size_t step = ps->stride_x;
#ifndef MSB_FIRST
      if (ihdr->color_type == PNG_IHDR_COLOR_RGBA && ihdr->depth == 8
            && pngp->supports_rgba)
      {
         /* Scatter four independent pixels per iteration. The filter
          * byte can leave the source unaligned. */
         for (x = 0; n - x >= 4; x += 4)
         {
            const uint8_t *src = decoded + (size_t)x * 4;
            uint32_t *dst = out + x * step;
            memcpy(dst,            src,      4);
            memcpy(dst + step,     src + 4,  4);
            memcpy(dst + 2 * step, src + 8,  4);
            memcpy(dst + 3 * step, src + 12, 4);
         }
         for (; x < n; x++)
            memcpy(out + x * step, decoded + (size_t)x * 4, 4);
      }
      else
#endif
      if (ihdr->color_type == PNG_IHDR_COLOR_PLT)
      {
         for (x = 0; x < n; x++)
            out[x * step] = pngp->palette[decoded[x]];
      }
      else if (pngp->flags & RPNG_PROCESS_FLAG_TRNS_KEY)
         rpng_key_row(out, ihdr, pngp, decoded, step);
      else
         rpng_scatter_color(out, decoded, n, step, pngp, ihdr->color_type);

      /* Pass six completes every even row. At width one, the pass
       * starting the row also finishes it. Transform in place once,
       * preserving transparent keys identified at source precision. */
      if (pngp->cms && (ps->x == 1 || pngp->image_width == 1))
      {
         uint32_t *row = pngp->out_cursor + y * w;
         bool ten = pngp->want_10bit && ihdr->depth == 16
                 && ihdr->color_type == PNG_IHDR_COLOR_RGB;
         if (ten)
            image_cms_row_2101010(pngp->cms, row, pngp->image_width);
         else
            image_cms_row(pngp->cms, row, pngp->image_width, pngp->supports_rgba);
         if (pngp->flags & RPNG_PROCESS_FLAG_TRNS_KEY)
         {
            uint32_t alpha = ten ? 0xc0000000u : 0xff000000u;
            for (x = 0; x < pngp->image_width; x++)
               if (!(row[x] & alpha))
                  row[x] = pngp->trns_px;
         }
      }
   }
}

static INLINE void rpng_reverse_filter_convert(uint32_t *data,
      const struct png_ihdr *ihdr,
      struct rpng_process *pngp, const uint8_t *decoded)
{
   if (ihdr->interlace && pngp->pass_pos + 1 < ARRAY_SIZE(rpng_passes))
      rpng_adam7_scatter(ihdr, pngp, decoded);
   else
      rpng_reverse_filter_convert_line(data, ihdr, pngp, decoded);
}

/* Whether rows unfilter straight into the output: 8-bit RGBA wanted as
 * R,G,B,A bytes on a little-endian host, where the conversion is the
 * identity (rpng_reverse_filter_copy_line_rgba's memcpy).  Every
 * kernel reads raw and writes the line it is given, so the output row
 * is that line and the row above it the prev, and the copy out of the
 * inflate ring is gone.  Scattered passes keep the ring path. */
static INLINE int rpng_unfilter_direct(const struct png_ihdr *ihdr,
      const struct rpng_process *pngp)
{
#if !defined(MSB_FIRST)
   return    ihdr->color_type == PNG_IHDR_COLOR_RGBA
          && ihdr->depth      == 8
          && !ihdr->interlace
          && pngp->supports_rgba
          && !pngp->cms;
#else
   (void)ihdr;
   (void)pngp;
   return 0;
#endif
}

static int rpng_reverse_filter_copy_line(uint32_t *data,
      const struct png_ihdr *ihdr,
      struct rpng_process *pngp, unsigned filter)
{
   uint8_t       *dec    = pngp->inflate_buf;
   const uint8_t *raw    = pngp->inflate_buf;
   int            direct = rpng_unfilter_direct(ihdr, pngp);
#if !defined(RPNG_SIMD_SSE2) && !defined(RPNG_SIMD_NEON)
   unsigned i;
#endif
#ifdef RPNG_SSSE3
   if ((filter == PNG_FILTER_SUB || filter == PNG_FILTER_UP)
         && pngp->ssse3 && ihdr->color_type == PNG_IHDR_COLOR_GRAY_ALPHA
         && ihdr->width >= 8 && !ihdr->interlace && !pngp->cms
         /* The final gray-alpha8 output row can cover its Up predictor
          * when the inflate ring shares the output allocation. */
         && !(filter == PNG_FILTER_UP && ihdr->depth == 8
            && pngp->h + 1 == ihdr->height)
         && !(pngp->flags & RPNG_PROCESS_FLAG_TRNS_KEY))
   {
      rpng_filter_gray_alpha_ssse3(data, dec,
            filter == PNG_FILTER_UP ? pngp->prev_line : NULL, ihdr->width, ihdr->depth);
      pngp->prev_line = dec;
      return IMAGE_PROCESS_NEXT;
   }
   if ((filter == PNG_FILTER_SUB || filter == PNG_FILTER_UP)
         && pngp->ssse3 && ihdr->color_type == PNG_IHDR_COLOR_RGB
         && !ihdr->interlace && ((ihdr->depth == 8 && ihdr->width >= 16)
            || (ihdr->depth == 16 && ihdr->width >= 8))
         && !pngp->want_10bit && !pngp->cms
         && !(pngp->flags & RPNG_PROCESS_FLAG_TRNS_KEY))
   {
      if (filter == PNG_FILTER_SUB)
         rpng_sub_rgb(dec, pngp->pitch, pngp->bpp, data, pngp->supports_rgba);
      else if (ihdr->depth == 8)
         rpng_filter_up_rgb8_ssse3(data, dec, pngp->prev_line,
               ihdr->width, pngp->supports_rgba);
      else
         rpng_filter_up_rgb16_ssse3(data, dec, pngp->prev_line,
               ihdr->width, pngp->supports_rgba);
      pngp->prev_line = dec;
      return IMAGE_PROCESS_NEXT;
   }
#endif
#if defined(RPNG_AVX2) && defined(RPNG_SSSE3)
   if ((filter == PNG_FILTER_SUB || filter == PNG_FILTER_UP)
         && pngp->avx2 && ihdr->color_type == PNG_IHDR_COLOR_GRAY
         && ihdr->depth >= 8 && ihdr->width >= 16 && !ihdr->interlace
         /* Expanding the last row can overwrite its Up predictor. */
         && !(filter == PNG_FILTER_UP && !pngp->inflate_alloc
            && pngp->h + 1 == ihdr->height)
         && !pngp->cms && !(pngp->flags & RPNG_PROCESS_FLAG_TRNS_KEY))
   {
      rpng_gray_avx2(data, dec, filter == PNG_FILTER_UP ? pngp->prev_line : NULL,
            ihdr->width, ihdr->depth);
      pngp->prev_line = dec;
      return IMAGE_PROCESS_NEXT;
   }
#endif
   if (direct)
      dec = (uint8_t*)data;
   switch (filter)
   {
      case PNG_FILTER_NONE:
         if (dec != raw)
            memcpy(dec, raw, pngp->pitch);
         break;
      case PNG_FILTER_SUB:
#if defined(RPNG_SIMD_NEON) && defined(__aarch64__) && !defined(MSB_FIRST)
         if (!pngp->supports_rgba && !pngp->cms && !ihdr->interlace
               && ihdr->color_type == PNG_IHDR_COLOR_RGBA
               && ihdr->depth == 8 && ihdr->width >= 16)
         {
            rpng_filter_sub_prefix4(dec, data, raw, pngp->pitch);
            pngp->prev_line = dec;
            return IMAGE_PROCESS_NEXT;
         }
#endif
#ifdef RPNG_SSSE3
         if (pngp->ssse3 && !pngp->supports_rgba && !pngp->cms
               && !ihdr->interlace && ihdr->color_type == PNG_IHDR_COLOR_RGBA
               && ihdr->depth == 8 && ihdr->width >= 16)
         {
            rpng_sub_rgba_argb_ssse3(data, dec, ihdr->width);
            pngp->prev_line = dec;
            return IMAGE_PROCESS_NEXT;
         }
         if (pngp->ssse3 && (pngp->bpp == 3 || pngp->bpp == 6))
         {
            rpng_sub_rgb(dec, pngp->pitch, pngp->bpp, NULL, false);
            break;
         }
#endif
#if defined(RPNG_SIMD_SSE2) || defined(RPNG_SIMD_NEON)
         rpng_filter_sub_simd(dec, raw, pngp->pitch, pngp->bpp);
         break;
#else
         if (dec != raw)
            memcpy(dec, raw, pngp->bpp);
         for (i = pngp->bpp; i < pngp->pitch; i++)
            dec[i] = raw[i] + dec[i - pngp->bpp];
         break;
#endif
      case PNG_FILTER_UP:
#if defined(RPNG_AVX2) && defined(RPNG_SSSE3)
         if (pngp->avx2 && !pngp->cms && !ihdr->interlace
               && ihdr->color_type == PNG_IHDR_COLOR_RGBA
               && ihdr->depth == 16 && ihdr->width >= 8)
         {
            rpng_filter_up_rgba16_avx2(data, dec, pngp->prev_line,
                  ihdr->width, pngp->supports_rgba);
            pngp->prev_line = dec;
            return IMAGE_PROCESS_NEXT;
         }
         if (pngp->avx2 && !pngp->supports_rgba && !pngp->cms
               && !ihdr->interlace && ihdr->color_type == PNG_IHDR_COLOR_RGBA
               && ihdr->depth == 8 && ihdr->width >= 16)
         {
            rpng_filter_up_rgba_argb_avx2(data, dec, pngp->prev_line, ihdr->width);
            pngp->prev_line = dec;
            return IMAGE_PROCESS_NEXT;
         }
#endif
         /* Filter Up is a pure vector add—no inter-byte dependency. */
         rpng_filter_up(dec, raw, pngp->prev_line, pngp->pitch);
         break;
      case PNG_FILTER_AVERAGE:
         if (!pngp->prev_line)
         {
            /* The upper neighbour is zero. Read each sample before
             * overwriting it, even at RGB strides of three or six. */
            size_t j;
            if (dec != raw)
               memcpy(dec, raw, pngp->bpp);
            for (j = pngp->bpp; j < pngp->pitch; j++)
               dec[j] = (uint8_t)(raw[j] + (dec[j - pngp->bpp] >> 1));
            break;
         }
#if defined(RPNG_SIMD_SSE2) || defined(RPNG_SIMD_NEON)
         rpng_filter_avg_simd(dec, raw, pngp->prev_line,
               pngp->pitch, pngp->bpp);
         break;
#else
         for (i = 0; i < pngp->bpp; i++)
            dec[i] = raw[i] + (uint8_t)(pngp->prev_line[i] >> 1);
         for (i = pngp->bpp; i < pngp->pitch; i++)
            dec[i] = raw[i] + (uint8_t)((dec[i - pngp->bpp]
                  + pngp->prev_line[i]) >> 1);
         break;
#endif
      case PNG_FILTER_PAETH:
#if defined(RPNG_SIMD_SSE2) || defined(RPNG_SIMD_NEON)
         /* Stride-generic: every bpp benefits, not just RGBA8. */
         rpng_filter_paeth_simd(dec, raw, pngp->prev_line,
               pngp->pitch, pngp->bpp);
         break;
#else
         for (i = 0; i < pngp->bpp; i++)
            dec[i] = raw[i] + pngp->prev_line[i];
         for (i = pngp->bpp; i < pngp->pitch; i++)
            dec[i] = raw[i] + (uint8_t)rpng_paeth(dec[i - pngp->bpp],
                  pngp->prev_line[i], pngp->prev_line[i - pngp->bpp]);
         break;
#endif
      default:
         return IMAGE_PROCESS_ERROR_END;
   }

   if (!direct)
      rpng_reverse_filter_convert(data, ihdr, pngp, dec);

   /* The line just unfiltered becomes the previous line; its ring
    * slot stays protected through pngp->held until the next line has
    * consumed it. */
   pngp->prev_line = dec;

   return IMAGE_PROCESS_NEXT;
}

static int rpng_reverse_filter_regular_iterate(
      const struct png_ihdr *ihdr,
      struct rpng_process *pngp)
{
   int ret = IMAGE_PROCESS_END;
   unsigned filter;
   if (pngp->h >= ihdr->height)
      goto end;
   filter = *pngp->inflate_buf;
   if (!pngp->prev_line)
   {
      if (filter == PNG_FILTER_UP)
         filter = PNG_FILTER_NONE;
      else if (filter == PNG_FILTER_PAETH)
         filter = PNG_FILTER_SUB;
   }
#if defined(RPNG_HAVE_PAIR_KERNELS)
   /* Wavefront pair: when the next two scanlines are fully inflated,
    * contiguous in the ring and carry the same chain-bound filter,
    * unfilter them in one interleaved pass (see the pair kernels),
    * in place, the second row's up neighbour being the first row's
    * bytes as they decode.  Residency: total_out - restore_buf_size
    * - held is exactly the inflated, not yet unfiltered byte count on
    * the regular path and all seven Adam7 passes.
    * Contiguity: the ring recycles only at whole-line boundaries, so
    * two lines are contiguous unless the second would start past the
    * ring end. */
   if (   pngp->prev_line
       && (filter == PNG_FILTER_PAETH || filter == PNG_FILTER_AVERAGE)
       && pngp->h + 2 <= ihdr->height)
   {
      size_t line = (size_t)pngp->pitch + 1;
      if (      pngp->total_out - pngp->restore_buf_size - pngp->held
             >= 2 * line
          && (   pngp->ring_size >= pngp->inflate_buf_size
              ||    pngp->inflate_buf + 2 * line
                 <= pngp->inflate_base + pngp->ring_size))
      {
         if (filter == pngp->inflate_buf[line])
         {
            const uint8_t *raw0 = pngp->inflate_buf + 1;
            const uint8_t *raw1 = raw0 + line;
            uint8_t *dec0;
            uint8_t *dec1;
            int direct   = rpng_unfilter_direct(ihdr, pngp);
            if (direct)
            {
               /* Straight into the two output rows */
               dec0 = (uint8_t*)pngp->out_cursor;
               /* For direct callbacks the second slot holds prev.
                * Both RGBA8 pair kernels read each predictor pixel
                * before the trailing row overwrites it. */
               dec1 = (uint8_t*)(pngp->out_stride
                     ? pngp->out_cursor + pngp->out_stride : pngp->rows_out);
            }
            else
            {
               dec0 = pngp->inflate_buf + 1;
               dec1 = dec0 + line;
            }
#ifdef RPNG_SSSE3
            if (filter == PNG_FILTER_AVERAGE && pngp->ssse3
                  && ihdr->color_type == PNG_IHDR_COLOR_RGB
                  && (ihdr->depth == 8 || (ihdr->depth == 16 && !pngp->want_10bit))
                  && ihdr->width >= 2 && !ihdr->interlace
                  && !pngp->cms && !(pngp->flags & RPNG_PROCESS_FLAG_TRNS_KEY))
            {
               uint32_t *dst = pngp->out_cursor;
               if (ihdr->depth == 16)
                  rpng_rgb16_avg_pair(dst, dst + pngp->out_stride, raw0, dec1,
                        pngp->prev_line, ihdr->width, pngp->supports_rgba);
               else
                  rpng_rgb8_avg_pair(dst, dst + pngp->out_stride, raw0, dec1,
                        pngp->prev_line, ihdr->width, pngp->supports_rgba);
            }
            else
#endif
            {
               if (filter == PNG_FILTER_PAETH)
                  rpng_filter_paeth_pair(dec0, dec1, raw0, raw1,
                        pngp->prev_line, pngp->pitch, pngp->bpp);
               else
                  rpng_filter_avg_pair(dec0, dec1, raw0, raw1,
                        pngp->prev_line, pngp->pitch, pngp->bpp);
               if (!direct)
               {
                  rpng_reverse_filter_convert(pngp->out_cursor, ihdr, pngp,
                        dec0);
                  rpng_reverse_filter_convert(pngp->out_cursor + pngp->out_stride,
                        ihdr, pngp, dec1);
               }
            }
            if (!direct)
            {
               /* Release the line the pair's first row used as prev
                * and the first row itself; the second row is the new
                * prev and stays held so the ring cannot recycle its
                * slot. */
               pngp->restore_buf_size += pngp->held + line;
               pngp->held              = line;
            }
            else
            {
               /* Output lines need no ring protection:
                * release both raw lines and anything held. */
               pngp->restore_buf_size += pngp->held + 2 * line;
               pngp->held              = 0;
            }
            pngp->prev_line         = dec1;
            pngp->h                += 2;
            pngp->inflate_buf      += 2 * line;
            if (    pngp->ring_size < pngp->inflate_buf_size
                &&  pngp->inflate_buf == pngp->inflate_base + pngp->ring_size)
               pngp->inflate_buf = pngp->inflate_base;
            pngp->out_cursor    += 2 * pngp->out_stride;
            return IMAGE_PROCESS_NEXT;
         }
      }
   }
#endif
   pngp->inflate_buf++;
   ret = rpng_reverse_filter_copy_line(pngp->out_cursor, ihdr, pngp, filter);
   if (ret == IMAGE_PROCESS_END || ret == IMAGE_PROCESS_ERROR_END)
      goto end;

   pngp->h++;
   /* Consume-late: a line unfiltered in place is the next line's
    * prev, living in the ring, so the previously held line is
    * released and this one held in its stead.  A line decoded into
    * output needs no ring protection: release it and any held line
    * at once. */
   if (pngp->prev_line == pngp->inflate_buf)
   {
      pngp->restore_buf_size   += pngp->held;
      pngp->held                = (size_t)pngp->pitch + 1;
   }
   else
   {
      pngp->restore_buf_size   += pngp->held + pngp->pitch + 1;
      pngp->held                = 0;
   }
   pngp->inflate_buf           += pngp->pitch;

   /* Recycling window: the ring is a whole number of scanlines, so
    * the cursor lands exactly on the ring end between lines and
    * never mid-line. */
   if (    pngp->ring_size < pngp->inflate_buf_size
       &&  pngp->inflate_buf == pngp->inflate_base + pngp->ring_size)
      pngp->inflate_buf = pngp->inflate_base;

   pngp->out_cursor            += pngp->out_stride;

   return IMAGE_PROCESS_NEXT;

end:
   /* Nothing will use the held line as prev any more; fold it into
    * the consumed count so the full-buffer rewind below and the
    * ring's free-space arithmetic both see every processed byte. */
   pngp->restore_buf_size += pngp->held;
   pngp->held              = 0;
   rpng_reverse_filter_deinit(pngp);

   if (pngp->ring_size < pngp->inflate_buf_size)
      pngp->inflate_buf = pngp->inflate_base;
   else
      pngp->inflate_buf -= pngp->restore_buf_size;
   return ret;
}

/* In-place filtering may consume a pair. Keep both rows outside
 * the inflater's 32 KiB history until all output has been produced.
 * A single binding can simply finish before any rows are consumed. */
static INLINE bool rpng_history_pending(const struct png_ihdr *ihdr,
      const struct rpng_process *p, size_t ready)
{
   if (!p->borrowed_end || !p->avail_out)
      return false;
   if (p->ring_size == p->inflate_buf_size)
      return !p->inflate_alloc || !rpng_unfilter_direct(ihdr, p);
   return !rpng_unfilter_direct(ihdr, p)
         && ready < 32768 + 2 * ((size_t)p->pitch + 1);
}

static int rpng_reverse_filter_adam7_iterate(uint32_t **data_,
      const struct png_ihdr *ihdr,
      struct rpng_process *pngp)
{
   int ret;
   size_t line;
   bool last = pngp->pass_pos + 1 == ARRAY_SIZE(rpng_passes);
   if (pngp->pass_pos >= ARRAY_SIZE(rpng_passes))
      return IMAGE_PROCESS_END;

   /* Batch fragmented input up to the end of the current binding.
    * Only the last pass can deliver rows to a waiting callback. */
   if ((!last || !pngp->half) && pngp->inflated_total < pngp->borrowed_end
         && !(pngp->flags & RPNG_PROCESS_FLAG_INFLATE_INITIALIZED))
      return RPNG_FILTER_WAIT;

   if (!(pngp->flags & RPNG_PROCESS_FLAG_PASS_INITIALIZED))
   {
      if (!rpng_adam7_geometry(&pngp->ihdr, ihdr, pngp->pass_pos))
         return IMAGE_PROCESS_NEXT;
      /* Only pass seven writes consecutive full-width pixels. */
      if (last)
         pngp->ihdr.interlace = 0;
      if (rpng_reverse_filter_init(&pngp->ihdr, pngp) < 0)
         return IMAGE_PROCESS_ERROR;
      if (pngp->ring_capacity < pngp->inflate_buf_size)
      {
         line = (size_t)pngp->pitch + 1;
         pngp->ring_size = (pngp->ring_capacity / line) * line;
      }
      pngp->pass_line = 0;
      if (!last)
      {
         pngp->out_cursor = pngp->half ? pngp->half : *data_;
         pngp->out_stride = 0;
      }
      else if (pngp->half)
      {
         pngp->out_cursor = pngp->rows_out;
         pngp->out_stride = pngp->image_stride;
      }
      else
      {
         pngp->out_cursor = *data_ + pngp->image_stride;
         pngp->out_stride = 2 * pngp->image_stride;
      }
   }

   /* Resume at the next scanline without resetting the scatter index
    * or predictor. Each pass owns the ring until its last row. */
   line = (size_t)pngp->pitch + 1;
   for (;;)
   {
      size_t ready = pngp->total_out - pngp->restore_buf_size - pngp->held;
      if (pngp->h < pngp->ihdr.height
            && (ready < line || rpng_history_pending(&pngp->ihdr, pngp, ready)))
      {
         if (pngp->flags & RPNG_PROCESS_FLAG_INFLATE_INITIALIZED)
            return IMAGE_PROCESS_ERROR;
         return RPNG_FILTER_WAIT;
      }
      ret = rpng_reverse_filter_regular_iterate(&pngp->ihdr, pngp);
      if (ret != IMAGE_PROCESS_NEXT)
         break;
      if (last && pngp->half)
         pngp->p7_flush(pngp->p7_user);
   }
   if (ret == IMAGE_PROCESS_ERROR || ret == IMAGE_PROCESS_ERROR_END)
      return IMAGE_PROCESS_ERROR;

   pngp->total_out -= pngp->pass_size;
   /* A bounded pass ends exactly at the last inflated byte. The
    * regular iterator already reset its cursor to the ring base. */
   if (pngp->ring_size == pngp->inflate_buf_size)
      pngp->inflate_buf += pngp->pass_size;

   pngp->pass_size = 0;

   return IMAGE_PROCESS_NEXT;
}

static int rpng_reverse_filter_adam7(uint32_t **data_,
      const struct png_ihdr *ihdr,
      struct rpng_process *pngp)
{
   int ret = rpng_reverse_filter_adam7_iterate(data_,
         ihdr, pngp);

   switch (ret)
   {
      case IMAGE_PROCESS_ERROR_END:
      case IMAGE_PROCESS_END:
         break;
      case RPNG_FILTER_WAIT:
         /* More inflate needed before this pass can start; do not
          * advance pass_pos and do not disturb the restore
          * bookkeeping.  Tell the driver to pull a slice. */
         pngp->flags |= RPNG_PROCESS_FLAG_FILTER_STARVED;
         return 0;
      case IMAGE_PROCESS_NEXT:
         pngp->pass_pos++;
         return 0;
      case IMAGE_PROCESS_ERROR:
         pngp->inflate_buf = pngp->inflate_base;
         return -1;
   }

   pngp->inflate_buf = pngp->inflate_base;
   return ret;
}

/* Output slice fed to the inflate backend per call.  Inflating with the
 * whole image as avail_out makes zlib verify the stream's Adler-32 in
 * one cold pass over the entire decompressed buffer at stream end -- on
 * a 256 KB last-level cache that is a guaranteed full re-read from DRAM
 * (measured: 16K line fills for a 1 MB image, ~17% of the decode's
 * total LL misses).  Bounded slices keep the checksum running over
 * output that the same inflate call just wrote, so it stays cache-warm;
 * the slice must comfortably exceed the 32 KB deflate window and small
 * enough to sit in L1/L2 alongside the window.  64 KB does both.  This
 * also restores the incremental pacing the nbio callers were written
 * for: one bounded step per rpng_process_image call instead of one
 * unbounded one.
 *
 * The slice also sets how much the inflate backend copies into its own
 * 32 KB history window after each call - the last 32 KB of that call's
 * output, so a later call's back-references still resolve.  At 32 KB,
 * which this was, that was every decoded byte a second time; at 64 KB
 * it is half of them. */
#define RPNG_INFLATE_SLICE 65536

/* Advance through a run without handing chunk headers or CRCs to
 * the inflater. Only the ordinary chunk walk builds runs. */
static INLINE bool rpng_next_span(struct idat_spans *sp,
      struct rpng_process *p)
{
   struct idat_span *cur = &sp->v[p->span_idx];
   p->span_pos = 0;
   if (cur->repeat)
   {
      cur->repeat--;
      cur->off += (size_t)cur->len + 12;
   }
   else
      p->span_idx++;
   return p->span_idx < sp->n;
}

static int rpng_load_image_argb_process_inflate_init(
      rpng_t *rpng, uint32_t **data)
{
   bool zstatus;
   enum trans_stream_error err;
   uint32_t rd, wn, slice;
   struct rpng_process *process = (struct rpng_process*)rpng->process;
   /* Keep going while output is still owed, even once the compressed
    * input is exhausted.  An inflate backend buffers whole input bytes
    * into its bit accumulator ahead of use and reports them as read, so
    * "input consumed" does not mean "output finished" - there can be a
    * bit accumulator's worth of decodable data left after the last byte
    * has been handed over.  Requiring avail_in > 0 here truncated those
    * trailing bytes and then failed the whole image on the
    * under-produced check below.  Progress is enforced after the call
    * instead. */
   bool to_continue             = (process->avail_out > 0);

   if (!to_continue)
      goto end;

   /* Feed the compressed stream straight from the caller's buffer,
    * one IDAT span at a time (the accumulated idat_buf copy this
    * replaces was ~20% of a decode's DRAM traffic on a small cache,
    * and its allocation the decode's largest after the inflate
    * buffer).  Skip any spans already fully consumed, then bind a fresh
    * span once. Both inflate backends keep their input cursor when
    * the output fills before the span is consumed. */
   while (   process->span_idx < rpng->idat_buf.n
          && process->span_pos >= rpng->idat_buf.v[process->span_idx].len)
   {
      rpng_next_span(&rpng->idat_buf, process);
   }
   if (process->span_idx < rpng->idat_buf.n)
   {
      if (!process->span_pos)
      {
         const struct idat_span *sp = &rpng->idat_buf.v[process->span_idx];
         process->stream_backend->set_in(process->stream,
               (rpng->idat_base ? rpng->idat_base : rpng->buff_start)
               + sp->off, sp->len);
      }
   }
   else
   {
      /* All spans consumed: declare an empty input window so the
       * backend drains whatever it still holds internally rather than
       * re-reading the previous one. */
      process->stream_backend->set_in(process->stream,
            rpng->buff_start, 0);
   }

   /* A partial fill leaves the backend bound to the same writable
    * range. Filtering can only release more space. Recompute the ring
    * position and limits once that range has been exhausted. */
   if (process->inflated_total < process->borrowed_end)
      slice = (uint32_t)(process->borrowed_end - process->inflated_total);
   else
   {
      /* Bounded Adam7 reuses the base for every pass. total_out is
       * relative to the current pass, including pass 7's ring. */
      bool bounded = rpng->ihdr.interlace
         && process->ring_size < process->inflate_buf_size;
      size_t rel = bounded ? process->total_out : process->inflated_total;
      bool flat = rpng->ihdr.interlace && !bounded;
      size_t wpos    = flat ? rel : rel % process->ring_size;
      size_t contig  = process->ring_size - wpos;
      /* Flat passes are contiguous. In a ring, protect all bytes
       * the filter has not yet released, including its predictor. */
      size_t free_sp = flat ? contig
         : process->ring_size - (rel - process->restore_buf_size);
      size_t bound   = process->avail_out;
      /* A completed file walk has every span available. Row sinks can
       * then wait for history to drain without waiting for more input.
       * External APNG slices can have IEND before their payload. */
      bool complete = (rpng->flags & RPNG_FLAG_HAS_IEND) && !rpng->idat_base;
      bool can_wait = !rpng->rows || complete || (bounded && process->ihdr.interlace);
      /* Direct RGBA unfilters into separate pixels. A complete raw
       * ring can double as inflate history across any number of fills.
       * If pixels share the ring allocation, require the full input
       * up front so no partial fill is unfiltered over live history. */
      bool direct_ring = !flat
         && process->ring_size <= 2 * RPNG_INFLATE_SLICE + 1024
         && (process->inflate_alloc || complete)
         && rpng_unfilter_direct(&rpng->ihdr, process);
      /* A single binding can supply its own history even below the
       * wrap minimum. Direct rows never overwrite raw samples. */
      bool single = (can_wait || direct_ring)
         && process->ring_size == process->inflate_buf_size
         && process->ring_size <= 2 * RPNG_INFLATE_SLICE + 1024;
      /* Leave room for 32 KiB of history, a held predictor and two
       * unfiltered rows, with space to refill after a wrap. */
      bool delayed = can_wait && !flat
         && process->inflate_alloc && process->ring_size < process->inflate_buf_size
         && process->ring_size >= RPNG_INFLATE_SLICE
         && (size_t)process->pitch + 1 <= (process->ring_size - 32768) / 3
         && !rpng_unfilter_direct(&rpng->ihdr, process);
      if (bound > RPNG_INFLATE_SLICE + 1024 && !direct_ring && !single
            && (!delayed || bounded))
         bound = RPNG_INFLATE_SLICE;
      /* Do not inflate into the next pass. It can start at the base
       * without moving a partial slice or reserving room for one. */
      if (bounded)
      {
         if (rel >= process->pass_size)
            goto error;
         if (bound > process->pass_size - rel)
            bound = process->pass_size - rel;
      }
      if (bound > contig)
         bound = contig;
      if (bound > free_sp)
         bound = free_sp;
      slice = (uint32_t)bound;
      if (!slice)  /* ring momentarily full; filters must drain first */
         return 0;
      /* After wrapping, only the space released by the filter is
       * writable. Grow that binding as more rows are released, so
       * backward distances still address the same ring. */
      if (process->borrowed_end && wpos)
      {
         if (!process->stream_backend->define(process->stream,
                  "extend_out", (uint32_t)(wpos + slice)))
            goto error;
      }
      else
         process->stream_backend->set_out(process->stream,
               process->inflate_base + wpos, slice);
      if (process->borrowed_end ||
            (!bounded && !process->inflated_total && (single || direct_ring || delayed)
             && slice == process->ring_size
             && process->stream_backend->define
             && process->stream_backend->define(process->stream,
                   single ? "output_history" : "output_ring", slice)))
         process->borrowed_end = process->inflated_total + slice;
      /* Keep the same history through every wrap. A short early
       * pass needs just one deferred commit and never wraps. */
      else if (bounded && !wpos && process->stream_backend->define
            && (delayed || rpng_unfilter_direct(&process->ihdr, process)))
      {
         bool short_pass = process->ihdr.interlace
            && process->pass_size <= process->ring_size;
         if (process->stream_backend->define(process->stream,
                  short_pass ? "defer_window" : "finish_in_ring",
                  (uint32_t)(short_pass ? process->pass_size : process->ring_size)))
            process->borrowed_end = process->inflated_total + slice;
      }
   }

   zstatus = process->stream_backend->trans(
      process->stream, false, &rd, &wn, &err);

   if (!zstatus && err != TRANS_STREAM_ERROR_BUFFER_FULL)
      goto error;

   process->avail_in      -= rd;
   process->span_pos      += rd;
   process->avail_out     -= wn;
   process->total_out     += wn;
   process->inflated_total += wn;

   /* The span ran out with room left in the slice and another span to
    * come: hand that one over and carry on into the same output.  Going
    * back round with a fresh set_out instead made the decoder treat
    * everything before it as history, and the back-references that
    * reach over the seam then came out of its window a byte at a time
    * - several times the cost per byte, at every IDAT boundary, and
    * libpng and most other writers split the data at 8 KB. */
   {
      uint32_t rd_all = rd, wn_all = wn;
      while (   zstatus && err == TRANS_STREAM_ERROR_AGAIN
             && wn_all < slice
             && process->span_idx < rpng->idat_buf.n
             && process->span_pos >= rpng->idat_buf.v[process->span_idx].len)
      {
         const struct idat_span *sp;
         if (!rpng_next_span(&rpng->idat_buf, process))
            break;
         sp = &rpng->idat_buf.v[process->span_idx];
         process->stream_backend->set_in(process->stream,
               (rpng->idat_base ? rpng->idat_base : rpng->buff_start)
               + sp->off, sp->len);
         zstatus = process->stream_backend->trans(
            process->stream, false, &rd, &wn, &err);
         if (!zstatus && err != TRANS_STREAM_ERROR_BUFFER_FULL)
            goto error;
         process->avail_in      -= rd;
         process->span_pos      += rd;
         process->avail_out     -= wn;
         process->total_out     += wn;
         process->inflated_total += wn;
         rd_all += rd;
         wn_all += wn;
      }
      rd = rd_all;
      wn = wn_all;
   }

   /* Extend the same binding in bounded steps until the pass is
    * complete. The next pass starts back at the buffer base. */
   if (rpng->ihdr.interlace && process->ring_size < process->inflate_buf_size
         && process->total_out == process->pass_size)
   {
      if (process->borrowed_end && process->ihdr.interlace
            && process->pass_size > process->ring_size
            && !process->stream_backend->define(process->stream, "release_ring", 0))
         goto error;
      process->borrowed_end = 0;
   }

   /* No input taken and no output made means the backend cannot get any
    * further - a truncated or corrupt stream.  Without this the
    * avail_in > 0 condition above was doing double duty as the
    * termination guarantee. */
   if (rd == 0 && wn == 0)
      goto error;

   if (err)
      return 0;

end:
   /* Stream complete.  An under-produced stream (declared geometry
    * not fully covered) was previously caught by the reverse-filter
    * init's whole-image check, which now runs before the stream ends;
    * enforce it here instead, in the one place that knows the stream
    * is finished. */
   if (process->avail_out > 0 && rpng->ihdr.interlace != 1)
      goto error;
   rpng_pool_give_stream(rpng, process->pool, process->stream_backend,
         process->stream);
   process->stream = NULL;

   process->flags |=  RPNG_PROCESS_FLAG_INFLATE_INITIALIZED;
   return 1;

error:
   process->flags &= ~RPNG_PROCESS_FLAG_INFLATE_INITIALIZED;
   return -1;
}

/* One-time output-side setup, run before the first reverse-filter
 * step rather than after the whole stream has inflated (the decode is
 * interleaved: unfiltering consumes scanlines while later slices are
 * still being inflated, so each slice is unfiltered while it is still
 * cache-warm instead of being re-read cold after a full-image inflate
 * pass). */
/* An Adam7 image's even row r (the image's row 2r), to rpng_set_rows's
 * caller in byte order */
static void rpng_rows_even_out(rpng_t *rpng, unsigned r, uint32_t *row)
{
   struct rpng_process *p = rpng->process;
   size_t    w   = rpng->ihdr.width;
   if (p->half_pitch)
   {
      rpng_reverse_filter_convert_line(row, &rpng->ihdr, p,
            (const uint8_t*)p->half + (size_t)r * p->half_pitch);
   }
   else
      row = p->half + (size_t)r * w;
#ifdef MSB_FIRST
   size_t x;
   for (x = 0; x < w; x++)
   {
      uint32_t v = row[x];
      row[x] = (v >> 24) | ((v >> 8) & 0xFF00u)
             | ((v << 8) & 0xFF0000u) | (v << 24);
   }
#endif
   if (rpng->rows->done)
      rpng->rows->done(rpng->rows->user, 2 * r, (const uint8_t*)row);
}

/* rpng_rows_flush for Adam7 pass 7: its row r is the image's 2r + 1,
 * and goes out after the even row above it */
static void rpng_rows_flush_adam7(void *user)
{
   rpng_t *rpng           = (rpng_t*)user;
   struct rpng_process *p = rpng->process;
   size_t   w             = rpng->ihdr.width;
   uint32_t *half         = p->rows_out;
   unsigned r;

   if (p->h == rpng->rows_next)
      return;
   for (r = rpng->rows_next; r < p->h; r++)
   {
      uint32_t *row = half + (size_t)(r - rpng->rows_next) * w;
#ifdef MSB_FIRST
      size_t x;
      for (x = 0; x < w; x++)
      {
         uint32_t v = row[x];
         row[x] = (v >> 24) | ((v >> 8) & 0xFF00u)
                | ((v << 8) & 0xFF0000u) | (v << 24);
      }
#endif
      /* The first odd row has no predictor, so it always arrives
       * alone. Use the spare slot for row zero. Thereafter expand
       * each narrow even row in the slot just delivered, leaving a
       * paired second odd row untouched. */
      if (!p->half_pitch || !r)
         rpng_rows_even_out(rpng, r, half + w);
      if (rpng->rows->done)
         rpng->rows->done(rpng->rows->user, 2 * r + 1, (const uint8_t*)row);
      if (p->half_pitch && r + 1 < p->ihdr.height)
         rpng_rows_even_out(rpng, r + 1, row);
   }
   rpng->rows_next = p->h;
   /* Direct RGBA keeps its last output as the next predictor. The
    * initial pair precedes the even rows, so after h callbacks the
    * next pair can occupy slots h and h+1: both precede the first
    * unread even row at h+2. Narrow samples keep the fixed pair. */
   if (rpng_unfilter_direct(&p->ihdr, p))
      p->rows_out = p->out_cursor;
   else
      p->out_cursor = p->rows_out;
}

static uint8_t *rpng_take_ring(struct rpng_pool *pool, size_t *capacity)
{
   const size_t mask = 2048 - 1;
   size_t size = *capacity;
   uint8_t *buf;
   /* Preserve the high-water capacity across smaller images. */
   if (pool && pool->cap[RPNG_POOL_RING] > size)
      size = pool->cap[RPNG_POOL_RING];
   buf  = (uint8_t*)rpng_pool_take(pool, RPNG_POOL_RING, size);
   /* Whole scanlines push otherwise similar rings just past a slice
    * boundary. Round only fresh batch storage, never the active ring.
    * Keep exact sizing for small icons and as a low-memory fallback. */
   if (!buf && pool && pool->reuse_decoder
         && size >= RPNG_INFLATE_SLICE && (size & mask)
         && size <= SIZE_MAX - mask)
   {
      size_t rounded = (size + mask) & ~mask;
      if ((buf = (uint8_t*)malloc(rounded)))
         size = rounded;
   }
   if (!buf && !(buf = (uint8_t*)malloc(size)))
      return NULL;
   *capacity = size;
   return buf;
}

/* Keep callback storage outside the active ring, including when
 * pass 7 rounds the ring down to a whole number of scanlines. */
static bool rpng_alloc_ring(struct rpng_process *p, size_t extra)
{
   size_t size;
   uint8_t *buf;
   if (extra > SIZE_MAX - p->ring_size)
      return false;
   size = p->ring_size + extra;
   if (!(buf = rpng_take_ring(p->pool, &size)))
      return false;
   p->inflate_alloc = size;
   p->inflate_base  = buf;
   p->inflate_buf   = buf;
   return true;
}

static int rpng_load_image_argb_process_output_init(
      rpng_t *rpng, uint32_t **data)
{
   struct rpng_process *process = (struct rpng_process*)rpng->process;
   size_t rows_w                = rpng->ihdr.width;
   size_t pad = 0;

   if (!rpng->rows && !process->inflate_base)
   {
      if (rpng->ihdr.color_type == PNG_IHDR_COLOR_GRAY_ALPHA
            || (rpng->ihdr.color_type == PNG_IHDR_COLOR_GRAY && rpng->ihdr.depth == 16))
         pad = 1;
      else if (rpng->ihdr.color_type == PNG_IHDR_COLOR_RGBA)
      {
         /* Leave room for the filter tags and one full row. Even
          * the second store of a paired filter then stays behind
          * the first row's unread samples. */
         pad = rows_w * sizeof(uint32_t) + rpng->ihdr.height;
      }
   }

   if (rpng->rows && (rpng->out_dst
            || (rpng->want_10bit && rpng->ihdr.depth == 16)
            || (rpng->rows->size && !rpng->rows->size(rpng->rows->user,
                  rpng->ihdr.width, rpng->ihdr.height))))
   {
      rpng->rows = NULL;
      if (!rpng_alloc_ring(process, 0))
         return -1;
   }

   if (rpng->rows)
   {
      size_t even_bytes = 0;
      size_t row_bytes;
      if (rpng->ihdr.interlace)
      {
         size_t rows = ((size_t)rpng->ihdr.height + 1) / 2;
         unsigned bpp, pitch;
         rpng_pass_geom(&rpng->ihdr, rpng->ihdr.width, 1, &bpp, &pitch, NULL);
         process->half_pitch = bpp < sizeof(uint32_t) ? pitch : 0;
         even_bytes = rows * (process->half_pitch
               ? process->half_pitch : rows_w * sizeof(uint32_t));
      }
      if (rows_w > (SIZE_MAX - even_bytes) / sizeof(uint32_t) / 2)
         return -1;
      row_bytes = 2 * rows_w * sizeof(uint32_t);
      {
         size_t pad_bytes = (4 - (process->ring_size & 3)) & 3;
         size_t bytes = row_bytes + even_bytes;
         if (bytes > SIZE_MAX - pad_bytes ||
               !rpng_alloc_ring(process, bytes + pad_bytes))
            return -1;
         rpng->rows_buf = (uint32_t*)(process->inflate_base
               + process->ring_size + pad_bytes);
      }
      if (rpng->ihdr.interlace)
      {
         process->half     = rpng->rows_buf + 2 * rows_w;
         process->rows_out = rpng->rows_buf;
         process->p7_flush = rpng_rows_flush_adam7;
         process->p7_user  = rpng;
      }
      *data           = NULL;
      rpng->rows_next = 0;
   }
   /* The caller's own memory (rpng_set_output): nothing to allocate */
   else if (rpng->out_dst)
      *data = rpng->out_dst;
   else
   {
      size_t output_bytes;
      if (!rpng->ihdr.height || rows_w > (SIZE_MAX - pad)
            / sizeof(uint32_t) / rpng->ihdr.height)
         return -1;
      output_bytes = rows_w * rpng->ihdr.height * sizeof(uint32_t) + pad;
      /* Pooled stills may change colour type without changing size.
       * Include any extra bytes the inflate ring needs after the pixels. */
      *data = (uint32_t*)rpng_pool_take(rpng->pool, RPNG_POOL_OUT, output_bytes);
      if (!*data)
      {
#ifdef GEKKO
         *data = (uint32_t*)memalign(32, output_bytes);
#else
         *data = (uint32_t*)malloc(output_bytes);
#endif
      }
      if (!*data)
         return -1;
      if (rpng->pool)
         rpng->pool->output_bytes = output_bytes;
   }

   if (!process->inflate_base)
   {
      /* With two rows left the previous samples and final filtered
       * row must survive the penultimate pixel store. Gray16 and gray-alpha8
       * need 2*w + 1 + 2*w bytes, hence one extra byte. Smaller samples
       * fit without padding. All expand forwards, reading each
       * sample before its pixel can cover it on the final row. */
      uint8_t *end = (uint8_t*)*data + rows_w * rpng->ihdr.height
            * sizeof(uint32_t) + pad;
      process->inflate_base = end - process->ring_size;
      process->inflate_buf  = process->inflate_base;
   }
   /* Bounded Adam7 needs a window between passes. Lend the end of
    * the ring allocation, leaving callback storage at its original
    * offset. Keep at least two full-width lines for the predictor. */
   if (rpng->ihdr.interlace && process->ring_capacity < process->inflate_buf_size
         && process->stream_backend->define)
   {
      unsigned pitch;
      rpng_pass_geom(&rpng->ihdr, rpng->ihdr.width, 1, NULL, &pitch, NULL);
      if (process->ring_capacity >= RPNG_INFLATE_SLICE + 32768
            && (size_t)pitch + 1 <= (process->ring_capacity - 32768) / 2)
      {
         process->stream_backend->set_out(process->stream,
               process->inflate_base + process->ring_capacity - 32768, 32768);
         if (process->stream_backend->define(process->stream, "borrow_window", 0))
            process->ring_capacity -= 32768;
      }
   }
   process->restore_buf_size       = 0;
   process->palette                = rpng->palette;
   if (rpng->ihdr.color_type == PNG_IHDR_COLOR_GRAY && rpng->ihdr.depth < 8)
      rpng_prepare_gray_palette(rpng, process);
   else if (rpng->flags & RPNG_FLAG_TRNS_KEY)
      rpng_trns_key_resolve(process, &rpng->ihdr, rpng->trns_key);

   if (rpng->ihdr.interlace != 1)
      if (rpng_reverse_filter_init(&rpng->ihdr, process) == -1)
         return -1;

   process->image_width  = rpng->ihdr.width;
   process->image_stride = rpng->out_dst ? rpng->out_dst_stride
                                         : rpng->ihdr.width;
   process->out_cursor   = rpng->rows ? rpng->rows_buf : *data;
   process->out_stride   = process->image_stride;
   if (rpng->rows && rpng_unfilter_direct(&rpng->ihdr, process))
   {
      /* The flush rotates these two slots after each delivered row. */
      process->out_stride = 0;
      process->rows_out   = process->out_cursor + rows_w;
   }

   process->flags |= RPNG_PROCESS_FLAG_OUTPUT_INITIALIZED;
   return 0;
}

/* Ceiling on the accumulated IDAT stream.  The PNG specification sets
 * no limit here: IDAT may repeat without bound and the accumulated
 * compressed stream can legitimately be very large, so this is not a
 * policy number - a 320 MiB screenshot or scan is a real file, not a
 * hostile one.  What the arithmetic below genuinely needs is a value
 * to subtract from so the running total, the per-chunk addition and
 * the capacity doubling cannot overflow size_t.  Use the largest
 * quantity that can actually be addressed: SIZE_MAX/2 leaves the
 * doubling loop headroom (new_cap *= 2 stays representable) and still
 * rejects only what malloc could never satisfy.
 *
 * The decompression-bomb concern the old, much lower cap also served
 * is covered independently: the IHDR guards reject any image whose
 * decoded output or intermediate inflate buffer would exceed 4 GiB, so
 * an IDAT stream far larger than its declared geometry is refused at
 * inflate time regardless of how much of it accumulated. */
#define RPNG_IDAT_MAX ((size_t)-1 / 2)

/* Inline a short first chunk, a run of full chunks and a final tail. */
/* Record one IDAT payload.  Both caps mirror the copying path this
 * replaces: total payload bytes stay bounded by RPNG_IDAT_MAX exactly
 * as before (the overflow-guarded accumulation was the subject of a
 * past hardening fix), and the span array itself is held to the same
 * byte bound so a malicious stream of millions of tiny IDAT chunks
 * cannot make the bookkeeping allocation exceed what the old payload
 * copy could ever have reached. */
static bool rpng_idat_append_span(struct idat_spans *sp,
      size_t off, uint32_t chunk_size, bool file_chunk)
{
   if (chunk_size > RPNG_IDAT_MAX - sp->total)
      return false;
   if (!sp->v)
   {
      sp->v = sp->first;
      sp->cap = ARRAY_SIZE(sp->first);
   }
   else if (file_chunk && sp->n)
   {
      struct idat_span *last = &sp->v[sp->n - 1];
      /* The parser has already bounded each chunk by the file size. */
      if (last->len == chunk_size && last->repeat < UINT32_MAX
            && off - last->off == ((size_t)last->repeat + 1)
               * ((size_t)chunk_size + 12))
      {
         last->repeat++;
         sp->total += chunk_size;
         return true;
      }
   }
   if (sp->n >= sp->cap)
   {
      struct idat_span *nv;
      size_t ncap = sp->cap < 8 ? 8 : sp->cap * 2;
      if (sp->n >= RPNG_IDAT_MAX / sizeof(*sp->v))
         return false;
      if (ncap > RPNG_IDAT_MAX / sizeof(*sp->v))
         ncap = RPNG_IDAT_MAX / sizeof(*sp->v);
      if (sp->v == sp->first)
      {
         if (!(nv = (struct idat_span*)malloc(ncap * sizeof(*nv))))
            return false;
         memcpy(nv, sp->first, sizeof(sp->first));
      }
      else if (!(nv = (struct idat_span*)realloc(sp->v, ncap * sizeof(*nv))))
         return false;
      sp->v   = nv;
      sp->cap = ncap;
   }
   sp->v[sp->n].off = off;
   sp->v[sp->n].len = chunk_size;
   sp->v[sp->n].repeat = 0;
   sp->n++;
   sp->total += chunk_size;
   return true;
}

/* Return the inflate window even if the decode was abandoned. */
static void rpng_process_give_back(struct rpng_process *p)
{
   if (p->inflate_alloc)
      rpng_pool_give(p->pool, RPNG_POOL_RING, p->inflate_base, p->inflate_alloc);
   p->inflate_base = NULL;
}

static bool rpng_ring_in_output(const rpng_t *rpng,
      const struct rpng_process *process)
{
   const struct png_ihdr *ihdr = &rpng->ihdr;
   bool single = process->ring_size == process->inflate_buf_size;
   if (ihdr->interlace || rpng->rows || rpng->out_dst
         || (rpng->pool && !rpng->pool->reuse_decoder))
      return false;

   /* Grayscale expands forwards like indexed pixels. A color-managed
    * byte-aligned tRNS row still rereads the source after conversion. */
   if (ihdr->color_type == PNG_IHDR_COLOR_GRAY)
      return single && !(ihdr->depth >= 8 && process->cms
            && (rpng->flags & RPNG_FLAG_TRNS_KEY));

   /* Indexed and gray-alpha samples fit behind their expanding pixels. */
   if (ihdr->color_type == PNG_IHDR_COLOR_PLT
         || (ihdr->color_type == PNG_IHDR_COLOR_GRAY_ALPHA && ihdr->depth == 8))
      return single;

   /* Direct RGBA also works with two equal fills. The first half of
    * the pixels ends before the ring, leaving its history intact for
    * the second fill. Keep the extra row and tags small relative to
    * the ring they replace. */
   return rpng_unfilter_direct(ihdr, process)
         && (single || process->ring_size * 2 == process->inflate_buf_size)
         && (size_t)ihdr->width * sizeof(uint32_t) + ihdr->height
               <= process->ring_size / 8;
}

/* Keep at least two whole scanlines unless the entire pass is smaller. */
static size_t rpng_ring_bytes(const struct png_ihdr *ihdr, size_t total)
{
   unsigned pitch = 0;
   size_t line, k;
   rpng_pass_geom(ihdr, ihdr->width, ihdr->height, NULL, &pitch, NULL);
   line = (size_t)pitch + 1;
   k = 1 + (2 * RPNG_INFLATE_SLICE - 1) / line;
   if (k < 2)
      k = 2;
   return k > total / line ? total : k * line;
}

static struct rpng_process *rpng_process_init(rpng_t *rpng,
      const image_cms_t *cms)
{
   struct rpng_process *process    = &rpng->state;

#if defined(RPNG_SSSE3_RUNTIME) || defined(RPNG_AVX2)
   uint64_t features = cpu_features_get();
#endif
#if defined(RPNG_SSSE3_RUNTIME)
   process->ssse3 = (features & RETRO_SIMD_SSSE3) != 0;
#elif defined(RPNG_SSSE3)
   process->ssse3 = true;
#endif

#if defined(RPNG_AVX2)
   process->avx2 = (features & RETRO_SIMD_AVX2) != 0;
#endif
   process->supports_rgba = rpng->supports_rgba;
   process->cms = cms;
   process->stream_backend = trans_stream_get_zlib_inflate_backend();

   /* A build without an inflate backend (no HAVE_ZLIB) gets a stub
    * whose members are NULL; without this check the call below jumps
    * to address zero.  Such a build cannot decode a PNG at all, so
    * fail the open honestly. */
   if (   !process->stream_backend
       || !process->stream_backend->stream_new)
      goto error;

   if (rpng->ihdr.interlace == 1)
      process->inflate_buf_size = rpng_adam7_buf_size(&rpng->ihdr);
   else
      rpng_pass_geom(&rpng->ihdr, rpng->ihdr.width,
            rpng->ihdr.height, NULL, NULL, &process->inflate_buf_size);

   process->ring_size = rpng_ring_bytes(&rpng->ihdr, process->inflate_buf_size);

   /* Direct RGBA holds its previous line in the output, including
    * the alternating buffers used by row callbacks. One slice
    * rounded up to whole lines is enough, including the inflater's
    * 64 KiB minimum. Preserve layouts that already avoid allocation. */
   if ((rpng->rows || process->inflate_buf_size > process->ring_size)
         && rpng_unfilter_direct(&rpng->ihdr, process)
         && !rpng_ring_in_output(rpng, process))
   {
      size_t line = (size_t)rpng->ihdr.width * 4 + 1;
      size_t slice = (1 + (RPNG_INFLATE_SLICE - 1) / line) * line;
      if (process->ring_size > slice)
         process->ring_size = slice;
   }

   if (!(process->stream = rpng_pool_take_stream(rpng, rpng->pool,
               process->stream_backend)))
      process->stream = process->stream_backend->stream_new();

   if (!process->stream)
      goto error;

   process->ring_capacity = process->ring_size;
   process->pool = rpng->pool;
   /* Row sinks negotiate their storage in output_init. */
   if (!rpng->rows && !rpng_ring_in_output(rpng, process)
         && !rpng_alloc_ring(process, 0))
      goto error;
   process->avail_in     = rpng->idat_buf.total;
   process->avail_out   = process->inflate_buf_size;
   process->span_idx    = 0;
   process->span_pos    = 0;

   /* Input is fed span by span from the caller's buffer in
    * rpng_load_image_argb_process_inflate_init; output likewise in
    * bounded slices there.  Nothing to hand the backend yet. */

   return process;

error:
   if (process->stream && process->stream != rpng->owned_stream)
      process->stream_backend->stream_free(process->stream);
   memset(process, 0, sizeof(*process));
   return NULL;
}

/**
 * rpng_read_chunk_header:
 *
 * Leaf function.
 *
 * @return The PNG type of the memory chunk (i.e. IHDR, IDAT, IEND,
   PLTE, and/or tRNS)
 **/
static enum png_chunk_type rpng_read_chunk_header(
      const uint8_t *buf, uint32_t chunk_size)
{
   int i;
   /* Read chunk type as a big-endian 32-bit word for fast comparison */
   uint32_t tag = rpng_dword_be(buf + 4);

   /* Validate: all four bytes must be ASCII letters (65-90 or 97-122) */
   for (i = 0; i < 4; i++)
   {
      uint8_t byte = (uint8_t)(tag >> (24 - i * 8));
      if ((byte < 65) || ((byte > 90) && (byte < 97)) || (byte > 122))
         return PNG_CHUNK_ERROR;
   }

   /* IDAT is the most common chunk type — check it first */
   if (tag == 0x49444154) /* "IDAT" */
      return PNG_CHUNK_IDAT;
   if (tag == 0x49484452) /* "IHDR" */
      return PNG_CHUNK_IHDR;
   if (tag == 0x49454E44) /* "IEND" */
      return PNG_CHUNK_IEND;
   if (tag == 0x504C5445) /* "PLTE" */
      return PNG_CHUNK_PLTE;
   if (tag == 0x74524E53) /* "tRNS" */
      return PNG_CHUNK_tRNS;
   if (tag == 0x63494350) /* "cICP" */
      return PNG_CHUNK_cICP;
   if (tag == 0x634C4C49) /* "cLLI" */
      return PNG_CHUNK_cLLI;
   if (tag == 0x6D444356) /* "mDCV" */
      return PNG_CHUNK_mDCV;
   if (tag == 0x67414D41) /* "gAMA" */
      return PNG_CHUNK_gAMA;
   if (tag == 0x6348524D) /* "cHRM" */
      return PNG_CHUNK_cHRM;
   if (tag == 0x73524742) /* "sRGB" */
      return PNG_CHUNK_sRGB;
   if (tag == 0x69434350) /* "iCCP" */
      return PNG_CHUNK_iCCP;

   return PNG_CHUNK_NOOP;
}

/* Shared with the APNG window walker. A new colour chunk must never
 * be read by the CMS parser from a skipped payload. */
bool rpng_chunk_ignored(const uint8_t *header)
{
   return rpng_read_chunk_header(header, rpng_dword_be(header)) == PNG_CHUNK_NOOP;
}

static bool rpng_can_read_idat(const rpng_t *r)
{
   return (r->flags & RPNG_FLAG_HAS_IHDR) && !(r->flags & RPNG_FLAG_HAS_IEND)
      && (r->ihdr.color_type != PNG_IHDR_COLOR_PLT || (r->flags & RPNG_FLAG_HAS_PLTE));
}

bool rpng_iterate_image(rpng_t *rpng)
{
   uint8_t *buf             = (uint8_t*)rpng->buff_data;
   uint32_t chunk_size      = 0;
   size_t   remaining;

   rpng->need_more = false;

   /* Check whether data buffer pointer is valid */
   if (buf > rpng->buff_end)
      return false;

   /* The read cursor may have advanced past the resident frontier (the
    * previous chunk ended near it): that is the wall, not EOF.  Guard
    * before the size subtractions below, which are unsigned and would
    * otherwise wrap to a huge "remaining" and wave a non-resident
    * chunk through. */
   if (buf > rpng->avail_end)
   {
      if (rpng->avail_end < rpng->buff_end)
         rpng->need_more = true;
      return false;
   }

   /* The chunk header (length + type = 8 bytes) must lie within the
    * resident frontier.  If it does not but more of the file is still
    * to arrive, this is the resident wall, not a malformed header:
    * flag need_more so the caller retries after feeding. */
   if ((size_t)(rpng->avail_end - buf) + 1 < 8)
   {
      if (rpng->avail_end < rpng->buff_end)
         rpng->need_more = true;
      return false;
   }

   chunk_size = rpng_dword_be(buf);

   /* Check whether chunk will overflow the data buffer.
    *
    * Pre-patch:
    *    if (buf + 8 + chunk_size > rpng->buff_end) return false;
    * is pointer arithmetic on a uint8_t * with an attacker-
    * controlled 32-bit chunk_size.  For a value near UINT32_MAX
    * the sum wraps the pointer address (UB per C99; on 32-bit the
    * arithmetic genuinely rolls over and the compare defeats the
    * check, letting the memcpy at the IDAT handler read ~4 GiB
    * past the end of the input).  Compare sizes instead of
    * pointers, and reject chunk_size that cannot possibly fit
    * even before accounting for the type/CRC overhead.
    *
    * 'remaining' counts only RESIDENT bytes (to avail_end): a chunk
    * whose body has not fully arrived yet is a wall, not an
    * overflow.  A chunk that cannot fit within the TRUE end
    * (buff_end) even when fully resident is genuinely malformed. */
   remaining = (size_t)(rpng->avail_end - buf) + 1;
   if (chunk_size > remaining || remaining - chunk_size < 12)
   {
      /* Would the chunk fit if the rest of the file were resident?
       * If so, we are only at the resident wall - ask for more. */
      size_t true_remaining = (size_t)(rpng->buff_end - buf) + 1;
      if (rpng->avail_end < rpng->buff_end
            && chunk_size <= true_remaining
            && true_remaining - chunk_size >= 12)
      {
         rpng->need_more = true;
         return false;
      }
      return false;
   }

   switch (rpng_read_chunk_header(buf, chunk_size))
   {
      case PNG_CHUNK_NOOP:
      default:
         break;

      case PNG_CHUNK_ERROR:
         return false;

      case PNG_CHUNK_IHDR:
         if (rpng->flags & (
                    RPNG_FLAG_HAS_IHDR 
                  | RPNG_FLAG_HAS_IDAT
                  | RPNG_FLAG_HAS_IEND))
            return false;

         if (chunk_size != 13)
            return false;

         buf                    += 4 + 4;

         rpng->ihdr.width        = rpng_dword_be(buf + 0);
         rpng->ihdr.height       = rpng_dword_be(buf + 4);
         rpng->ihdr.depth        = buf[8];
         rpng->ihdr.color_type   = buf[9];
         rpng->ihdr.compression  = buf[10];
         rpng->ihdr.filter       = buf[11];
         rpng->ihdr.interlace    = buf[12];

         /* Validate color_type + depth combination before any size
          * arithmetic; rpng_pass_geom's switch relies on color_type
          * being one of the five legal values. */
         if (!rpng_process_ihdr(&rpng->ihdr))
            return false;

         /* PNG only defines compression and filter method 0, and
          * interlace methods 0 (none) and 1 (Adam7).  In particular,
          * the decode path treats every non-zero interlace value as
          * Adam7 while the buffer setup only treats 1 as Adam7. */
         if (   rpng->ihdr.compression != 0
             || rpng->ihdr.filter      != 0
             || rpng->ihdr.interlace    > 1)
         {
#if defined(DEBUG) || defined(RPNG_TEST)
            fprintf(stderr, "[RPNG] Error in line %d.\n", __LINE__);
#endif
            return false;
         }

         if (rpng->ihdr.width == 0 || rpng->ihdr.height == 0)
            return false;

         /* Two independent size caps, both at 4 GiB:
          *
          *   1) Output buffer — rpng always decodes to ARGB32 regardless
          *      of the source depth, so the final buffer is always
          *      width * height * 4 bytes.
          *
          *   2) Intermediate inflate buffer — sized by rpng_pass_geom
          *      as (pitch + 1) * height.  For 8bpc RGBA this matches
          *      the output (~4 bytes/pixel), but for 16bpc RGBA it is
          *      2x (8 bytes/pixel), and palette/gray paths are smaller.
          *      A 30000x30000 16bpc-RGBA image passes the output cap
          *      (3.35 GiB) but needs a 7 GiB intermediate — reject it
          *      here rather than relying on malloc to fail downstream.
          *
          * Both caps use 64-bit arithmetic; the ULL literal keeps the
          * constant unambiguously 64-bit on LLP64 (Windows) where
          * unsigned long is 32-bit.  rpng_pass_geom's arithmetic is
          * itself size_t-wide after the prior widening commit, so the
          * pass_size returned here is trustworthy.
          *
          * On ILP32 platforms (e.g. 32-bit PPC / i686), size_t is 32-bit
          * and pass_size can never reach 2^32, so GCC warns that the
          * pass_size cap is always false.  Preprocessor-gate it on
          * 64-bit size_t; the output-size cap remains active on both
          * 32-bit and 64-bit (width*height*4 can overflow 32-bit even
          * when each factor is 32-bit). */
         {
            size_t pass_size = 0;
            if (rpng->ihdr.interlace == 1)
               pass_size = rpng_adam7_buf_size(&rpng->ihdr);
            else
               rpng_pass_geom(&rpng->ihdr, rpng->ihdr.width,
                              rpng->ihdr.height, NULL, NULL, &pass_size);
            if ((uint64_t)rpng->ihdr.width * rpng->ihdr.height
                     * sizeof(uint32_t) >= 0x100000000ULL
#if SIZE_MAX > 0xFFFFFFFFULL
                  || (uint64_t)pass_size >= 0x100000000ULL
#endif
               )
               return false;
         }

         rpng->flags   |= RPNG_FLAG_HAS_IHDR;
         break;

      case PNG_CHUNK_PLTE:
         {
            int i;
            unsigned entries = chunk_size / 3;

            if (entries > 256)
               return false;
            if (chunk_size % 3)
               return false;

            if (    !(rpng->flags & RPNG_FLAG_HAS_IHDR) 
                  || (rpng->flags & (
                        RPNG_FLAG_HAS_PLTE 
                      | RPNG_FLAG_HAS_IEND 
                      | RPNG_FLAG_HAS_IDAT
                      | RPNG_FLAG_HAS_TRNS)))
               return false;

            buf += 8;

            for (i = 0; i < (int)entries; i++)
            {
               uint32_t r       = buf[3 * i + 0];
               uint32_t g       = buf[3 * i + 1];
               uint32_t b       = buf[3 * i + 2];
               rpng->palette[i] = (r << 16) | (g << 8) | (b << 0) | (0xffu << 24);
            }

            rpng->flags        |= RPNG_FLAG_HAS_PLTE;
         }
         break;

      case PNG_CHUNK_tRNS:
         if (rpng->flags & RPNG_FLAG_HAS_IDAT)
            return false;

         if (rpng->ihdr.color_type == PNG_IHDR_COLOR_PLT)
         {
            int i;
            uint32_t *palette;
            /* we should compare with the number of palette entries */
            if (chunk_size > 256)
               return false;

            buf    += 8;
            palette = rpng->palette;

            for (i = 0; i < (int)chunk_size; i++, buf++, palette++)
               *palette = (*palette & 0x00ffffff) | (unsigned)*buf << 24;
         }
         else if (rpng->ihdr.color_type == PNG_IHDR_COLOR_GRAY
               && chunk_size == 2)
         {
            rpng->trns_key[0]   = rpng_word_be(buf + 8);
            rpng->flags        |= RPNG_FLAG_TRNS_KEY;
         }
         else if (rpng->ihdr.color_type == PNG_IHDR_COLOR_RGB
               && chunk_size == 6)
         {
            rpng->trns_key[0]   = rpng_word_be(buf + 8);
            rpng->trns_key[1]   = rpng_word_be(buf + 10);
            rpng->trns_key[2]   = rpng_word_be(buf + 12);
            rpng->flags        |= RPNG_FLAG_TRNS_KEY;
         }

         rpng->flags         |= RPNG_FLAG_HAS_TRNS;
         break;

      case PNG_CHUNK_cICP:
         /* Coding-independent code points: 4-byte payload
          * (primaries, transfer, matrix, full-range flag). Must
          * precede IDAT. Ignore malformed sizes rather than failing
          * the whole decode over an ancillary chunk. */
         if (!(rpng->flags & RPNG_FLAG_HAS_IDAT) && chunk_size == 4)
         {
            buf += 8;
            rpng->hdr.colour_primaries      = buf[0];
            rpng->hdr.transfer_function     = buf[1];
            rpng->hdr.matrix_coefficients   = buf[2];
            rpng->hdr.video_full_range_flag = buf[3];
            rpng->flags |= RPNG_FLAG_HAS_HDR;
            rpng->colour |= RPNG_COLOUR_CICP;
         }
         break;

      case PNG_CHUNK_cLLI:
         /* Content light level: MaxCLL, MaxFALL as 4-byte unsigned
          * integers in units of 0.0001 cd/m^2. */
         if (!(rpng->flags & RPNG_FLAG_HAS_IDAT) && chunk_size == 8)
         {
            buf += 8;
            rpng->hdr.max_cll  = (float)rpng_dword_be(buf + 0) / 10000.0f;
            rpng->hdr.max_fall = (float)rpng_dword_be(buf + 4) / 10000.0f;
            rpng->flags |= RPNG_FLAG_HAS_HDR;
         }
         break;

      case PNG_CHUNK_mDCV:
         /* Mastering display colour volume: R,G,B then white
          * chromaticity pairs (2-byte, units of 0.00002), then max
          * and min luminance (4-byte, units of 0.0001 cd/m^2). */
         if (!(rpng->flags & RPNG_FLAG_HAS_IDAT) && chunk_size == 24)
         {
            int c;
            buf += 8;
            for (c = 0; c < 3; c++)
            {
               rpng->hdr.primary_chromaticity[c][0] =
                  (float)rpng_word_be(buf + c * 4 + 0) / 50000.0f;
               rpng->hdr.primary_chromaticity[c][1] =
                  (float)rpng_word_be(buf + c * 4 + 2) / 50000.0f;
            }
            rpng->hdr.white_point[0] = (float)rpng_word_be(buf + 12) / 50000.0f;
            rpng->hdr.white_point[1] = (float)rpng_word_be(buf + 14) / 50000.0f;
            rpng->hdr.max_luminance  = (float)rpng_dword_be(buf + 16) / 10000.0f;
            rpng->hdr.min_luminance  = (float)rpng_dword_be(buf + 20) / 10000.0f;
            rpng->hdr.write_mdcv     = 1;
            rpng->flags |= RPNG_FLAG_HAS_HDR;
         }
         break;

      /* The colour chunks: noted before IDAT, malformed ones ignored */
      case PNG_CHUNK_gAMA:
         if (!(rpng->flags & RPNG_FLAG_HAS_IDAT) && chunk_size == 4)
         {
            rpng->gama    = rpng_dword_be(buf + 8);
            rpng->colour |= RPNG_COLOUR_GAMA;
         }
         break;

      case PNG_CHUNK_cHRM:
         if (!(rpng->flags & RPNG_FLAG_HAS_IDAT) && chunk_size == 32)
         {
            int c;
            for (c = 0; c < 8; c++)
               rpng->chrm[c] = rpng_dword_be(buf + 8 + c * 4);
            rpng->colour |= RPNG_COLOUR_CHRM;
         }
         break;

      case PNG_CHUNK_sRGB:
         if (!(rpng->flags & RPNG_FLAG_HAS_IDAT))
            rpng->colour |= RPNG_COLOUR_SRGB;
         break;

      case PNG_CHUNK_iCCP:
         if (!(rpng->flags & RPNG_FLAG_HAS_IDAT) && chunk_size >= 3)
         {
            rpng->iccp     = buf + 8;
            rpng->iccp_len = chunk_size;
            rpng->colour  |= RPNG_COLOUR_ICCP;
         }
         break;

      case PNG_CHUNK_IDAT:
         if (!rpng_can_read_idat(rpng))
            return false;

         buf += 8;

         /* Zero-length IDAT chunks are legal; they contribute no
          * payload, so no span - the HAS_IDAT flag alone records
          * them. */
         if (chunk_size)
         {
            if (!rpng_idat_append_span(&rpng->idat_buf,
                  (size_t)(buf - rpng->buff_start), chunk_size, true))
               return false;
         }

         rpng->flags         |= RPNG_FLAG_HAS_IDAT;
         break;

      case PNG_CHUNK_IEND:
         if ((rpng->flags & (RPNG_FLAG_HAS_IHDR | RPNG_FLAG_HAS_IDAT)) != (RPNG_FLAG_HAS_IHDR | RPNG_FLAG_HAS_IDAT))
            return false;

         rpng->flags         |= RPNG_FLAG_HAS_IEND;
         return false;
   }

   /* chunk_size + 12 is a uint32_t + int, promoted to uint32_t,
    * which wraps for chunk_size near UINT32_MAX.  The
    * per-chunk-size overflow guard at the top of this function
    * already rejects values that large, but keep the arithmetic
    * explicit in size_t here so readers (and future callers who
    * might loosen that guard) don't trip the wrap. */
   rpng->buff_data += (size_t)chunk_size + 12;

   /* Check whether data buffer pointer is valid */
   if (rpng->buff_data > rpng->buff_end)
      return false;
   return true;
}

/* The rows the last step made, to rpng_set_rows's caller in byte
 * order. Direct unfiltering still needs its previous row. */
static void rpng_rows_flush(rpng_t *rpng)
{
   struct rpng_process *p = rpng->process;
   size_t   w             = rpng->ihdr.width;
   unsigned y;

   if (p->h == rpng->rows_next)
      return;
   for (y = rpng->rows_next; y < p->h; y++)
   {
      uint32_t *row;
      if (!p->out_stride)
      {
         row = p->out_cursor;
         p->out_cursor = p->rows_out;
         p->rows_out = row;
      }
      else
         row = rpng->rows_buf + (size_t)(y - rpng->rows_next) * w;
#ifdef MSB_FIRST
      size_t x;
      for (x = 0; x < w; x++)
      {
         uint32_t v = row[x];
         row[x] = (v >> 24) | ((v >> 8) & 0xFF00u)
                | ((v << 8) & 0xFF0000u) | (v << 24);
      }
#endif
      if (rpng->rows->done)
         rpng->rows->done(rpng->rows->user, y, (const uint8_t*)row);
   }
   rpng->rows_next = p->h;
   if (p->out_stride)
      p->out_cursor = rpng->rows_buf;
}

bool rpng_set_rows(rpng_t *rpng, const struct rpng_out_rows *rows)
{
   if (!rpng || rpng->process)
      return false;
   rpng->rows = rows;
   return true;
}

/* iCCP's profile comes out whole within this or is not used: the
 * matrix/TRC profiles image_cms takes are a few KiB */
#define RPNG_ICC_MAX 65536

/* The transform from the image's colour chunks to sRGB, by the PNG
 * order of precedence (cICP, iCCP, sRGB, then cHRM and gAMA); NULL
 * when there is nothing to change or a chunk cannot be used */
static image_cms_t *rpng_cms_new(rpng_t *rpng)
{
   struct image_cms_space sp;
   bool     gray  = !(rpng->ihdr.color_type & PNG_IHDR_COLOR_RGB);
   unsigned flags = (     rpng->want_10bit && rpng->ihdr.depth == 16
                       && rpng->ihdr.color_type == PNG_IHDR_COLOR_RGB)
                  ? IMAGE_CMS_10BIT : 0;

   if (rpng->colour & (RPNG_COLOUR_CICP | RPNG_COLOUR_SRGB))
      return NULL;
   image_cms_space_srgb(&sp);

   if (rpng->colour & RPNG_COLOUR_ICCP)
   {
      /* Name, its 0, method 0, then the zlib stream; inflated once
       * into a buffer the curves are read from until the tables are
       * made, then let go */
      const struct trans_stream_backend *be =
         trans_stream_get_zlib_inflate_backend();
      const uint8_t *p   = rpng->iccp;
      const uint8_t *end = rpng->iccp + rpng->iccp_len;
      image_cms_t   *cms = NULL;
      /* ICC curves point into the profile until table construction ends.
       * Keep the aligned curve workspace after the profile in a batch. */
      struct rpng_pool *pool = rpng->pool && rpng->pool->reuse_decoder
            ? rpng->pool : NULL;
      size_t minimum = RPNG_ICC_MAX + (pool ? 3 * 256 * sizeof(double) : 0);
      size_t size = minimum;
      uint8_t       *icc;
      void          *st;
      uint32_t       rd  = 0, wn = 0;
      enum trans_stream_error err = TRANS_STREAM_ERROR_OTHER;

      while (p < end && *p)
         p++;
      if (end - p < 3 || p[1] != 0)
         return NULL;
      p += 2;
      if (!be || !be->stream_new)
         return NULL;
      st = rpng_pool_take_stream(rpng, pool, be);
      if (!st && !(st = be->stream_new()))
         return NULL;
      /* Profile conversion ends before the first image scanline.
       * Plain RGB always needs a separate ring, so size it once for
       * both stages. Other layouts may decode directly into output. */
      if (pool && !rpng->ihdr.interlace
            && rpng->ihdr.color_type == PNG_IHDR_COLOR_RGB)
      {
         size_t total, ring;
         rpng_pass_geom(&rpng->ihdr, rpng->ihdr.width, rpng->ihdr.height,
               NULL, NULL, &total);
         ring = rpng_ring_bytes(&rpng->ihdr, total);
         if (ring > size && ring <= 3 * RPNG_INFLATE_SLICE)
            size = ring;
      }
      icc = rpng_take_ring(pool, &size);
      if (!icc && size > minimum)
      {
         size = minimum;
         icc = rpng_take_ring(pool, &size);
      }
      if (icc)
      {
         be->set_in(st, p, (uint32_t)(end - p));
         be->set_out(st, icc, RPNG_ICC_MAX);
         if (     be->trans(st, true, &rd, &wn, &err)
               && err == TRANS_STREAM_ERROR_NONE
               && image_cms_icc_is_gray(icc, wn) == gray
               && image_cms_space_from_icc(&sp, icc, wn))
            cms = image_cms_new_with_scratch(&sp, flags,
                  pool ? (double (*)[256])(icc + RPNG_ICC_MAX) : NULL);
         rpng_pool_give(pool, RPNG_POOL_RING, icc, size);
      }
      rpng_pool_give_stream(rpng, pool, be, st);
      return cms;
   }

   if (rpng->colour & RPNG_COLOUR_CHRM && !gray)
   {
      double xy[8];
      int    c;
      for (c = 0; c < 8; c++)
         xy[c] = rpng->chrm[c] / 100000.0;
      if (!image_cms_space_set_primaries(&sp, xy))
         return NULL;
   }
   /* gAMA holds the encoding exponent; a missing one with cHRM is
    * sRGB's curve */
   if (rpng->colour & RPNG_COLOUR_GAMA && rpng->gama)
      image_cms_space_set_gamma(&sp, 100000.0 / rpng->gama);
   if (!(rpng->colour & (RPNG_COLOUR_GAMA | RPNG_COLOUR_CHRM)))
      return NULL;
   return image_cms_new(&sp, flags);
}

image_cms_t *rpng_cms_from_png(const uint8_t *buf, size_t len)
{
   image_cms_t *cms = NULL;
   rpng_t      *r   = rpng_alloc();
   if (r && rpng_set_buf_ptr(r, (void*)buf, len) && rpng_start(r))
   {
      while (!(r->flags & RPNG_FLAG_HAS_IDAT) && rpng_iterate_image(r))
         ;
      if (r->colour)
         cms = rpng_cms_new(r);
   }
   rpng_free(r);
   return cms;
}

void rpng_lend_cms(rpng_t *rpng, const image_cms_t *cms)
{
   if (rpng && !rpng->process)
      rpng->cms_lent = cms;
}

/* Fragmented input can leave one row ready just before its partner.
 * Wait only when both rows fit contiguously without recycling a
 * held predecessor, and their known filter tags agree. */
static INLINE bool rpng_pair_incomplete(const struct rpng_process *p,
      size_t ready, size_t line)
{
#if defined(RPNG_HAVE_PAIR_KERNELS)
   if (p->avail_out && line <= (p->ring_size - p->held) / 2
         && ready < 2 * line
         && p->ring_size - (size_t)(p->inflate_buf - p->inflate_base) >= 2 * line)
   {
      unsigned filter = p->inflate_buf[0];
      return p->h && (filter == PNG_FILTER_AVERAGE || filter == PNG_FILTER_PAETH)
         && (ready == line || p->inflate_buf[line] == filter);
   }
#else
   (void)p;
   (void)ready;
   (void)line;
#endif
   return false;
}

int rpng_process_image(rpng_t *rpng,
      void **_data, size_t len, unsigned *width, unsigned *height,
      bool supports_rgba)
{
   uint32_t **data = (uint32_t**)_data;

   rpng->supports_rgba = supports_rgba;

   if (!rpng->process)
   {
      struct rpng_process *process;

      /* The colour space once, on the palette (still ARGB here) where
       * there is one, else kept for the rows */
      const image_cms_t *cms = rpng->raw_colour ? NULL : rpng->cms_lent;
      if (!cms && rpng->colour && !rpng->raw_colour && !rpng->cms)
         cms = rpng->cms = rpng_cms_new(rpng);
      if (cms && (rpng->flags & RPNG_FLAG_HAS_PLTE))
      {
         image_cms_row(cms, rpng->palette, 256, false);
         image_cms_free(rpng->cms);
         rpng->cms = NULL;
         cms       = NULL;
      }

      /* Pre-swizzle palette entries for ABGR output.
       * The palette was assembled as ARGB during PLTE chunk parsing;
       * for supports_rgba we need ABGR. Swap R↔B once here (max 256
       * entries) instead of per-pixel in the copy_line_plt path.
       * Done inside the !process guard so it runs exactly once. */
      if (supports_rgba && (rpng->flags & RPNG_FLAG_HAS_PLTE))
      {
         int pi;
         for (pi = 0; pi < 256; pi++)
         {
            uint32_t c  = rpng->palette[pi];
            rpng->palette[pi] = (c & 0xFF00FF00u)
                               | ((c & 0x00FF0000u) >> 16)
                               | ((c & 0x000000FFu) << 16);
         }
      }

      process = rpng_process_init(rpng, cms);

      if (!process)
         goto error;

      rpng->process = process;
      rpng->process->want_10bit    = rpng->want_10bit;
      return IMAGE_PROCESS_NEXT;
   }

   /* Interleaved decode: inflate is demand-driven.  A slice is only
    * pulled when the next scanline cannot yet be filtered, so consumption tracks
    * production and each slice is unfiltered while still cache-warm
    * rather than re-read cold after a whole-image inflate pass. */
   if (!(rpng->process->flags & RPNG_PROCESS_FLAG_OUTPUT_INITIALIZED))
   {
      if (rpng_load_image_argb_process_output_init(rpng, data) == -1)
         goto error;
   }

   *width  = rpng->ihdr.width;
   *height = rpng->ihdr.height;

   if (rpng->ihdr.interlace && rpng->process)
   {
      int ret;
      rpng->process->flags &= ~RPNG_PROCESS_FLAG_FILTER_STARVED;
      ret = rpng_reverse_filter_adam7(data, &rpng->ihdr, rpng->process);
      if (rpng->rows && rpng->process->half)
      {
         if (ret == IMAGE_PROCESS_END)
         {
            /* the even rows no odd row followed: the last, of an odd
             * height (all of a one-row image, with no pass 7) */
            unsigned r;
            for (r = rpng->rows_next; r < (rpng->ihdr.height + 1) / 2; r++)
               rpng_rows_even_out(rpng, r, rpng->rows_buf);
         }
         if (ret != IMAGE_PROCESS_NEXT)
         {
            rpng->process->half = NULL;
            rpng->rows_buf = NULL;
            rpng->rows      = NULL;  /* the image is done, or failed */
         }
      }
      if (   (rpng->process->flags & RPNG_PROCESS_FLAG_FILTER_STARVED)
          && !(rpng->process->flags & RPNG_PROCESS_FLAG_INFLATE_INITIALIZED))
      {
         if (rpng_load_image_argb_process_inflate_init(rpng, data) == -1)
            goto error;
      }
      return ret;
   }

   /* A held row is already unfiltered and only protects its ring
    * slot. Count the raw rows still available to the filter. */
   if (!(rpng->process->flags & RPNG_PROCESS_FLAG_INFLATE_INITIALIZED))
   {
      struct rpng_process *p = rpng->process;
      size_t line = (size_t)p->pitch + 1;
      size_t ready = p->total_out - p->restore_buf_size - p->held;
      bool streaming = !rpng->rows && !rpng->idat_base
         && !(rpng->flags & RPNG_FLAG_HAS_IEND);
      if (ready < line || rpng_history_pending(&rpng->ihdr, p, ready)
            || (streaming && p->avail_in && rpng_pair_incomplete(p, ready, line)))
      {
         if (rpng_load_image_argb_process_inflate_init(rpng, data) == -1)
            goto error;
         ready = p->total_out - p->restore_buf_size - p->held;
         if (ready < line || rpng_history_pending(&rpng->ihdr, p, ready))
            return IMAGE_PROCESS_NEXT;
         if (streaming && !p->avail_in && rpng_pair_incomplete(p, ready, line))
            return IMAGE_PROCESS_NEXT;
      }
   }

   /* Indexed images already have their output palette. Expand a
    * bounded run of unfiltered rows directly from the inflate ring.
    * Row callbacks and interlaced passes keep their own pacing. */
   if (!rpng->rows && rpng->ihdr.color_type == PNG_IHDR_COLOR_PLT
         && rpng->ihdr.depth == 8 && !rpng->process->cms)
   {
      struct rpng_process *p = rpng->process;
      size_t line = (size_t)p->pitch + 1;
      size_t available = p->total_out - p->restore_buf_size - p->held;
      uint8_t *src = p->inflate_buf;
      uint32_t *dst = p->out_cursor;
      size_t contiguous = p->ring_size - (size_t)(src - p->inflate_base);
      unsigned count = 0;
      if (available > contiguous)
         available = contiguous;
      /* Bound the output per step even on wide images. */
      if (available > RPNG_INFLATE_SLICE / sizeof(*dst))
         available = RPNG_INFLATE_SLICE / sizeof(*dst);
      while (count < 16 && count < rpng->ihdr.height - p->h
            && available >= line && *src == PNG_FILTER_NONE)
      {
#if defined(RPNG_AVX2)
         if (p->avx2 && rpng->ihdr.width >= 32)
            rpng_palette_avx2(dst, src + 1, rpng->ihdr.width, p->palette);
         else
#endif
            rpng_reverse_filter_copy_line_plt(dst, src + 1,
                  rpng->ihdr.width, 8, p->palette);
         dst += p->out_stride;
         src += line;
         available -= line;
         count++;
      }
      if (count)
      {
         /* Retain only the last row for a possible filtered successor. */
         p->prev_line = src - p->pitch;
         p->restore_buf_size += p->held + (count - 1) * line;
         p->held = line;
         p->h += count;
         p->out_cursor = dst;
         p->inflate_buf = src;
         if (p->ring_size < p->inflate_buf_size
               && src == p->inflate_base + p->ring_size)
            p->inflate_buf = p->inflate_base;
         return IMAGE_PROCESS_NEXT;
      }
   }

   {
      int ret = rpng_reverse_filter_regular_iterate(&rpng->ihdr,
            rpng->process);
      if (rpng->rows)
      {
         if (ret == IMAGE_PROCESS_NEXT)
            rpng_rows_flush(rpng);
         else
            rpng->rows = NULL;  /* the image is done, or failed */
      }
      return ret;
   }

error:
   if (rpng->process)
   {
      /* An externally abandoned decode (cancelled task) can be torn
       * down at any machine state: the per-pass output, the scanline
       * buffers and the inflate window may all still be live here. */
      rpng_process_give_back(rpng->process);
      if (rpng->process->stream)
         rpng_pool_give_stream(rpng, rpng->process->pool,
               rpng->process->stream_backend, rpng->process->stream);
      memset(&rpng->state, 0, sizeof(rpng->state));
      rpng->process = NULL;
   }
   return IMAGE_PROCESS_ERROR;
}

/* Streaming inputs replace one consumed span at a time. Keep the
 * descriptor in place across refills, including APNG slices. */
static INLINE bool rpng_refill(rpng_t *r, size_t off, uint32_t size)
{
   struct idat_spans *sp = &r->idat_buf;
   sp->n = 0;
   if (!rpng_idat_append_span(sp, off, size, false))
      return false;
   if (r->process)
   {
      r->process->span_idx = r->process->span_pos = 0;
      r->process->avail_in = size;
   }
   return true;
}

/* Interleave the ordinary chunk parser and pixel decoder. Only one
 * borrowed IDAT span is live, even when a chunk crosses many refills.
 * The file cursor points just beyond that span, the inflater's cursor
 * within it determines which pages may be released. */
int rpng_stream_step(rpng_t *r, void **pixels, unsigned *width,
      unsigned *height, bool rgba)
{
   struct rpng_process *p;
   size_t len, available;
   int ret;
   if (!r || !r->buff_start || !pixels || !width || !height)
      return IMAGE_PROCESS_ERROR;
   p = r->process;
   len = (size_t)(r->buff_end - r->buff_start) + 1;
   if (r->flags & RPNG_FLAG_HAS_IEND)
   {
      if (r->pixels_done)
         return IMAGE_PROCESS_END;
      goto process;
   }
   if (!r->pixels_done && p && p->avail_in)
      goto process;

   available = r->buff_data <= r->avail_end
         ? (size_t)(r->avail_end - r->buff_data) + 1 : 0;
   if (!r->idat_left)
   {
      uint8_t *at = r->buff_data;
      uint32_t size;
      enum png_chunk_type type;
      if (available < 8) goto wait;
      size = rpng_dword_be(at);
      if (r->buff_end - at < 11 || size > (size_t)(r->buff_end - at) - 11)
         return IMAGE_PROCESS_ERROR;
      type = rpng_read_chunk_header(at, size);
      if (type == PNG_CHUNK_NOOP)
      {
         /* A still never reads fdAT or other ignored bodies. Advance
          * the parser without keeping those pages through the refill. */
         if (!(r->flags & RPNG_FLAG_HAS_IDAT) && !memcmp(at + 4, "acTL", 4))
            r->saw_actl = true;
         r->buff_data += (size_t)size + 12;
         return IMAGE_PROCESS_NEXT;
      }
      if (type != PNG_CHUNK_IDAT)
      {
         if (rpng_iterate_image(r) || rpng_is_valid(r))
            return IMAGE_PROCESS_NEXT;
         return r->need_more ? IMAGE_PROCESS_WAIT : IMAGE_PROCESS_ERROR;
      }
      if (!rpng_can_read_idat(r)) return IMAGE_PROCESS_ERROR;
      r->idat_left = size;
      r->flags |= RPNG_FLAG_HAS_IDAT;
      r->buff_data += 8;
      available -= 8;
      if (!r->idat_left)
      {
         r->buff_data += 4;
         return IMAGE_PROCESS_NEXT;
      }
   }
   if (!available) goto wait;
   if (available > r->idat_left) available = r->idat_left;
   if (!r->pixels_done && !rpng_refill(r,
            (size_t)(r->buff_data - r->buff_start), (uint32_t)available))
      return IMAGE_PROCESS_ERROR;
   r->buff_data += available;
   r->idat_left -= (uint32_t)available;
   if (!r->idat_left) r->buff_data += 4; /* CRC, as in the chunk walk */
   if (r->pixels_done)
      return IMAGE_PROCESS_NEXT;

process:
   /* Consume a fresh span in this step. When it drains at the
    * resident frontier, request more input without an empty step. */
   ret = rpng_process_image(r, pixels, len, width, height, rgba);
   if (ret == IMAGE_PROCESS_END)
   {
      r->pixels_done = true;
      if (!(r->flags & RPNG_FLAG_HAS_IEND))
         return IMAGE_PROCESS_NEXT;
   }
   if (ret == IMAGE_PROCESS_NEXT && p && !p->avail_in
         && r->buff_data > r->avail_end && r->avail_end < r->buff_end
         && !(r->flags & RPNG_FLAG_HAS_IEND))
      return IMAGE_PROCESS_WAIT;
   return ret;
wait:
   return r->avail_end < r->buff_end ? IMAGE_PROCESS_WAIT : IMAGE_PROCESS_ERROR;
}

size_t rpng_stream_consumed(const rpng_t *r)
{
   /* Colour setup can still borrow iCCP until the first process step. */
   if (!r || !r->buff_start) return 0;
   if (!r->process && r->iccp)
      return (size_t)(r->iccp - r->buff_start);
   if (!r->pixels_done && r->process && r->process->avail_in)
      return r->idat_buf.v[0].off + r->process->span_pos;
   if (r->buff_data > r->avail_end)
      return (size_t)(r->avail_end - r->buff_start) + 1;
   return (size_t)(r->buff_data - r->buff_start);
}

int rpng_stream_apng(const rpng_t *r)
{
   return r && (r->flags & RPNG_FLAG_HAS_IEND) ? (int)r->saw_actl : -1;
}

void rpng_free(rpng_t *rpng)
{
   if (!rpng)
      return;

   image_cms_free(rpng->cms);

   if (rpng->idat_buf.v != rpng->idat_buf.first)
      free(rpng->idat_buf.v);
   if (rpng->process)
   {
      /* An externally abandoned decode (cancelled task) is torn down
       * here at an arbitrary machine state: the per-pass output and
       * the inflate window may still be live. */
      rpng_process_give_back(rpng->process);
      if (rpng->process->stream)
      {
         if (   rpng->process->stream_backend 
             && rpng->process->stream_backend->stream_free)
            rpng_pool_give_stream(rpng, rpng->process->pool,
                  rpng->process->stream_backend, rpng->process->stream);
         else
            free(rpng->process->stream);
      }
   }

   if (rpng->pool && rpng->pool->reuse_decoder && !rpng->pool->idle)
   {
      rpng->pool->idle = rpng;
      return;
   }
#ifdef RPNG_WORKER_POOL
   if (!rpng->owned_stream && rpng_worker_pool && !rpng_worker_pool->idle)
   {
      rpng_worker_pool->idle = rpng;
      return;
   }
#endif
   rpng_release_decoder(rpng);
}

/* APNG supplies the chunk boundaries. Drain each borrowed slice before
 * replacing its descriptor, preserving filter state and inflate history. */
int rpng_process_slice(rpng_t *r, const uint8_t *base, size_t off,
      uint32_t size, bool final, void **pixels, bool rgba)
{
   unsigned w, h;
   if (r->pixels_done)
      return IMAGE_PROCESS_END;
   if (size)
   {
      r->idat_base  = base;
      if (!rpng_refill(r, off, size))
         return IMAGE_PROCESS_ERROR;
   }
   else if (!r->process)
      return IMAGE_PROCESS_ERROR;

   while (final || !r->process || r->process->avail_in ||
         !r->process->avail_out ||
         (r->process->flags & RPNG_PROCESS_FLAG_INFLATE_INITIALIZED))
   {
      int ret = rpng_process_image(r, pixels,
            (size_t)(r->buff_end - r->buff_start) + 1, &w, &h, rgba);
      if (ret == IMAGE_PROCESS_END)
         r->pixels_done = true;
      if (ret != IMAGE_PROCESS_NEXT)
         return ret;
   }
   return IMAGE_PROCESS_WAIT;
}

/* The compressed image data, given as payload spans of another buffer
 * instead of IDAT chunks in this one.  For APNG: each frame is decoded
 * as a PNG made of the file's IHDR (with the frame's size), PLTE and
 * tRNS, an empty IDAT and an IEND, with the frame's IDAT/fdAT payloads
 * added here where they lie in the animation, rather than copied into
 * that PNG.  Called after the chunk walk has finished and before the
 * first rpng_process_image; the buffer must outlive the decode.  The
 * same span limits as file IDAT chunks apply. */
bool rpng_add_idat_spans(rpng_t *rpng, const uint8_t *base,
      const struct rpng_ext_span *v, int n)
{
   int i;
   if (!rpng || !base || rpng->process
         || (rpng->idat_buf.n && rpng->idat_base != base))
      return false;
   rpng->idat_base = base;
   for (i = 0; i < n; i++)
   {
      if (v[i].len != (uint32_t)v[i].len)
         return false;
      if (v[i].len && !rpng_idat_append_span(&rpng->idat_buf,
               v[i].off, (uint32_t)v[i].len, false))
         return false;
   }
   return true;
}

bool rpng_start(rpng_t *rpng)
{
   if (!rpng)
      return false;

   /* Check whether reading the header will overflow
    * the data buffer */
   if (rpng->buff_end - rpng->buff_data < 8)
      return false;

   if (memcmp(rpng->buff_data, png_magic, sizeof(png_magic)) != 0)
      return false;

   rpng->buff_data += 8;

   return true;
}

/* Prefix early-start gate: return true once the resident bytes contain
 * the 8-byte signature and the whole IHDR chunk, so the chunk walk can
 * begin (it parses IHDR before anything else, then gathers IDAT with
 * per-chunk need_more waits as the read progresses).  IHDR is a fixed
 * 13-byte payload: signature (8) + length (4) + "IHDR" (4) + data (13)
 * + CRC (4) = 33 bytes.  No allocation, no decode. */
bool rpng_header_ready(const uint8_t *data, size_t len)
{
   if (!data || len < 33)
      return false;
   if (memcmp(data, png_magic, sizeof(png_magic)) != 0)
      return false;
   /* Bytes 12..15 are the chunk type of the first chunk after the
    * signature; per spec it must be IHDR. */
   if (memcmp(data + 12, "IHDR", 4) != 0)
      return false;
   return true;
}

/**
 * rpng_is_valid:
 *
 * Check if @rpng is a valid PNG image.
 * Must contain an IHDR chunk, one or more IDAT
 * chunks, and an IEND chunk.
 *
 * Leaf function.
 *
 * @return true if it's a valid PNG image, otherwise false.
 **/
bool rpng_is_valid(rpng_t *rpng)
{
   const uint8_t valid_mask = RPNG_FLAG_HAS_IHDR
                            | RPNG_FLAG_HAS_IDAT
                            | RPNG_FLAG_HAS_IEND;
   return (rpng && ((rpng->flags & valid_mask) == valid_mask));
}

bool rpng_get_hdr_metadata(rpng_t *rpng, struct rpng_hdr_metadata *out)
{
   if (!rpng || !out || !(rpng->flags & RPNG_FLAG_HAS_HDR))
      return false;
   *out = rpng->hdr;
   return true;
}

void rpng_set_want_10bit(rpng_t *rpng, int want)
{
   if (rpng)
      rpng->want_10bit = (want != 0);
}

void rpng_set_raw_colour(rpng_t *rpng, bool raw)
{
   if (rpng && !rpng->process)
      rpng->raw_colour = raw;
}

bool rpng_is_10bit(const rpng_t *rpng)
{
   /* True only when 10-bit output was requested and the source is a 16-bit
    * RGB image, i.e. the decode actually produced packed XRGB2101010. Only
    * the RGB (colour type 2) path packs 10-bit; 16-bit RGBA still narrows to
    * 8-bit, so it must not report 10-bit here. */
   return rpng
      && rpng->want_10bit
      && (rpng->flags & RPNG_FLAG_HAS_IHDR)
      && rpng->ihdr.depth == 16
      && rpng->ihdr.color_type == PNG_IHDR_COLOR_RGB;
}

bool rpng_set_buf_ptr(rpng_t *rpng, void *data, size_t len)
{
   if (!rpng || (len < 1))
      return false;

   rpng->buff_data = (uint8_t*)data;
   rpng->buff_start = rpng->buff_data;
   rpng->buff_end  = rpng->buff_data + (len - 1);
   /* Default: the whole buffer is resident.  A prefix-feeding caller
    * lowers the frontier with rpng_set_avail after this. */
   rpng->avail_end = rpng->buff_end;
   rpng->need_more = false;

   return true;
}

/* Prefix decoding: declare how many bytes from buff_data are actually
 * resident.  'avail' is a byte count; the frontier is clamped to the
 * true buffer end and only ever advances.  While the frontier is below
 * buff_end, rpng_iterate_image treats a chunk that reaches past it as
 * "need more" (rpng_need_more() returns true) rather than end-of-file,
 * so a caller feeding a growing read can retry.  With avail == full
 * length (the default) the walk is exactly the classic whole-buffer
 * one. */
void rpng_set_avail(rpng_t *rpng, size_t avail)
{
   uint8_t *front;
   size_t   full;
   if (!rpng || !rpng->buff_start || !rpng->buff_end)
      return;
   /* Clamp in the size domain first: a caller signalling "whole buffer
    * resident" passes (size_t)-1, and buff_start + (avail - 1) would
    * overflow the pointer (UB) before the buff_end clamp below could
    * catch it.  full = total length = (buff_end - buff_start) + 1. */
   full = (size_t)(rpng->buff_end - rpng->buff_start) + 1;
   if (avail > full)
      avail = full;
   if (avail == 0)   /* nothing resident yet: keep the frontier unset */
      return;
   /* Anchor on buff_start (the fixed buffer base captured at
    * set_buf_ptr): buff_data advances as chunks are consumed, so
    * deriving the frontier from it would place the wall 'avail' bytes
    * past the CURSOR instead of past the start. */
   front = rpng->buff_start + avail - 1;
   if (front > rpng->buff_end)
      front = rpng->buff_end;
   /* The default frontier is the whole buffer (for callers that never
    * feed a prefix).  The first set_avail switches to caller-driven
    * mode and sets the frontier absolutely - it is lower than the
    * default - after which it is strictly monotonic. */
   if (!(rpng->flags & RPNG_FLAG_AVAIL_SET))
   {
      rpng->flags    |= RPNG_FLAG_AVAIL_SET;
      rpng->avail_end = front;
   }
   else if (front > rpng->avail_end)
      rpng->avail_end = front;
}

/* True when the last rpng_iterate_image stopped because a chunk lay
 * past the resident frontier (not EOF, not malformed): raise the
 * frontier with rpng_set_avail and iterate again. */
bool rpng_need_more(const rpng_t *rpng)
{
   return rpng ? rpng->need_more : false;
}

bool rpng_get_info(const rpng_t *rpng, struct rpng_info *info)
{
   if (!rpng || !(rpng->flags & RPNG_FLAG_HAS_IHDR))
      return false;
   info->width      = rpng->ihdr.width;
   info->height     = rpng->ihdr.height;
   info->depth      = rpng->ihdr.depth;
   info->color_type = rpng->ihdr.color_type;
   info->interlace  = rpng->ihdr.interlace;
   info->has_trns   = (rpng->flags & RPNG_FLAG_HAS_TRNS) ? 1 : 0;
   return true;
}

bool rpng_set_output(rpng_t *rpng, uint32_t *dst, size_t stride)
{
   if (!rpng || rpng->process || !(rpng->flags & RPNG_FLAG_HAS_IHDR))
      return false;
   if (dst && stride < rpng->ihdr.width)
      return false;
   rpng->out_dst        = dst;
   rpng->out_dst_stride = stride;
   return true;
}

rpng_t *rpng_alloc_pooled(struct rpng_pool *pool)
{
   rpng_t *rpng = pool->idle;
   pool->idle = NULL;
   pool->reuse_decoder = true;
   if (rpng)
   {
      void *stream = rpng->owned_stream;
      memset(rpng, 0, sizeof(*rpng));
      rpng->owned_stream = stream;
   }
#if !defined(HAVE_ZLIB) || !HAVE_ZLIB
   else if (!pool->stream
         && trans_stream_get_zlib_inflate_backend() == &deflate_inflate_backend)
   {
      void *tail = NULL;
      void *stream = trans_stream_inflate_with_tail(sizeof(*rpng), &tail);
      if (stream)
      {
         rpng = (rpng_t*)tail;
         memset(rpng, 0, sizeof(*rpng));
         rpng->owned_stream = stream;
      }
   }
#endif
   if (!rpng)
      rpng = rpng_alloc();
   rpng_set_pool(rpng, pool);
   return rpng;
}

rpng_t *rpng_alloc(void)
{
#ifdef RPNG_WORKER_POOL
   if (rpng_worker_pool && rpng_worker_pool->idle)
   {
      rpng_t *rpng = rpng_worker_pool->idle;
      rpng_worker_pool->idle = NULL;
      memset(rpng, 0, sizeof(*rpng));
      return rpng;
   }
#endif
   return (rpng_t*)calloc(1, sizeof(rpng_t));
}
