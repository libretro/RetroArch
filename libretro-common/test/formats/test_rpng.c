/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (test_rpng.c).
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

/* Regression coverage for rpng_process_ihdr's dimension and
 * size guards.
 *
 * The picture is two-layer:
 *
 *  - On all hosts a 4 GiB output guard (width*height*4) plus a
 *    4 GiB pass_size guard reject images whose decoded buffer
 *    cannot be addressed.  Together with the (size_t) casts at
 *    the per-row malloc sites these prevent the original heap
 *    overflow on any platform regardless of dimensions.
 *
 *  - On 32-bit hosts an additional 0x4000 (16384) dimension cap
 *    rejects images that would demand more than a few hundred MB
 *    of decoded pixels.  These would fail to allocate anyway on
 *    a 32-bit address space, but a tight cap turns the failure
 *    into a clean reject rather than a partially-set-up parser
 *    state.  64-bit hosts do not cap here, allowing legitimate
 *    large images (cf. IrfanView's tens-of-thousands-pixel
 *    routine support).
 *
 * Tests below are platform-gated to match.  The strict
 * regression cases (the 0x4001 / 30000-squared bug shapes) only
 * fire on 32-bit; 64-bit gets the looser sanity coverage. */

#include <check.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#include <formats/rpng.h>

#define SUITE_NAME "rpng"

#include "../../formats/png/rpng_internal.h"

/* Build a minimal valid-shape PNG buffer containing the file
 * signature and a single IHDR chunk with the supplied dimensions,
 * followed by a trailing-padding chunk-header so that
 * rpng_iterate_image's post-IHDR pointer-advance check does not
 * push past buff_end on the same call (a successful IHDR-accept
 * call must leave buff_data <= buff_end so a subsequent iterate
 * could read the next chunk).  The CRC is set to zero - rpng's
 * iterate path does not validate IHDR CRC, so this is sufficient
 * to exercise rpng_process_ihdr. */
static size_t make_ihdr_only_png(uint8_t *out, size_t out_size,
      uint32_t width, uint32_t height,
      uint8_t depth, uint8_t color_type)
{
   /* 8 (magic) + 4 (length) + 4 (type) + 13 (IHDR data) + 4 (CRC)
    * + 8 (room for next chunk header) = 41 */
   size_t len = 0;
   if (out_size < 41)
      return 0;

   memcpy(out + len, png_magic, 8);
   len += 8;

   /* IHDR chunk length = 13, big-endian */
   out[len++] = 0; out[len++] = 0; out[len++] = 0; out[len++] = 13;

   /* "IHDR" */
   out[len++] = 'I'; out[len++] = 'H'; out[len++] = 'D'; out[len++] = 'R';

   /* width, big-endian */
   out[len++] = (uint8_t)(width  >> 24);
   out[len++] = (uint8_t)(width  >> 16);
   out[len++] = (uint8_t)(width  >>  8);
   out[len++] = (uint8_t)(width  >>  0);

   /* height, big-endian */
   out[len++] = (uint8_t)(height >> 24);
   out[len++] = (uint8_t)(height >> 16);
   out[len++] = (uint8_t)(height >>  8);
   out[len++] = (uint8_t)(height >>  0);

   out[len++] = depth;
   out[len++] = color_type;
   out[len++] = 0; /* compression */
   out[len++] = 0; /* filter */
   out[len++] = 0; /* interlace */

   /* CRC placeholder; rpng_iterate_image does not validate it */
   out[len++] = 0; out[len++] = 0; out[len++] = 0; out[len++] = 0;

   /* Trailing 8 bytes so the post-IHDR pointer advance leaves
    * buff_data <= buff_end (rpng_iterate_image returns false if
    * the advance pushes past the end).  Contents do not matter -
    * the test does not call rpng_iterate_image again. */
   out[len++] = 0; out[len++] = 0; out[len++] = 0; out[len++] = 0;
   out[len++] = 0; out[len++] = 0; out[len++] = 0; out[len++] = 0;

   return len;
}

/* Helper: try to parse an IHDR-only PNG with the supplied
 * dimensions and depth/color_type, returning the result of
 * rpng_iterate_image. */
static bool try_iterate(uint32_t w, uint32_t h, uint8_t depth, uint8_t ctype)
{
   uint8_t buf[64];
   size_t  len;
   rpng_t *rpng;
   bool    ret;

   len = make_ihdr_only_png(buf, sizeof(buf), w, h, depth, ctype);
   ck_assert(len > 0);

   rpng = rpng_alloc();
   ck_assert(rpng != NULL);
   ck_assert(rpng_set_buf_ptr(rpng, buf, len));
   ck_assert(rpng_start(rpng));

   ret = rpng_iterate_image(rpng);

   rpng_free(rpng);
   return ret;
}


/* ------------------------------------------------------------------ */
/* Abandoned-decode teardown sweep.
 *
 * A decode can be torn down from outside at ANY machine state: the
 * everyday case is a cancelled thumbnail task calling rpng_free while
 * iterate or process is mid-flight.  This class of defect does not
 * show up in completion-path tests at all: the caller-pointer walk
 * fixed in "rpng: never walk the caller's output pointer" survived
 * every byte-exactness harness and corrupted the heap only on
 * abandonment (Windows STATUS_HEAP_CORRUPTION out of
 * task_image_load_free).
 *
 * So: decode a small image once to completion for a reference
 * checksum, then abandon a fresh decode after every possible number
 * of iterate calls and after every possible number of process calls,
 * running a full fresh decode after each abandonment and asserting
 * the reference checksum still comes out.  The runtime assertion
 * catches state leakage; the memory assertions belong to the
 * sanitizer this suite is expected to also run under (ASan or
 * valgrind), which turns any interior free, double free, leak or
 * overflow in the teardown paths into a hard failure. */

static const uint8_t rpng_sweep_adam7[7][4] = {
   { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 },
   { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 }
};

static size_t rpng_sweep_emit_chunk(uint8_t *out, const char *type,
      const uint8_t *payload, size_t plen)
{
   size_t len = 0;
   out[len++] = (uint8_t)(plen >> 24);
   out[len++] = (uint8_t)(plen >> 16);
   out[len++] = (uint8_t)(plen >>  8);
   out[len++] = (uint8_t)(plen >>  0);
   memcpy(out + len, type, 4);
   len += 4;
   if (plen)
      memcpy(out + len, payload, plen);
   len += plen;
   /* CRC unvalidated by the iterate path; zero. */
   out[len++] = 0; out[len++] = 0; out[len++] = 0; out[len++] = 0;
   return len;
}

