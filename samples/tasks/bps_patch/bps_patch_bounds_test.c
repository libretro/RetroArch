/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (bps_patch_bounds_test.c).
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

/* Regression test for the .bps patch parser bounds in
 * tasks/task_patch.c::bps_apply_patch.
 *
 * The .bps format is a variable-length-integer-driven
 * stream of action commands operating on three buffers
 * (modify, source, target).  Pre-this-patch the action
 * loop performed every read/write without bounds:
 *
 *   case TARGET_READ:
 *     while (_len--) {
 *       uint8_t data = bps_read(&bps);
 *       bps.target_data[bps.output_offset++] = data;   // OOB write
 *       ...
 *     }
 *
 *   case SOURCE_COPY:
 *     bps.source_offset += offset;   // unbounded signed offset
 *     while (_len--) {
 *       uint8_t data = bps.source_data[bps.source_offset++];   // OOB read
 *       bps.target_data[bps.output_offset++] = data;   // OOB write
 *       ...
 *     }
 *
 * A malicious .bps patch could write attacker-chosen bytes
 * past the malloc'd target_data buffer (heap-buffer-overflow
 * WRITE), read past source_data (heap-info leak that flows
 * into target_data and the patch checksum, exposing heap
 * contents to a process that reads the patched output), and
 * read past modify_data via TARGET_READ when the per-command
 * _len exceeded the remaining bytes.
 *
 * Plus the size-prelude: the three variable-length integers
 * decoded immediately after the "BPS1" header (modify_source_
 * size, modify_target_size, modify_markup_size) had no upper
 * bound.  modify_target_size silently truncated to size_t on
 * 32-bit hosts producing a smaller allocation than
 * bps.target_length expected; modify_markup_size of UINT64_MAX
 * drove the markup-skip loop into reading the entire patch
 * buffer and beyond.
 *
 * Reachability: user has soft-patching enabled, places a
 * malicious .bps next to a ROM (or downloads a "ROM pack"
 * containing patches).  Same threat class as CDFS / CHD / BSV
 * file-load bugs.
 *
 * Fix: bound _len against (target_length - output_offset)
 * once at the top of each loop iteration; bound source/target
 * offset+_len against the respective buffers; bound the size
 * prelude against SIZE_MAX and remaining patch bytes.
 *
 * The applier is tasks/task_patch.c itself. Buffers are of exactly their
 * size, so that ASan sees a step past one, and leaks are failures too.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../patch_stream/task_patch_unit.h"

static int failures = 0;

static void put32(uint8_t *at, uint32_t v)
{
   int i;
   for (i = 0; i < 4; i++)
      at[i] = (uint8_t)(v >> (i * 8));
}

/* The commands at @patch + 7 up to @patch_len, less its last 12 bytes,
 * applied to @src for a target of @target_len: the header and the three
 * checksums are put around them here. @want is the target, or NULL where
 * only its size is asked. Returns the applier's verdict. */
static int run_apply(const uint8_t *patch, size_t patch_len,
      const uint8_t *src, size_t src_len, size_t target_len,
      const void *want)
{
   int      rv;
   uint8_t *target = NULL;
   uint64_t len    = 0;
   uint8_t *p      = (uint8_t*)malloc(patch_len + 1);
   uint8_t *s      = (uint8_t*)malloc(src_len ? src_len : 1);
   size_t   n      = patch_len + 1;

   if (!p || !s)
      exit(2);
   memcpy(p, "BPS1", 4);
   p[4] = (uint8_t)(0x80 | src_len);
   if (target_len < 128)
   {
      p[5] = (uint8_t)(0x80 | target_len);
      n--;
   }
   else
   {
      p[5] = (uint8_t)(target_len & 0x7f);
      p[6] = (uint8_t)(0x80 | ((target_len >> 7) - 1));
   }
   p[n - patch_len + 6] = 0x80;
   memcpy(p + (n - patch_len) + 7, patch + 7, patch_len - 7);
   if (src_len)
      memcpy(s, src, src_len);
   put32(p + n - 12, encoding_crc32(0, s, src_len));
   put32(p + n - 8, want ? encoding_crc32(0, (const uint8_t*)want, target_len) : 0);
   put32(p + n - 4, encoding_crc32(0, p, n - 4));

   /* A copy of exactly @n bytes */
   {
      uint8_t *exact = (uint8_t*)malloc(n);
      if (!exact)
         exit(2);
      memcpy(exact, p, n);
      rv = bps_apply_patch(exact, n, s, src_len, &target, &len);
      free(exact);
   }
   if (rv == PATCH_SUCCESS
         && (len != target_len || !want || memcmp(target, want, target_len)))
      rv = PATCH_UNKNOWN;
   free(target);
   free(p);
   free(s);
   return rv;
}

/* Room for the header, which run_apply() writes */
static size_t put_header(uint8_t *out)
{
   memset(out, 0, 7);
   return 7;
}

/* ---- tests ------------------------------------------------ */

static void test_target_read_oob_write_rejected(void)
{
   /* Craft: TARGET_READ command with _len = 32 (encoded as 0xFD).
    * Target buffer is 4 bytes.  Pre-fix: 32 bytes written into a
    * 4-byte allocation (heap-buffer-overflow WRITE).  Post-fix:
    * the top-of-loop bound rejects with PATCH_TARGET_INVALID. */
   uint8_t patch[64];
   size_t off = put_header(patch);
   int    i, rv;
   patch[off++] = 0xFD;  /* mode=1 (TARGET_READ), _len = (125>>2)+1 = 32 */
   for (i = 0; i < 32; i++)
      patch[off++] = (uint8_t)(0xAA + i);
   for (i = 0; i < 12; i++)
      patch[off++] = 0;  /* trailing checksums (12 bytes) */

   rv = run_apply(patch, off, NULL, 0, 4, NULL);
   if (rv != PATCH_TARGET_INVALID)
   {
      printf("[ERROR] TARGET_READ with _len=32 into target=4 was accepted\n");
      failures++;
   }
   else
      printf("[SUCCESS] TARGET_READ over-length rejected without OOB write\n");
}

static void test_source_copy_oob_read_rejected(void)
{
   /* SOURCE_COPY with offset = 100 against a source of 8 bytes.
    * After the offset, source_offset = 100 > source_length = 8
    * which the new bound rejects.  Pre-fix this would have run
    * source_data[100++] for _len iterations -- heap-buffer-
    * overflow READ. */
   uint8_t patch[64], src[8] = {1,2,3,4,5,6,7,8};
   size_t off = put_header(patch);
   int rv, i;
   /* Encode: mode=SOURCE_COPY (2), _len=4.
    * stored_len = ((4-1) << 2) | 2 = 14 = 0x0E.
    * High bit not set, so it's not a single-byte encoding.
    * For the test we want a single-byte command so just use
    * 0x8E (14 + 0x80). bps_decode: x=0x8E, x&0x7F=0x0E, data=14,
    * x&0x80=>break.  So _len=4, mode=2. */
   patch[off++] = 0x8E;
   /* offset = 200 (positive, so encoded value = 200<<1 = 400).
    * 400 > 127 so multi-byte: low 7 bits = 400 & 0x7f = 16 (0x10),
    * second byte = (400>>7)+something... easier to use a small
    * positive offset directly.  offset = 100 -> encoded = 200.
    * 200 > 127 so 2-byte encoding:
    *   first byte: 200 & 0x7F = 72 = 0x48 (high bit clear)
    *   shift <<= 7 (=128), data += 128 => data = 72 + 128 = 200
    *   ... wait that's the decoder, not the encoder.
    * For decoder result 200:
    *   byte 1: x1 (high bit clear), data += x1 * 1 = x1, then shift=128, data += 128
    *   byte 2: x2 (high bit set), data += (x2 & 0x7F) * 128
    *   want data = 200
    *   200 = x1 + 128 + (x2 & 0x7F) * 128
    *      = x1 + 128 * (1 + (x2 & 0x7F))
    *   if x2 & 0x7F = 0, then 200 = x1 + 128, x1 = 72.
    *   So bytes: 0x48, 0x80 (x1=0x48, x2=0x80).  Verify:
    *   data=0, shift=1; read 0x48, data += 0x48*1 = 72, no high bit, shift<<=7 (=128), data += 128 = 200, loop;
    *   read 0x80, data += 0 * 128 = 200, high bit => break.  ✓ */
   patch[off++] = 0x48;
   patch[off++] = 0x80;
   /* trailing 12 bytes */
   for (i = 0; i < 12; i++)
      patch[off++] = 0;

   rv = run_apply(patch, off, src, sizeof(src), 256, NULL);
   if (rv != PATCH_SOURCE_INVALID)
   {
      printf("[ERROR] SOURCE_COPY with offset=100 vs src=8 was accepted\n");
      failures++;
   }
   else
      printf("[SUCCESS] SOURCE_COPY over-length rejected without OOB read\n");
}

static void test_legitimate_target_read_succeeds(void)
{
   /* TARGET_READ with _len=4 into target=4. */
   uint8_t patch[64];
   size_t off = put_header(patch);
   int rv, i;
   /* _len=4: stored = (3<<2)|1 = 13.  Single byte 0x8D. */
   patch[off++] = 0x8D;
   patch[off++] = 'A'; patch[off++] = 'B';
   patch[off++] = 'C'; patch[off++] = 'D';
   for (i = 0; i < 12; i++)
      patch[off++] = 0;

   rv = run_apply(patch, off, NULL, 0, 4, "ABCD");
   if (rv != PATCH_SUCCESS)
   {
      printf("[ERROR] legitimate TARGET_READ rv=%d\n", rv);
      failures++;
   }
   else
      printf("[SUCCESS] legitimate TARGET_READ accepted\n");
}