/* 24x17 RGBA8, filter 0 on every row, deterministic pixels. */
#define RPNG_SWEEP_W 24
#define RPNG_SWEEP_H 17

static size_t rpng_sweep_build_png(uint8_t *out, size_t out_size,
      int interlace)
{
   uint8_t  raw[8 * 1024];
   uint8_t  ihdr[13];
   size_t   rlen = 0;
   size_t   len  = 0;
   uLongf   zlen;
   uint8_t  zbuf[16 * 1024];
   unsigned x, y;

   if (!interlace)
   {
      for (y = 0; y < RPNG_SWEEP_H; y++)
      {
         raw[rlen++] = 0;
         for (x = 0; x < RPNG_SWEEP_W; x++)
         {
            raw[rlen++] = (uint8_t)(x * 7 + y);
            raw[rlen++] = (uint8_t)(y * 5 + x);
            raw[rlen++] = (uint8_t)(x ^ y);
            raw[rlen++] = 255;
         }
      }
   }
   else
   {
      unsigned p;
      for (p = 0; p < 7; p++)
      {
         unsigned ox = rpng_sweep_adam7[p][0], oy = rpng_sweep_adam7[p][1];
         unsigned sx = rpng_sweep_adam7[p][2], sy = rpng_sweep_adam7[p][3];
         for (y = oy; y < RPNG_SWEEP_H; y += sy)
         {
            raw[rlen++] = 0;
            for (x = ox; x < RPNG_SWEEP_W; x += sx)
            {
               raw[rlen++] = (uint8_t)(x * 7 + y);
               raw[rlen++] = (uint8_t)(y * 5 + x);
               raw[rlen++] = (uint8_t)(x ^ y);
               raw[rlen++] = 255;
            }
         }
      }
   }

   zlen = (uLongf)sizeof(zbuf);
   if (compress2(zbuf, &zlen, raw, (uLong)rlen, 6) != Z_OK)
      return 0;
   if (out_size < 8 + 25 + (12 + zlen) + 12)
      return 0;

   memcpy(out + len, png_magic, 8);
   len += 8;

   ihdr[0]  = 0; ihdr[1]  = 0; ihdr[2]  = 0; ihdr[3]  = RPNG_SWEEP_W;
   ihdr[4]  = 0; ihdr[5]  = 0; ihdr[6]  = 0; ihdr[7]  = RPNG_SWEEP_H;
   ihdr[8]  = 8;                    /* depth       */
   ihdr[9]  = 6;                    /* RGBA        */
   ihdr[10] = 0; ihdr[11] = 0;
   ihdr[12] = (uint8_t)interlace;
   len += rpng_sweep_emit_chunk(out + len, "IHDR", ihdr, 13);
   len += rpng_sweep_emit_chunk(out + len, "IDAT", zbuf, (size_t)zlen);
   len += rpng_sweep_emit_chunk(out + len, "IEND", NULL, 0);
   return len;
}

/* Full decode; returns process_image's final code and the FNV-1a of
 * the ARGB output.  iterate_calls/process_calls report how many steps
 * each phase took (for sizing the sweep); either may be NULL. */
static int rpng_sweep_full_decode(uint8_t *buf, size_t len,
      uint64_t *fnv_out, int *iterate_calls, int *process_calls)
{
   rpng_t   *r    = rpng_alloc();
   uint32_t *data = NULL;
   unsigned  w = 0, h = 0;
   int       ret  = 0, ic = 0, pc = 0;
   uint64_t  fnv  = 1469598103934665603ULL;

   ck_assert(r != NULL);
   ck_assert(rpng_set_buf_ptr(r, buf, len));
   ck_assert(rpng_start(r));
   while (rpng_iterate_image(r))
      ic++;
   ic++;
   do
   {
      ret = rpng_process_image(r, (void**)&data, len, &w, &h, true);
      pc++;
   } while (ret == 0);

   if (ret == 1 && data)
   {
      size_t i;
      for (i = 0; i < (size_t)w * h * 4; i++)
         fnv = (fnv ^ ((uint8_t*)data)[i]) * 1099511628211ULL;
   }
   free(data);
   rpng_free(r);
   if (fnv_out)       *fnv_out       = fnv;
   if (iterate_calls) *iterate_calls = ic;
   if (process_calls) *process_calls = pc;
   return ret;
}

static void rpng_sweep_run(int interlace)
{
   uint8_t  png[24 * 1024];
   size_t   len;
   uint64_t ref_fnv = 0, fnv;
   int      ic = 0, pc = 0, k;

   len = rpng_sweep_build_png(png, sizeof(png), interlace);
   ck_assert(len > 0);

   ck_assert_int_eq(rpng_sweep_full_decode(png, len, &ref_fnv, &ic, &pc), 1);

   /* Abandon during the chunk walk, after every possible number of
    * iterate calls. */
   for (k = 1; k <= ic; k++)
   {
      rpng_t *r = rpng_alloc();
      int     j;
      ck_assert(r != NULL);
      ck_assert(rpng_set_buf_ptr(r, png, len));
      ck_assert(rpng_start(r));
      for (j = 0; j < k && rpng_iterate_image(r); j++) { }
      rpng_free(r);

      ck_assert_int_eq(rpng_sweep_full_decode(png, len, &fnv, NULL, NULL), 1);
      ck_assert(fnv == ref_fnv);
   }

   /* Abandon during processing, after every possible number of
    * process calls.  The output buffer belongs to the caller and is
    * freed here after every abandonment - exactly the
    * task_image_load_free pattern that detected the caller-pointer
    * walk as heap corruption. */
   for (k = 1; k <= pc; k++)
   {
      rpng_t   *r    = rpng_alloc();
      uint32_t *data = NULL;
      unsigned  w = 0, h = 0;
      int       j, ret = 0;
      ck_assert(r != NULL);
      ck_assert(rpng_set_buf_ptr(r, png, len));
      ck_assert(rpng_start(r));
      while (rpng_iterate_image(r)) { }
      for (j = 0; j < k && ret == 0; j++)
         ret = rpng_process_image(r, (void**)&data, len, &w, &h, true);
      free(data);
      rpng_free(r);

      ck_assert_int_eq(rpng_sweep_full_decode(png, len, &fnv, NULL, NULL), 1);
      ck_assert(fnv == ref_fnv);
   }
}

#ifdef RPNG_WORKER_POOL
START_TEST (test_rpng_worker_reuse)
{
   struct rpng_worker outer = {0}, inner = {0};
   struct rpng_worker *prev = rpng_swap_worker_pool(&outer);
   rpng_t *saved;

   /* Each sweep abandons partial decodes then verifies full output. */
   rpng_sweep_run(0);
   saved = outer.idle;
   ck_assert(saved != NULL);
   ck_assert(rpng_swap_worker_pool(&inner) == &outer);
   rpng_sweep_run(1);
   ck_assert(inner.idle != NULL && inner.idle != saved);
   ck_assert(rpng_swap_worker_pool(&outer) == &inner);
   rpng_sweep_run(1);
   ck_assert(outer.idle == saved);
   ck_assert(rpng_swap_worker_pool(prev) == &outer);
   rpng_pool_release(&inner.pool);
   rpng_pool_release(&outer.pool);
   free(inner.idle);
   free(outer.idle);
}
END_TEST
#endif

START_TEST (test_rpng_abandoned_decode_teardown_regular)
{
   rpng_sweep_run(0);
}
END_TEST

START_TEST (test_rpng_abandoned_decode_teardown_adam7)
{
   rpng_sweep_run(1);
}
END_TEST

START_TEST (test_rpng_ihdr_dimension_cap_accept_at_limit)
{
   /* 0x4000 == 16384.  Inclusive accept on every platform: on
    * 32-bit this is the boundary of the dimension cap; on 64-bit
    * there is no dimension cap and 16384x16384 RGBA8 is well
    * under the 4 GiB output guard. */
   ck_assert(try_iterate(0x4000u, 0x4000u, 8, 6));
}
END_TEST

#if SIZE_MAX <= 0xFFFFFFFFu
START_TEST (test_rpng_ihdr_dimension_cap_reject_just_over_32bit)
{
   /* 0x4001 must be rejected on 32-bit.  The pre-existing 4 GiB
    * output guard does not catch 16385x16385 RGBA8 (~1.07 GiB),
    * so the 0x4000 cap is what rejects it here.  This case does
    * NOT reproduce on 64-bit, where 16385x16385 is a legitimate
    * (large) image. */
   ck_assert(!try_iterate(0x4001u, 0x4000u, 8, 6));
   ck_assert(!try_iterate(0x4000u, 0x4001u, 8, 6));
   ck_assert(!try_iterate(0x4001u, 0x4001u, 8, 6));
}
END_TEST

START_TEST (test_rpng_ihdr_dimension_cap_reject_30000_squared_32bit)
{
   /* 30000x30000 RGBA8 is the historical worst case on 32-bit:
    * 3.35 GiB of decoded pixels, which on a 32-bit address space
    * cannot be allocated and pre-patch corrupted the heap when
    * the uint32 multiplication width*height*sizeof(uint32_t)
    * wrapped.  The 0x4000 cap catches this.  On 64-bit this is a
    * legitimate-but-large image, accepted by the IHDR guards. */
   ck_assert(!try_iterate(30000u, 30000u, 8, 6));
}
END_TEST
#endif

START_TEST (test_rpng_ihdr_size_cap_reject_uint32_max)
{
   /* PNG-spec maximum dimensions.  Rejected on every platform:
    * on 32-bit the 0x4000 cap catches it first; on 64-bit the
    * 4 GiB output guard does (the math overflows even with
    * 64-bit width arithmetic). */
   ck_assert(!try_iterate(0x7FFFFFFFu, 0x7FFFFFFFu, 8, 6));
   ck_assert(!try_iterate(0x7FFFFFFFu, 1u, 8, 6));
   ck_assert(!try_iterate(1u, 0x7FFFFFFFu, 8, 6));
}
END_TEST

START_TEST (test_rpng_ihdr_dimension_cap_accept_small)
{
   /* Sanity: small valid dimensions still parse on every
    * platform. */
   ck_assert(try_iterate(16u, 16u, 8, 6));
   ck_assert(try_iterate(1u, 1u, 8, 6));
   /* Other supported color/depth combinations at the 0x4000
    * boundary.  16384x16384 RGBA-16 is 2 GiB output -- under the
    * 4 GiB cap on every platform. */
   ck_assert(try_iterate(0x4000u, 0x4000u, 8, 2));   /* RGB */
   ck_assert(try_iterate(0x4000u, 0x4000u, 16, 6));  /* RGBA-16 */
}
END_TEST

START_TEST (test_rpng_ihdr_zero_dimensions_rejected)
{
   /* Pre-existing behavior: zero dimensions are rejected.
    * Verify the cap patch did not regress this. */
   ck_assert(!try_iterate(0u, 16u, 8, 6));
   ck_assert(!try_iterate(16u, 0u, 8, 6));
}
END_TEST

/* rpng_set_output and rpng_get_info.  An image decoded into the
 * caller's memory, rows a stride apart, must match the one rpng
 * allocates, row for row, and leave the pixels past each row's end
 * alone.  The filter is chosen so that the 8-bit RGBA rows unfilter
 * straight into the output (Paeth and Average take the two-row
 * wavefront path, whose second row sits a stride below the first),
 * and the interlaced image covers the Adam7 passes and pass 7 written
 * in place. */