static void test_legitimate_source_copy_succeeds(void)
{
   uint8_t patch[64], src[8] = {1,2,3,4,5,6,7,8};
   size_t off = put_header(patch);
   int rv, i;
   /* SOURCE_COPY mode=2, _len=4 -> stored = (3<<2)|2 = 14, byte 0x8E */
   patch[off++] = 0x8E;
   /* offset = 0: encoded value = 0, single-byte 0x80 */
   patch[off++] = 0x80;
   for (i = 0; i < 12; i++)
      patch[off++] = 0;

   rv = run_apply(patch, off, src, sizeof(src), 4, src);
   if (rv != PATCH_SUCCESS)
   {
      printf("[ERROR] legitimate SOURCE_COPY rv=%d\n", rv);
      failures++;
   }
   else
      printf("[SUCCESS] legitimate SOURCE_COPY accepted\n");
}

static void test_target_read_at_exact_capacity(void)
{
   /* TARGET_READ with _len exactly equal to target_length.
    * Should succeed (boundary). */
   uint8_t patch[64];
   size_t off = put_header(patch);
   int rv, i;
   /* _len=8: stored=(7<<2)|1=29, byte 0x9D */
   patch[off++] = 0x9D;
   for (i = 0; i < 8; i++)
      patch[off++] = 'X';
   for (i = 0; i < 12; i++)
      patch[off++] = 0;

   rv = run_apply(patch, off, NULL, 0, 8, "XXXXXXXX");
   if (rv != PATCH_SUCCESS)
   {
      printf("[ERROR] boundary TARGET_READ (_len=target_length=8) rejected, rv=%d\n", rv);
      failures++;
   }
   else
      printf("[SUCCESS] boundary TARGET_READ (_len=target_length) accepted\n");
}

static void check(const char *what, int rv, int want)
{
   if (rv != want)
   {
      printf("[ERROR] %s: verdict %d, not %d\n", what, rv, want);
      failures++;
   }
   else
      printf("[SUCCESS] %s\n", what);
}

static void test_target_copy(void)
{
   uint8_t patch[64];
   uint8_t want[40];
   size_t  off, i;

   /* "AB", then 30 from where it starts: the run repeats itself */
   off          = put_header(patch);
   patch[off++] = 0x80 | (1 << 2) | 1;
   patch[off++] = 'A';
   patch[off++] = 'B';
   patch[off++] = 0x80 | (29 << 2 & 0x7f) | 3;
   patch[off++] = 0x80;
   memset(patch + off, 0, 12);
   for (i = 0; i < 32; i++)
      want[i] = (i & 1) ? 'B' : 'A';
   check("TARGET_COPY of a run into itself",
         run_apply(patch, off + 12, NULL, 0, 32, want), PATCH_SUCCESS);

   /* Four from four ahead of the output, which nothing has written: zero.
    * And from two ahead, where the spans overlap the other way. */
   for (off = 8; off >= 4; off -= 4)
   {
      size_t n = put_header(patch);
      patch[n++] = 0x80 | (3 << 2) | 3;
      patch[n++] = (uint8_t)(0x80 | off);
      memset(patch + n, 0, 12);
      memset(want, 0, sizeof(want));
      check(off == 8 ? "TARGET_COPY from ahead of the output"
            : "TARGET_COPY from just ahead of the output",
            run_apply(patch, n + 12, NULL, 0, 16, want), PATCH_SUCCESS);
   }
}

static void test_target_cut_short(void)
{
   /* One command for 4 of 16 bytes: the rest is zero, and counts */
   static const uint8_t want[16] = { 'A', 'B', 'C', 'D' };
   uint8_t patch[64];
   size_t off = put_header(patch);
   memset(patch + off, 0, sizeof(patch) - off);
   patch[off++] = 0x8D;
   memcpy(patch + off, "ABCD", 4);
   off += 4 + 12;
   check("a target only partly written",
         run_apply(patch, off, NULL, 0, 16, want), PATCH_SUCCESS);
}

static void test_refused_leaves_content(void)
{
   /* A target allocated and then refused: the content stays as it was,
    * and nothing is left behind (LeakSanitizer) */
   uint8_t  patch[19 + 5];
   ssize_t  size = 4;
   uint8_t *buf  = (uint8_t*)malloc(4);
   if (!buf)
      exit(2);
   memcpy(buf, "abcd", 4);
   memcpy(patch, "BPS1\x84\xff\x80\x8d" "ABCD", 12);
   put32(patch + 12, encoding_crc32(0, buf, 4));
   put32(patch + 16, 0);
   put32(patch + 20, encoding_crc32(0, patch, 20));
   check("a refused patch leaves the content",
            !apply_patch_content(&buf, &size, "BPS", "x", bps_apply_patch,
               patch, sizeof(patch))
         && size == 4 && !memcmp(buf, "abcd", 4), 1);
   free(buf);
}

int main(void)
{
   test_target_read_oob_write_rejected();
   test_source_copy_oob_read_rejected();
   test_legitimate_target_read_succeeds();
   test_legitimate_source_copy_succeeds();
   test_target_read_at_exact_capacity();
   test_target_copy();
   test_target_cut_short();
   test_refused_leaves_content();

   if (failures)
   {
      printf("\n%d bps_patch_bounds test(s) failed\n", failures);
      return 1;
   }
   printf("\nAll bps_patch_bounds regression tests passed.\n");
   return 0;
}