static size_t rpng_out_build_png(uint8_t *out, size_t out_size,
      int interlace, uint8_t first, uint8_t filter)
{
   uint8_t  raw[8 * 1024];
   uint8_t  ihdr[13];
   size_t   rlen = 0;
   size_t   len  = 0;
   uLongf   zlen;
   uint8_t  zbuf[16 * 1024];
   unsigned x, y, p;

   for (p = 0; p < (interlace ? 7u : 1u); p++)
   {
      unsigned ox = interlace ? rpng_sweep_adam7[p][0] : 0;
      unsigned oy = interlace ? rpng_sweep_adam7[p][1] : 0;
      unsigned sx = interlace ? rpng_sweep_adam7[p][2] : 1;
      unsigned sy = interlace ? rpng_sweep_adam7[p][3] : 1;
      if (ox >= RPNG_SWEEP_W || oy >= RPNG_SWEEP_H)
         continue;
      for (y = oy; y < RPNG_SWEEP_H; y += sy)
      {
         raw[rlen++] = y == oy ? first : filter;
         for (x = ox; x < RPNG_SWEEP_W; x += sx)
         {
            raw[rlen++] = (uint8_t)(x * 7 + y);
            raw[rlen++] = (uint8_t)(y * 5 + x);
            raw[rlen++] = (uint8_t)(x ^ y);
            raw[rlen++] = (uint8_t)(x * y + 3);
         }
      }
   }

   zlen = (uLongf)sizeof(zbuf);
   if (compress2(zbuf, &zlen, raw, (uLong)rlen, 6) != Z_OK)
      return 0;
   if (out_size < 8 + 25 + (12 + zlen) + 12)
      return 0;

   memcpy(out + len, png_magic, 8);
   len += 8;
   ihdr[0]  = 0; ihdr[1]  = 0; ihdr[2]  = 0; ihdr[3]  = RPNG_SWEEP_W;
   ihdr[4]  = 0; ihdr[5]  = 0; ihdr[6]  = 0; ihdr[7]  = RPNG_SWEEP_H;
   ihdr[8]  = 8;
   ihdr[9]  = 6;
   ihdr[10] = 0; ihdr[11] = 0;
   ihdr[12] = (uint8_t)interlace;
   len += rpng_sweep_emit_chunk(out + len, "IHDR", ihdr, 13);
   len += rpng_sweep_emit_chunk(out + len, "IDAT", zbuf, (size_t)zlen);
   len += rpng_sweep_emit_chunk(out + len, "IEND", NULL, 0);
   return len;
}

/* Decodes @png; into @dst, @stride pixels a row, when @dst is set. */
static uint32_t *rpng_out_decode(uint8_t *png, size_t len, bool rgba,
      uint32_t *dst, size_t stride, unsigned *w, unsigned *h)
{
   rpng_t   *r    = rpng_alloc();
   uint32_t *data = NULL;
   int       ret;
   ck_assert(r != NULL);
   ck_assert(rpng_set_buf_ptr(r, png, len));
   ck_assert(rpng_start(r));
   while (rpng_iterate_image(r)) { }
   if (dst)
      ck_assert(rpng_set_output(r, dst, stride));
   do
   {
      ret = rpng_process_image(r, (void**)&data, len, w, h, rgba);
   } while (ret == 0);
   ck_assert_int_eq(ret, 1);
   if (dst)
      ck_assert(data == dst);
   rpng_free(r);
   return data;
}

static void rpng_out_check(int interlace, uint8_t filter, bool rgba)
{
   enum { STRIDE = RPNG_SWEEP_W + 5, GUARD = 0xA5A5A5A5u };
   uint8_t   png[24 * 1024];
   uint32_t  dst[STRIDE * RPNG_SWEEP_H];
   uint32_t *ref;
   unsigned  w = 0, h = 0, x, y;
   size_t    len = rpng_out_build_png(png, sizeof(png), interlace, filter, filter);

   ck_assert(len > 0);
   ref = rpng_out_decode(png, len, rgba, NULL, 0, &w, &h);
   ck_assert(ref != NULL);
   ck_assert_uint_eq(w, RPNG_SWEEP_W);
   ck_assert_uint_eq(h, RPNG_SWEEP_H);

   for (x = 0; x < STRIDE * RPNG_SWEEP_H; x++)
      dst[x] = GUARD;
   rpng_out_decode(png, len, rgba, dst, STRIDE, &w, &h);
   for (y = 0; y < RPNG_SWEEP_H; y++)
   {
      ck_assert(!memcmp(dst + (size_t)y * STRIDE, ref + (size_t)y * w,
               (size_t)w * sizeof(uint32_t)));
      for (x = w; x < STRIDE; x++)
         ck_assert_uint_eq(dst[(size_t)y * STRIDE + x], GUARD);
   }
   free(ref);
}

START_TEST (test_rpng_first_row_filters)
{
   /* Each Adam7 pass has its own zero predecessor. Keep subsequent
    * rows identical so they also check the retained first row. */
   uint8_t png[24 * 1024];
   int interlace;
   for (interlace = 0; interlace <= 1; interlace++)
   {
      uint8_t first;
      for (first = 2; first <= 4; first += 2)
      {
         unsigned w, h;
         uint32_t *pixels, *ref;
         size_t len = rpng_out_build_png(png, sizeof(png), interlace,
               first == 2 ? 0 : 1, first);
         ck_assert(len > 0);
         ref = rpng_out_decode(png, len, true, NULL, 0, &w, &h);
         len = rpng_out_build_png(png, sizeof(png), interlace, first, first);
         ck_assert(len > 0);
         pixels = rpng_out_decode(png, len, true, NULL, 0, &w, &h);
         ck_assert(ref && pixels && w == RPNG_SWEEP_W && h == RPNG_SWEEP_H);
         ck_assert(!memcmp(ref, pixels, w * h * sizeof(*ref)));
         free(ref);
         free(pixels);
      }
   }
}
END_TEST

START_TEST (test_rpng_set_output_stride)
{
   static const uint8_t filters[] = { 0, 1, 2, 3, 4 };
   size_t i;
   for (i = 0; i < sizeof(filters); i++)
   {
      rpng_out_check(0, filters[i], true);
      rpng_out_check(0, filters[i], false);
      rpng_out_check(1, filters[i], true);
      rpng_out_check(1, filters[i], false);
   }
}
END_TEST

START_TEST (test_rpng_set_output_refused)
{
   uint8_t  png[24 * 1024];
   uint32_t dst[RPNG_SWEEP_W * RPNG_SWEEP_H];
   size_t   len = rpng_out_build_png(png, sizeof(png), 0, 0, 0);
   rpng_t  *r   = rpng_alloc();
   ck_assert(len > 0 && r != NULL);
   ck_assert(rpng_set_buf_ptr(r, png, len));
   ck_assert(rpng_start(r));
   /* Before IHDR has been read */
   ck_assert(!rpng_set_output(r, dst, RPNG_SWEEP_W));
   while (rpng_iterate_image(r)) { }
   /* A stride short of the width */
   ck_assert(!rpng_set_output(r, dst, RPNG_SWEEP_W - 1));
   ck_assert(rpng_set_output(r, dst, RPNG_SWEEP_W));
   rpng_free(r);
}
END_TEST

START_TEST (test_rpng_inflate_tail)
{
   /* Include the filter byte in each row. Exercise the short tail
    * around 64 KiB, then 128 KiB and the last width that fits in
    * the rounded ring (512) followed by the first that wraps. */
   enum { MAX_WIDTH = 513 };
   static const unsigned widths[] = { 255, 256, 259, 260, 511, 512, MAX_WIDTH };
   uint8_t ihdr[13] = { 0,0,0,0, 0,0,1,0, 8,0,0,0,0 };
   uint8_t *raw = (uint8_t*)malloc((MAX_WIDTH + 1) * 256);
   uLongf cap = compressBound((MAX_WIDTH + 1) * 256);
   uint8_t *zbuf = (uint8_t*)malloc(cap);
   uint8_t *png = (uint8_t*)malloc(cap + 128);
   unsigned i;
   ck_assert(raw && zbuf && png);
   for (i = 0; i < sizeof(widths) / sizeof(widths[0]); i++)
   {
      unsigned x, y, w, h, width = widths[i];
      size_t len = 8;
      uLongf zlen = cap;
      uint32_t *pixels;
      ihdr[2] = (uint8_t)(width >> 8);
      ihdr[3] = (uint8_t)width;
      for (y = 0; y < 256; y++)
      {
         uint8_t *row = raw + y * (width + 1);
         row[0] = 0;
         for (x = 0; x < width; x++)
            row[x + 1] = (uint8_t)(x + y);
      }
      ck_assert(compress2(zbuf, &zlen, raw, (width + 1) * 256, 6) == Z_OK);
      memcpy(png, png_magic, 8);
      len += rpng_sweep_emit_chunk(png + len, "IHDR", ihdr, sizeof(ihdr));
      len += rpng_sweep_emit_chunk(png + len, "IDAT", zbuf, (size_t)zlen);
      len += rpng_sweep_emit_chunk(png + len, "IEND", NULL, 0);
      pixels = rpng_out_decode(png, len, false, NULL, 0, &w, &h);
      ck_assert(pixels && w == width && h == 256);
      for (y = 0; y < h; y++)
         for (x = 0; x < w; x++)
            ck_assert_uint_eq(pixels[y * w + x],
                  0xff000000u | ((x + y) & 255) * 0x010101u);
      free(pixels);
   }
   free(png);
   free(zbuf);
   free(raw);
}
END_TEST

START_TEST (test_rpng_rgba_output_overlap)
{
   /* Compare overlapping output with a separate caller surface. Pairs
    * of Average and Paeth rows exercise both sides of the ring wrap. */
   enum { W = 256, LINE = W * 4 + 1, H = 256 };
   uint8_t ihdr[13] = { 0,0,1,0, 0,0,1,0, 8,6,0,0,0 };
   uint8_t *raw = (uint8_t*)malloc(LINE * H);
   uLongf cap = compressBound(LINE * H);
   uint8_t *zbuf = (uint8_t*)malloc(cap);
   uint8_t *png = (uint8_t*)malloc(cap + 128);
   uint32_t *ref = (uint32_t*)malloc(W * H * sizeof(*ref));
   unsigned x, y, height;
   ck_assert(raw && zbuf && png && ref);
   for (y = 0; y < H; y++)
   {
      raw[y * LINE] = (uint8_t)((y / 2) % 5);
      for (x = 1; x < LINE; x++)
         raw[y * LINE + x] = (uint8_t)(x * 19 + y * 31);
   }
   for (height = 128; height <= H; height += 128)
   {
      unsigned w, h;
      uint32_t *pixels;
      size_t len = 8;
      uLongf zlen = cap;
      ihdr[6] = (uint8_t)(height >> 8);
      ihdr[7] = (uint8_t)height;
      ck_assert(compress2(zbuf, &zlen, raw, LINE * height, 6) == Z_OK);
      memcpy(png, png_magic, 8);
      len += rpng_sweep_emit_chunk(png + len, "IHDR", ihdr, sizeof(ihdr));
      len += rpng_sweep_emit_chunk(png + len, "IDAT", zbuf, (size_t)zlen);
      len += rpng_sweep_emit_chunk(png + len, "IEND", NULL, 0);
      rpng_out_decode(png, len, true, ref, W, &w, &h);
      pixels = rpng_out_decode(png, len, true, NULL, 0, &w, &h);
      ck_assert(pixels && w == W && h == height);
      ck_assert(!memcmp(ref, pixels, W * height * sizeof(*ref)));
      free(pixels);
   }
   free(ref);
   free(png);
   free(zbuf);
   free(raw);
}
END_TEST

START_TEST (test_rpng_rgba_ring)
{
   /* With 1025 bytes per scanline the ring holds 128 rows. Up reads
    * the preceding output row across each refill. */
   enum { W = 256, LINE = W * 4 + 1, MAX_H = 257 };
   uint8_t ihdr[13] = { 0,0,1,0, 0,0,0,0, 8,6,0,0,0 };
   uint8_t *raw = (uint8_t*)malloc(LINE * MAX_H);
   uLongf cap = compressBound(LINE * MAX_H);
   uint8_t *zbuf = (uint8_t*)malloc(cap);
   uint8_t *png = (uint8_t*)malloc(cap + 128);
   unsigned x, y, height;
   ck_assert(raw && zbuf && png);
   memset(raw, 1, LINE * MAX_H);
   for (y = 0; y < MAX_H; y++)
      raw[y * LINE] = 2;
   for (height = 255; height <= MAX_H; height++)
   {
      unsigned w, h;
      uint32_t *pixels;
      size_t len = 8;
      uLongf zlen = cap;
      ihdr[6] = (uint8_t)(height >> 8);
      ihdr[7] = (uint8_t)height;
      ck_assert(compress2(zbuf, &zlen, raw, LINE * height, 6) == Z_OK);
      memcpy(png, png_magic, 8);
      len += rpng_sweep_emit_chunk(png + len, "IHDR", ihdr, sizeof(ihdr));
      len += rpng_sweep_emit_chunk(png + len, "IDAT", zbuf, (size_t)zlen);
      len += rpng_sweep_emit_chunk(png + len, "IEND", NULL, 0);
      pixels = rpng_out_decode(png, len, true, NULL, 0, &w, &h);
      ck_assert(pixels && w == W && h == height);
      for (y = 0; y < h; y++)
         for (x = 0; x < w; x++)
            ck_assert_uint_eq(pixels[y * w + x], ((y + 1) & 255) * 0x01010101u);
      free(pixels);
   }
   free(png);
   free(zbuf);
   free(raw);
}
END_TEST

START_TEST (test_rpng_palette_ring)
{
   /* 256 bytes per row including the filter. Up needs the preceding
    * row across a batch, an inflate slice and the ring wrap. */
   enum { W = 255, H = 531, STRIDE = 258 };
   uint8_t ihdr[13] = { 0,0,0,W, 0,0,H >> 8,H & 255, 8,3,0,0,0 };
   uint8_t plte[] = { 255,0,0, 0,0,255 };
   uint8_t *raw = (uint8_t*)malloc((W + 1) * H);
   uLongf zlen = compressBound((W + 1) * H);
   uint8_t *zbuf = (uint8_t*)malloc(zlen);
   uint8_t *png = (uint8_t*)malloc(zlen + 128);
   uint32_t *dst = (uint32_t*)calloc(STRIDE * H, sizeof(*dst));
   unsigned x, y, w, h;
   size_t len = 8;
   ck_assert(raw && zbuf && png && dst);
   for (y = 0; y < H; y++)
   {
      uint8_t *row = raw + y * (W + 1);
      row[0] = (y == 16 || y == 256 || y == 512) ? 2 : 0;
      for (x = 0; x < W; x++)
      {
         int index = (x + y) & 1;
         row[x + 1] = (uint8_t)(row[0] ? index - (1 - index) : index);
      }
   }
   ck_assert(compress2(zbuf, &zlen, raw, (W + 1) * H, 6) == Z_OK);
   memcpy(png, png_magic, 8);
   len += rpng_sweep_emit_chunk(png + len, "IHDR", ihdr, sizeof(ihdr));
   len += rpng_sweep_emit_chunk(png + len, "PLTE", plte, sizeof(plte));
   len += rpng_sweep_emit_chunk(png + len, "IDAT", zbuf, (size_t)zlen);
   len += rpng_sweep_emit_chunk(png + len, "IEND", NULL, 0);
   rpng_out_decode(png, len, false, dst, STRIDE, &w, &h);
   ck_assert(w == W && h == H);
   for (y = 0; y < H; y++)
   {
      for (x = 0; x < W; x++)
         ck_assert_uint_eq(dst[y * STRIDE + x],
               ((x + y) & 1) ? 0xff0000ffu : 0xffff0000u);
      for (; x < STRIDE; x++)
         ck_assert_uint_eq(dst[y * STRIDE + x], 0);
   }
   free(dst);
   free(png);
   free(zbuf);
   free(raw);
}
END_TEST

/* Distinct high and low bytes make a misplaced shuffle lane visible.
 * Widths span the scalar tail and consecutive four-pixel groups. */
static void rpng_check_16bit_channel_order(unsigned width, unsigned channels)
{
   uint8_t ihdr[13] = {0,0,0,0, 0,0,0,2, 16,2,0,0,0};
   uint8_t raw[194] = {0}, compressed[256], png[384];
   size_t len = 8;
   uLongf zlen = sizeof(compressed);
   unsigned i, rgba;
   unsigned pitch = 2 * channels * width;
   ihdr[9] = channels == 4 ? 6 : 2;
   ihdr[3] = (uint8_t)width;
   for (i = 1; i <= pitch; i++)
      raw[i] = (uint8_t)(i * 37);
   raw[1 + pitch] = 2; /* Up with different residuals in every channel. */
   for (i = 1; i <= pitch; i++)
      raw[1 + pitch + i] = (uint8_t)(i * 13 + 19);
   ck_assert(compress2(compressed, &zlen, raw, 2 * (1 + pitch), 6) == Z_OK);
   memcpy(png, png_magic, 8);
   len += rpng_sweep_emit_chunk(png + len, "IHDR", ihdr, sizeof(ihdr));
   len += rpng_sweep_emit_chunk(png + len, "IDAT", compressed, zlen);
   len += rpng_sweep_emit_chunk(png + len, "IEND", NULL, 0);
   for (rgba = 0; rgba <= 1; rgba++)
   {
      unsigned w, h;
      uint32_t *pixels = rpng_out_decode(png, len, rgba, NULL, 0, &w, &h);
      ck_assert(pixels && w == width && h == 2);
      for (i = 0; i < 2 * width; i++)
      {
         const uint8_t *first = raw + 1 + 2 * channels * (i % width);
         uint8_t rgb[8];
         unsigned j;
         uint32_t alpha, expected;
         for (j = 0; j < 2 * channels; j++)
            rgb[j] = first[j] + (i >= width ? first[pitch + 1 + j] : 0);
         alpha = channels == 4 ? rgb[6] : 255;
         expected = (alpha << 24) | ((uint32_t)rgb[2] << 8)
               | ((uint32_t)rgb[rgba ? 4 : 0] << 16) | rgb[rgba ? 0 : 4];
         ck_assert_uint_eq(pixels[i], expected);
      }
      free(pixels);
   }
}

START_TEST (test_rpng_rgb16_channel_order)
{
   unsigned width;
   for (width = 1; width <= 12; width++)
   {
      rpng_check_16bit_channel_order(width, 3);
      rpng_check_16bit_channel_order(width, 4);
   }
}
END_TEST

START_TEST (test_rpng_narrow_filters)
{
   /* Two Paeth rows, two Average rows and a final single Paeth row.
    * Each repeats the first row, including a zero prefix that ends
    * at a vector boundary. Exercise partial and full zero blocks. */
   unsigned bpp, width;
   for (bpp = 1; bpp <= 2; bpp++)
      for (width = 1; width <= 35; width++)
      {
         uint8_t png[768], zbuf[512], raw[6 * 71] = {0};
         uint8_t ihdr[13] = { 0,0,0,0, 0,0,0,6, 8,0,0,0,0 };
         size_t line = 1 + bpp * width;
         size_t len = 8;
         uLongf zlen = sizeof(zbuf);
         unsigned i, w, h;
         uint32_t *pixels;
         ihdr[3] = (uint8_t)width;
         ihdr[9] = bpp == 1 ? 0 : 4;
         raw[line] = raw[2 * line] = raw[5 * line] = 4;
         raw[3 * line] = raw[4 * line] = 3;
         for (i = 1; i < line; i++)
         {
            unsigned left = i > bpp ? raw[i - bpp] : 0;
            raw[i] = i <= 16 && width >= 8 ? 0 : (uint8_t)(i * 37);
            raw[3 * line + i] = raw[4 * line + i] =
                  (uint8_t)(raw[i] - ((left + raw[i]) >> 1));
         }
         ck_assert(compress2(zbuf, &zlen, raw, (uLong)(6 * line), 6) == Z_OK);
         memcpy(png, png_magic, 8);
         len += rpng_sweep_emit_chunk(png + len, "IHDR", ihdr, sizeof(ihdr));
         len += rpng_sweep_emit_chunk(png + len, "IDAT", zbuf, (size_t)zlen);
         len += rpng_sweep_emit_chunk(png + len, "IEND", NULL, 0);
         pixels = rpng_out_decode(png, len, false, NULL, 0, &w, &h);
         ck_assert(pixels && w == width && h == 6);
         for (i = 0; i < w * h; i++)
         {
            unsigned off = 1 + (i % width) * bpp;
            uint32_t alpha = bpp == 1 ? 255 : raw[off + 1];
            ck_assert_uint_eq(pixels[i], (alpha << 24) | (raw[off] * 0x010101u));
         }
         free(pixels);
      }
}
END_TEST

START_TEST (test_rpng_gray_alpha_overlap)
{
   /* Up reads the first gray byte of the penultimate row after that
    * row has been expanded. Its last alpha differs from that byte. */
   unsigned width;
   for (width = 1; width <= 33; width++)
   {
      uint8_t png[512], zbuf[256], raw[3 * 67] = {0};
      uint8_t ihdr[13] = { 0,0,0,0, 0,0,0,3, 8,4,0,0,0 };
      size_t line = 1 + 2 * width;
      size_t len = 8;
      uLongf zlen = sizeof(zbuf);
      unsigned x, w, h;
      uint32_t *pixels;
      ihdr[3] = (uint8_t)width;
      raw[line] = raw[2 * line] = 2;
      for (x = 0; x < width; x++)
      {
         raw[1 + 2 * x] = (uint8_t)(x + 1);
         raw[2 + 2 * x] = (uint8_t)(255 - x);
      }
      ck_assert(compress2(zbuf, &zlen, raw, (uLong)(3 * line), 6) == Z_OK);
      memcpy(png, png_magic, 8);
      len += rpng_sweep_emit_chunk(png + len, "IHDR", ihdr, sizeof(ihdr));
      len += rpng_sweep_emit_chunk(png + len, "IDAT", zbuf, (size_t)zlen);
      len += rpng_sweep_emit_chunk(png + len, "IEND", NULL, 0);
      pixels = rpng_out_decode(png, len, false, NULL, 0, &w, &h);
      ck_assert(pixels && w == width && h == 3);
      for (x = 0; x < 3 * width; x++)
      {
         unsigned i = x % width;
         ck_assert_uint_eq(pixels[x], ((255u - i) << 24) | ((i + 1) * 0x010101u));
      }
      free(pixels);
   }
}
END_TEST

START_TEST (test_rpng_palette_overlap)
{
   /* The last packed byte shares storage with the final pixel. Cover
    * partial bytes and both sides of the scalar and vector blocks. */
   unsigned depth, width;
   for (depth = 1; depth <= 8; depth *= 2)
      for (width = 1; width <= 67; width++)
      {
         uint8_t png[512], zbuf[256], raw[3 * 68] = {0};
         uint8_t ihdr[13] = { 0,0,0,0, 0,0,0,3, 0,3,0,0,0 };
         uint8_t plte[] = { 255,0,0, 0,0,255 };
         size_t line = 1 + (width * depth + 7) / 8;
         size_t len = 8;
         uLongf zlen = sizeof(zbuf);
         unsigned x, w, h;
         uint32_t *pixels;
         ihdr[3] = (uint8_t)width;
         ihdr[8] = (uint8_t)depth;
         raw[line] = 2; /* Up repeats the first row. */
         for (x = 0; x < width; x++)
         {
            unsigned off = 1 + x * depth / 8;
            unsigned shift = 8 - depth - (x * depth % 8);
            raw[off] |= (uint8_t)((x & 1) << shift);
            raw[2 * line + off] |= (uint8_t)((1 - (x & 1)) << shift);
         }
         ck_assert(compress2(zbuf, &zlen, raw, (uLong)(3 * line), 6) == Z_OK);
         memcpy(png, png_magic, 8);
         len += rpng_sweep_emit_chunk(png + len, "IHDR", ihdr, sizeof(ihdr));
         len += rpng_sweep_emit_chunk(png + len, "PLTE", plte, sizeof(plte));
         len += rpng_sweep_emit_chunk(png + len, "IDAT", zbuf, (size_t)zlen);
         len += rpng_sweep_emit_chunk(png + len, "IEND", NULL, 0);
         pixels = rpng_out_decode(png, len, false, NULL, 0, &w, &h);
         ck_assert(pixels && w == width && h == 3);
         for (x = 0; x < 3 * width; x++)
            ck_assert_uint_eq(pixels[x], ((x % width) & 1) ^ (x >= 2 * width)
                  ? 0xff0000ffu : 0xffff0000u);
         free(pixels);
      }
}
END_TEST

START_TEST (test_rpng_palette_blocks)
{
   /* Three identical solid blocks, a different solid block, a mixed
    * block, then a three-pixel tail. */
   uint8_t png[256], zbuf[64];
   uint8_t ihdr[13] = { 0,0,0,163, 0,0,0,3, 8,3,0,0,0 };
   uint8_t plte[] = { 255,0,0, 0,0,255 };
   uint8_t trns[] = { 0,128 };
   /* Two Paeth rows with zero residuals repeat the unfiltered first
    * row. Allocating scratch for the pair must preserve that row. */
   uint8_t raw[3 * 164] = {0};
   uLongf zlen = sizeof(zbuf);
   size_t len = 8;
   unsigned i, w, h;
   uint32_t *pixels;

   memset(raw + 1, 1, 96);
   raw[160] = raw[162] = 1;
   raw[164] = raw[328] = 4;
   ck_assert(compress2(zbuf, &zlen, raw, sizeof(raw), 6) == Z_OK);
   memcpy(png, png_magic, 8);
   len += rpng_sweep_emit_chunk(png + len, "IHDR", ihdr, sizeof(ihdr));
   len += rpng_sweep_emit_chunk(png + len, "PLTE", plte, sizeof(plte));
   len += rpng_sweep_emit_chunk(png + len, "tRNS", trns, sizeof(trns));
   len += rpng_sweep_emit_chunk(png + len, "IDAT", zbuf, (size_t)zlen);
   len += rpng_sweep_emit_chunk(png + len, "IEND", NULL, 0);
   pixels = rpng_out_decode(png, len, false, NULL, 0, &w, &h);
   ck_assert(pixels && w == 163 && h == 3);
   for (i = 0; i < w * h; i++)
      ck_assert_uint_eq(pixels[i], raw[i % w + 1] ? 0x800000ffu : 0x00ff0000u);
   free(pixels);
}
END_TEST

START_TEST (test_rpng_get_info)
{
   /* A 3x2 2-bit palette image with tRNS, interlaced */
   uint8_t png[256];
   uint8_t ihdr[13]  = { 0,0,0,3, 0,0,0,2, 2, 3, 0, 0, 1 };
   uint8_t plte[12]  = { 255,0,0, 0,255,0, 0,0,255, 9,9,9 };
   uint8_t trns[2]   = { 0, 128 };
   uint8_t raw[16];
   uint8_t zbuf[64];
   uLongf  zlen = sizeof(zbuf);
   size_t  len  = 0, rlen = 0, i;
   struct rpng_info info;
   rpng_t *r = rpng_alloc();

   /* Adam7 passes of a 3x2 image: 1 (0,0), 4 (2,0), 6 (1,0), 7 (row 1) */
   raw[rlen++] = 0; raw[rlen++] = 0x00;
   raw[rlen++] = 0; raw[rlen++] = 0x40;
   raw[rlen++] = 0; raw[rlen++] = 0x80;
   raw[rlen++] = 0; raw[rlen++] = 0x1B;
   ck_assert(compress2(zbuf, &zlen, raw, (uLong)rlen, 6) == Z_OK);
   memcpy(png, png_magic, 8);
   len = 8;
   len += rpng_sweep_emit_chunk(png + len, "IHDR", ihdr, 13);
   len += rpng_sweep_emit_chunk(png + len, "PLTE", plte, sizeof(plte));
   len += rpng_sweep_emit_chunk(png + len, "tRNS", trns, sizeof(trns));
   len += rpng_sweep_emit_chunk(png + len, "IDAT", zbuf, (size_t)zlen);
   len += rpng_sweep_emit_chunk(png + len, "IEND", NULL, 0);

   ck_assert(r != NULL);
   ck_assert(!rpng_get_info(r, &info));
   ck_assert(rpng_set_buf_ptr(r, png, len));
   ck_assert(rpng_start(r));
   for (i = 0; rpng_iterate_image(r); i++) { }
   ck_assert(rpng_get_info(r, &info));
   ck_assert_uint_eq(info.width, 3);
   ck_assert_uint_eq(info.height, 2);
   ck_assert_uint_eq(info.depth, 2);
   ck_assert_uint_eq(info.color_type, 3);
   ck_assert_uint_eq(info.interlace, 1);
   ck_assert_uint_eq(info.has_trns, 1);
   rpng_free(r);
}
END_TEST

Suite *create_suite(void)
{
   Suite *s = suite_create(SUITE_NAME);

   TCase *tc_core = tcase_create("Core");
   tcase_add_test(tc_core, test_rpng_ihdr_dimension_cap_accept_at_limit);
#if SIZE_MAX <= 0xFFFFFFFFu
   tcase_add_test(tc_core, test_rpng_ihdr_dimension_cap_reject_just_over_32bit);
   tcase_add_test(tc_core, test_rpng_ihdr_dimension_cap_reject_30000_squared_32bit);
#endif
   tcase_add_test(tc_core, test_rpng_ihdr_size_cap_reject_uint32_max);
   tcase_add_test(tc_core, test_rpng_ihdr_dimension_cap_accept_small);
#ifdef RPNG_WORKER_POOL
   tcase_add_test(tc_core, test_rpng_worker_reuse);
#endif
   tcase_add_test(tc_core, test_rpng_abandoned_decode_teardown_regular);
   tcase_add_test(tc_core, test_rpng_abandoned_decode_teardown_adam7);
   tcase_add_test(tc_core, test_rpng_ihdr_zero_dimensions_rejected);
   tcase_add_test(tc_core, test_rpng_first_row_filters);
   tcase_add_test(tc_core, test_rpng_set_output_stride);
   tcase_add_test(tc_core, test_rpng_set_output_refused);
   tcase_add_test(tc_core, test_rpng_get_info);
   tcase_add_test(tc_core, test_rpng_rgb16_channel_order);
   tcase_add_test(tc_core, test_rpng_narrow_filters);
   tcase_add_test(tc_core, test_rpng_gray_alpha_overlap);
   tcase_add_test(tc_core, test_rpng_palette_overlap);
   tcase_add_test(tc_core, test_rpng_palette_blocks);
   tcase_add_test(tc_core, test_rpng_palette_ring);
   tcase_add_test(tc_core, test_rpng_rgba_output_overlap);
   tcase_add_test(tc_core, test_rpng_rgba_ring);
   tcase_add_test(tc_core, test_rpng_inflate_tail);
   suite_add_tcase(s, tc_core);

   return s;
}

int main(void)
{
   int num_fail;
   Suite *s = create_suite();
   SRunner *sr = srunner_create(s);
   srunner_run_all(sr, CK_NORMAL);
   num_fail = srunner_ntests_failed(sr);
   srunner_free(sr);
   return (num_fail == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
