/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rinflate_window_test.c).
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
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Output-buffer handling of the built-in inflater (encodings/deflate.h).
 *
 * A stream full of back-references reaching up to 32 KiB is compressed
 * with rdeflate and decoded with rinflate in the ways callers drive it:
 *
 *   whole     - one output buffer for the whole stream, input fed in
 *               slices: the buffer stays bound across many calls.
 *   window    - an output window bound once and kept across many
 *               calls, rebound only when it fills (how the ZIP backend
 *               streams a member to disk): back-references from the
 *               new window into the old one must resolve.
 *   slice     - a fresh output slice bound before every call.
 *   dict      - the window lane after a dictionary primed the ring.
 *
 * Every lane compares the decoded bytes with the original.
 *
 *   margin    - short literals right before a long match near the end
 *               of the output: nothing is written behind it.
 *   small     - rdeflate writing through an output of a few bytes,
 *               rebound before every call, in each container: the
 *               stream must be the one written in one go.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <encodings/deflate.h>

#define DATA_SIZE (600 * 1024)

static unsigned failures = 0;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
         failures++; \
      } \
   } while (0)

static uint32_t lcg_state = 0x1234567u;

static uint32_t lcg(void)
{
   lcg_state = lcg_state * 1103515245u + 12345u;
   return lcg_state >> 8;
}

/* Runs of random bytes, copies from up to 32 KiB back and short-period
 * repeats, so the stream has matches at every distance class */
static void build_data(uint8_t *d, size_t len)
{
   size_t pos = 0;

   while (pos < len)
   {
      size_t run  = 16 + lcg() % 512;
      unsigned op = lcg() % 4;
      size_t i;

      if (run > len - pos)
         run = len - pos;

      if (op == 0 || pos < 1024)
      {
         for (i = 0; i < run; i++)
            d[pos + i] = (uint8_t)lcg();
      }
      else if (op == 3)
      {
         size_t period = 1 + lcg() % 7;
         for (i = 0; i < run; i++)
            d[pos + i] = (i < period) ? (uint8_t)lcg() : d[pos + i - period];
      }
      else
      {
         size_t max  = pos < 32768 ? pos : 32768;
         size_t dist = 1 + lcg() % max;
         for (i = 0; i < run; i++)
            d[pos + i] = d[pos + i - dist];
      }
      pos += run;
   }
}

static bool compress_raw(const uint8_t *in, size_t in_len,
      uint8_t **out, size_t *out_len)
{
   size_t cap  = in_len + in_len / 8 + 4096;
   size_t used = 0;
   void *z     = rdeflate_new(6, -15);
   uint8_t *buf;

   if (!z)
      return false;
   if (!(buf = (uint8_t*)malloc(cap)))
   {
      rdeflate_free(z);
      return false;
   }

   rdeflate_set_in(z, in, in_len);
   rdeflate_finish(z);
   for (;;)
   {
      size_t r = 0, w = 0;
      int st;

      rdeflate_set_out(z, buf + used, cap - used);
      st    = rdeflate_process(z, &r, &w);
      used += w;
      if (st == RDEFLATE_PROCESS_END)
         break;
      if (st == RDEFLATE_PROCESS_ERROR || used == cap)
      {
         free(buf);
         rdeflate_free(z);
         return false;
      }
   }

   rdeflate_free(z);
   *out     = buf;
   *out_len = used;
   return true;
}

/* Decodes @comp into @dst through an output window of @win bytes fed
 * @in_slice bytes of input at a time.  With @rebind_each_call the
 * window is bound before every call; otherwise it stays bound until it
 * fills.  @skip leading bytes of the original are primed as a
 * dictionary instead of decoded.  Returns the bytes decoded, or
 * (size_t)-1 on a decoder error or a stream that does not end. */
/* borrow selects owned history (0), a ring from the start (1),
 * a ring after the first window (2), or release after a short wrap (3). */
static size_t decode(const uint8_t *comp, size_t comp_len,
      uint8_t *dst, size_t dst_len, size_t win, size_t in_slice,
      bool rebind_each_call, unsigned borrow, bool defer_window,
      const uint8_t *dict, size_t dict_len)
{
   size_t total  = 0;
   size_t filled = 0;
   size_t in_pos = 0;
   bool ended    = false;
   void *z       = rinflate_new(-15);
   uint8_t *wbuf = (uint8_t*)malloc(win);

   if (!z || !wbuf)
   {
      free(wbuf);
      rinflate_free(z);
      return (size_t)-1;
   }

   if (dict)
      rinflate_set_dictionary(z, dict, dict_len);
   /* Grow the first deferred binding in steps. Subsequent ones
    * exercise the fixed-size API after replacing the filled buffer. */
   rinflate_set_out(z, wbuf, defer_window ? win / 2 : win);
   if (defer_window && (rinflate_defer_window_until(z, win / 2 - 1)
         || !rinflate_defer_window_until(z, win)))
      goto fail;
   if ((borrow == 1 || borrow == 3)
         && !rinflate_use_output_ring(z, (uint32_t)win))
      goto fail;

   while (!ended && in_pos < comp_len)
   {
      size_t n = comp_len - in_pos;
      if (n > in_slice)
         n = in_slice;
      rinflate_set_in(z, comp + in_pos, n);
      in_pos += n;

      for (;;)
      {
         size_t r = 0, w = 0;
         int st;

         if (filled == win || (rebind_each_call && filled)
               || (borrow == 3 && total == win && filled == 257))
         {
            if (total + filled > dst_len)
               goto fail;
            memcpy(dst + total, wbuf, filled);
            total += filled;
            filled = 0;
            if (borrow == 3 && total == win + 257)
            {
               if (!rinflate_release_ring(z) || rinflate_release_ring(z))
                  goto fail;
               borrow = 0;
            }
            /* Overwritten before the next call, so a decoder reading
             * history back out of the old window sees garbage */
            if (!borrow || (borrow == 2 && total == win))
               memset(wbuf, 0xA5, win);
            rinflate_set_out(z, wbuf, borrow == 3 ? 257 : win);
            if (borrow == 2 && total == win
                  && !rinflate_finish_in_ring(z, (uint32_t)win))
               goto fail;
            if (defer_window && !rinflate_defer_window(z))
               goto fail;
         }

         if (defer_window && !total && filled == win / 2)
            rinflate_extend_out(z, win);
         st      = rinflate_process(z, &r, &w);
         filled += w;
         if (st == RDEFLATE_PROCESS_ERROR)
            goto fail;
         if (st == RDEFLATE_PROCESS_END)
         {
            ended = true;
            break;
         }
         if (r == 0 && w == 0)
            break;
      }
   }

   if (!ended || total + filled > dst_len)
      goto fail;
   memcpy(dst + total, wbuf, filled);
   total += filled;

   free(wbuf);
   rinflate_free(z);
   return total;

fail:
   free(wbuf);
   rinflate_free(z);
   return (size_t)-1;
}

static void lane(const char *name, const uint8_t *comp, size_t comp_len,
      const uint8_t *orig, size_t orig_len, uint8_t *dst,
      size_t win, size_t in_slice, bool rebind_each_call)
{
   size_t got;
   bool same;

   memset(dst, 0, orig_len);
   got  = decode(comp, comp_len, dst, orig_len, win, in_slice,
         rebind_each_call, false, false, NULL, 0);
   same = (got == orig_len) && !memcmp(dst, orig, orig_len);
   printf("[%-6s] window %7lu, input slices %6lu: %s\n", name,
         (unsigned long)win, (unsigned long)in_slice,
         same ? "matches" : "differs");
   CHECK(same, "decoded bytes differ from the original");
}

/* Compresses @in with @window_bits through an output of @slice bytes,
 * bound before every call, into @out.  Returns the stream's length, or
 * (size_t)-1 on an error, an overrun of @cap or a stream that does not
 * end. */
static size_t deflate_sliced(const uint8_t *in, size_t in_len,
      int window_bits, size_t slice, uint8_t *out, size_t cap)
{
   size_t used = 0;
   unsigned calls;
   void *z     = rdeflate_new(6, window_bits);

   if (!z)
      return (size_t)-1;
   rdeflate_set_in(z, in, in_len);
   rdeflate_finish(z);
   for (calls = 0; calls < 4000000; calls++)
   {
      size_t r = 0, w = 0;
      size_t n = cap - used;
      int st;

      if (n > slice)
         n = slice;
      rdeflate_set_out(z, out + used, n);
      st    = rdeflate_process(z, &r, &w);
      used += w;
      if (st == RDEFLATE_PROCESS_END)
      {
         rdeflate_free(z);
         return used;
      }
      if (st == RDEFLATE_PROCESS_ERROR || used == cap)
         break;
   }
   rdeflate_free(z);
   return (size_t)-1;
}

/* Inflates @comp, one call, and compares it with @orig */
static bool inflate_matches(const uint8_t *comp, size_t comp_len,
      int window_bits, const uint8_t *orig, size_t orig_len, uint8_t *dst)
{
   size_t r = 0, w = 0;
   int st;
   void *z = rinflate_new(window_bits);

   if (!z)
      return false;
   rinflate_set_in(z, comp, comp_len);
   rinflate_set_out(z, dst, orig_len + 1);
   st = rinflate_process(z, &r, &w);
   rinflate_free(z);
   return st == RDEFLATE_PROCESS_END && r == comp_len && w == orig_len
      && !memcmp(dst, orig, orig_len);
}

static void small_out_lanes(const uint8_t *orig, uint8_t *dst)
{
   static const int    wbits[]  = { -15, 15, 31 };
   static const size_t lens[]   = { 0, 1, 100, 5000, 70000 };
   static const size_t slices[] = { 1, 2, 3, 7 };
   size_t cap    = 70000 + 70000 / 8 + 4096;
   uint8_t *one  = (uint8_t*)malloc(cap);
   uint8_t *part = (uint8_t*)malloc(cap);
   size_t i, j, k;

   if (!one || !part)
   {
      CHECK(0, "out of memory");
      free(one);
      free(part);
      return;
   }
   for (i = 0; i < sizeof(wbits) / sizeof(wbits[0]); i++)
      for (j = 0; j < sizeof(lens) / sizeof(lens[0]); j++)
      {
         size_t whole = deflate_sliced(orig, lens[j], wbits[i],
               cap, one, cap);
         CHECK(whole != (size_t)-1, "one-shot compress failed");
         if (whole == (size_t)-1)
            continue;
         CHECK(inflate_matches(one, whole, wbits[i], orig, lens[j], dst),
               "one-shot stream does not decode to its input");
         for (k = 0; k < sizeof(slices) / sizeof(slices[0]); k++)
         {
            size_t got = deflate_sliced(orig, lens[j], wbits[i],
                  slices[k], part, cap);
            bool same  = got == whole && !memcmp(part, one, whole);
            printf("[small ] bits %3d, %6lu bytes, output %lu at a time: %s\n",
                  wbits[i], (unsigned long)lens[j], (unsigned long)slices[k],
                  same ? "matches" : "differs");
            CHECK(same, "sliced output differs from the one-shot stream");
         }
      }
   free(one);
   free(part);
}

/* Exercise the scalar tail and the packed loop with the same codes.
 * The dynamic blocks encode 'A', length 3, then one of two distances.
 * The low distance repeats 'A'. The high one is reserved. */
static void reserved_codes(void)
{
   static const uint8_t blocks[][32] = {
      { 0x1b, 0x03 }, /* fixed 286 */
      { 0x1b, 0x07 }, /* fixed 287 */
      { 0x0d, 0xde, 0x81, 0, 0, 0, 0, 0x80, 0x20, 0xb6, 0xfc, 0xa5,
        0x3e, 0x92, 0x3c }, /* dynamic distance 30 */
      { 0x0d, 0xdf, 0x81, 0, 0, 0, 0, 0x80, 0x20, 0xb6, 0xfc, 0xa5,
        0x3e, 0x93, 0x3c }  /* dynamic distance 31 */
   };
   uint8_t dst[512], src[32];
   unsigned i, lane;
   void *z = rinflate_new(-15);
   CHECK(z != NULL, "create inflater for reserved codes");
   if (!z)
      return;
   for (lane = 0; lane < 2; lane++)
      for (i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++)
      {
         size_t rd, wr, cap = lane ? sizeof(dst) : 8;
         memcpy(src, blocks[i], sizeof(src));
         rinflate_reset(z, -15);
         rinflate_set_in(z, src, sizeof(src));
         rinflate_set_out(z, dst, cap);
         CHECK(rinflate_process(z, &rd, &wr) == RDEFLATE_PROCESS_ERROR,
               "reserved code accepted");
         if (i < 2)
            continue;
         src[14] &= 0xef; /* select distance 1 instead */
         rinflate_reset(z, -15);
         rinflate_set_in(z, src, sizeof(src));
         rinflate_set_out(z, dst, cap);
         CHECK(rinflate_process(z, &rd, &wr) == RDEFLATE_PROCESS_END
               && wr == 4 && !memcmp(dst, "AAAA", 4), "valid distance");
      }
   rinflate_free(z);
}

static void check_inflater_tail(void)
{
   void *tail = NULL;
   void *z;
   CHECK(!rinflate_alloc_with_tail((size_t)-1, &tail),
         "overflowing inflater allocation accepted");
   z = rinflate_alloc_with_tail(sizeof(void*), &tail);
   CHECK(z && tail, "inflater adapter allocation");
   if (z && tail)
   {
      *(void**)tail = z;
      rinflate_reset(z, -15);
      rinflate_reset(z, 31);
      CHECK(*(void**)tail == z, "reset overwrote adapter");
   }
   rinflate_free(z);
   /* Abandoning a stream before either buffer arrives is valid. */
   z = rinflate_alloc_with_tail(1, &tail);
   rinflate_free(z);
}

static void check_ring_limits(uint8_t *dst)
{
   size_t rd = 0, wr = 0;
   void *z = rinflate_new(-15);
   CHECK(z != NULL, "ring allocation");
   if (!z)
      return;
   /* A lent window belongs to just one decode. Rebinding after reset
    * must neither free the old storage nor retain a pointer to it. */
   rinflate_set_out(z, dst, 32767);
   CHECK(!rinflate_borrow_window(z), "undersized window accepted");
   rinflate_set_out(z, dst, 32768);
   CHECK(rinflate_borrow_window(z), "window loan rejected");
   rinflate_set_out(z, dst + 32768, 32768);
   CHECK(!rinflate_borrow_window(z), "second window loan accepted");
   rinflate_reset(z, -15);
   rinflate_set_out(z, dst + 32768, 32768);
   CHECK(rinflate_borrow_window(z), "window retained across reset");
   /* A final stored block split after its first payload byte. */
   {
      static const uint8_t input[] = { 1, 3, 0, 252, 255, 'a', 'b', 'c' };
      rinflate_set_out(z, dst, 3);
      CHECK(!rinflate_use_output_history(z, 4), "mismatched history size accepted");
      CHECK(rinflate_use_output_history(z, 3), "short output history rejected");
      rinflate_set_in(z, input, 6);
      CHECK(rinflate_process(z, &rd, &wr) == RDEFLATE_PROCESS_NEXT && wr == 1,
            "short output suspension failed");
      rinflate_set_in(z, input + 6, 2);
      CHECK(rinflate_process(z, &rd, &wr) == RDEFLATE_PROCESS_END && wr == 2
            && !memcmp(dst, "abc", 3), "short output resume failed");
      rinflate_set_out(z, dst, 3);
      CHECK(rinflate_process(z, &rd, &wr) == RDEFLATE_PROCESS_ERROR,
            "short history wrap accepted");
      rinflate_reset(z, -15);
   }
   rinflate_set_out(z, dst, 65535);
   CHECK(!rinflate_use_output_ring(z, 65535), "short ring accepted");
   rinflate_set_out(z, dst, 65536);
   CHECK(rinflate_use_output_ring(z, 65536), "valid ring rejected");
   rinflate_set_out(z, dst, 65536);
   CHECK(rinflate_process(z, &rd, &wr) == RDEFLATE_PROCESS_ERROR,
         "early wrap accepted");
   rinflate_reset(z, -15);
   rinflate_set_out(z, dst, 65536);
   CHECK(rinflate_use_output_ring(z, 65536), "ring reset failed");
   rinflate_extend_out(z, 65537);
   CHECK(rinflate_process(z, &rd, &wr) == RDEFLATE_PROCESS_ERROR,
         "oversized ring extension accepted");
   rinflate_free(z);
}

typedef struct
{
   uint8_t data[1024];
   size_t bits;
} bit_writer_t;

static void put_bits(bit_writer_t *b, unsigned value, unsigned count)
{
   for (; count; count--, value >>= 1, b->bits++)
      if (value & 1)
         b->data[b->bits >> 3] |= (uint8_t)(1 << (b->bits & 7));
}

/* A dynamic block with a literal of one bit: @literals of them, a
 * match of 257 bytes from 1000 back, the end. */
static size_t margin_stream(bit_writer_t *b, unsigned literals)
{
   unsigned i;

   memset(b, 0, sizeof(*b));
   put_bits(b, 1 | (2 << 1), 3);
   put_bits(b, 286 - 257, 5);
   put_bits(b, 20 - 1, 5);
   put_bits(b, 18 - 4, 4);
   /* Code lengths 0, 1 and 2 are written as 0, 10 and 11. */
   for (i = 0; i < 18; i++)
      put_bits(b, i == 3 ? 1 : i == 15 || i == 17 ? 2 : 0, 3);
   for (i = 0; i < 286 + 20; i++)
   {
      if (i == 'a' || i == 286 + 19)
         put_bits(b, 1, 2);
      else if (i == 256 || i == 284)
         put_bits(b, 3, 2);
      else
         put_bits(b, 0, 1);
   }
   put_bits(b, 0, literals);
   put_bits(b, 3, 2);
   put_bits(b, 257 - 227, 5);
   put_bits(b, 0, 1);
   put_bits(b, 1000 - 769, 8);
   put_bits(b, 1, 2);
   return (b->bits + 7) >> 3;
}

/* The match copies in wide steps: not past the bound output, however
 * many literals went before it.  @first bytes go to a binding of their
 * own, so the match is read from the window or from the output. */
static void check_margin(size_t first)
{
   static bit_writer_t b;
   uint8_t head[2048], tail[2048];
   size_t before, room, i;
   unsigned damaged = 0, wrong = 0;

   for (before = first ? 0 : 1000; before < (first ? 80u : 1080u); before++)
      for (room = before + 257; room < before + 340; room++)
      {
         size_t rd = 0, wr = 0, len = margin_stream(&b, (unsigned)(first + before));
         void *z   = rinflate_new(-15);
         int st;

         if (!z)
         {
            CHECK(0, "create inflater for the margin");
            return;
         }
         memset(tail, 0xa5, sizeof(tail));
         /* Input beyond the stream keeps the fast loop running. */
         rinflate_set_in(z, b.data, len + 64);
         if (first)
         {
            rinflate_set_out(z, head, first);
            rinflate_process(z, &rd, &wr);
            wrong += wr != first;
            rinflate_set_in(z, b.data + rd, len + 64 - rd);
         }
         rinflate_set_out(z, tail, room);
         st     = rinflate_process(z, &rd, &wr);
         wrong += st != RDEFLATE_PROCESS_END || wr != before + 257;
         for (i = 0; i < before + 257; i++)
            wrong += tail[i] != 'a';
         for (i = room; i < room + 64; i++)
            damaged += tail[i] != 0xa5;
         rinflate_free(z);
      }
   printf("[margin] %4lu bytes bound before: %u wrong, %u behind the output\n",
         (unsigned long)first, wrong, damaged);
   CHECK(!wrong, "decoded bytes differ at the margin");
   CHECK(!damaged, "written behind the bound output");
}

int main(void)
{
   static const size_t windows[] = { 32768, 65536, 100003, 262144 };
   static const size_t slices[]  = { 4096, 131072 };
   uint8_t *orig = (uint8_t*)malloc(DATA_SIZE);
   uint8_t *dst  = (uint8_t*)malloc(DATA_SIZE);
   uint8_t *comp = NULL;
   size_t comp_len = 0;
   size_t i, j;

   if (!orig || !dst)
   {
      fprintf(stderr, "FAIL: out of memory\n");
      return 1;
   }

   check_inflater_tail();
   check_ring_limits(dst);
   check_margin(0);
   check_margin(2000);
   build_data(orig, DATA_SIZE);
   if (!compress_raw(orig, DATA_SIZE, &comp, &comp_len))
   {
      fprintf(stderr, "FAIL: could not compress the fixture\n");
      return 1;
   }
   printf("fixture: %lu bytes, %lu compressed\n",
         (unsigned long)DATA_SIZE, (unsigned long)comp_len);
   CHECK(comp_len < DATA_SIZE * 3 / 4, "fixture has too few matches");

   /* Force an output suspension during the first borrowed window.
    * Immediately overwrite each consumed prefix. Resuming must give
    * the same stream as uninterrupted input, including stored blocks. */
   {
      uint8_t *out = (uint8_t*)malloc(comp_len + 1);
      void *z = rdeflate_new(6, -15);
      size_t used = 0, pos = 0;
      int st = RDEFLATE_PROCESS_NEXT;
      memcpy(dst, orig, DATA_SIZE);
      if (out && z)
      {
         rdeflate_set_in(z, dst, DATA_SIZE);
         rdeflate_finish(z);
         while (st == RDEFLATE_PROCESS_NEXT && used < comp_len + 1)
         {
            size_t r = 0, w = 0;
            size_t room = comp_len + 1 - used;
            rdeflate_set_out(z, out + used, room > 113 ? 113 : room);
            st = rdeflate_process(z, &r, &w);
            if ((!r && !w) || r > DATA_SIZE - pos)
               break;
            memset(dst + pos, 0xa5, r);
            pos += r;
            used += w;
         }
      }
      CHECK(st == RDEFLATE_PROCESS_END && pos == DATA_SIZE
            && used == comp_len && !memcmp(out, comp, comp_len),
            "deflater retained consumed input after suspension");
      rdeflate_free(z);
      free(out);
   }

   for (j = 0; j < sizeof(slices) / sizeof(slices[0]); j++)
      lane("whole", comp, comp_len, orig, DATA_SIZE, dst,
            DATA_SIZE, slices[j], false);

   for (i = 0; i < sizeof(windows) / sizeof(windows[0]); i++)
      for (j = 0; j < sizeof(slices) / sizeof(slices[0]); j++)
         lane("window", comp, comp_len, orig, DATA_SIZE, dst,
               windows[i], slices[j], false);

   for (i = 1; i < sizeof(windows) / sizeof(windows[0]); i++)
   {
      size_t got = decode(comp, comp_len, dst, DATA_SIZE, windows[i],
            4096, false, true, false, NULL, 0);
      CHECK(got == DATA_SIZE && !memcmp(dst, orig, DATA_SIZE),
            "borrowed output ring differs");
      /* Switch to borrowing after overwriting the first binding. */
      got = decode(comp, comp_len, dst, DATA_SIZE, windows[i],
            257, false, 2, false, NULL, 0);
      CHECK(got == DATA_SIZE && !memcmp(dst, orig, DATA_SIZE),
            "switch to borrowed history differs");
   }

   CHECK(decode(comp, comp_len, dst, DATA_SIZE, 65536, 113,
            false, 3, false, NULL, 0) == DATA_SIZE
         && !memcmp(dst, orig, DATA_SIZE), "split ring history differs");

   /* Fragment the input, then overwrite each completed binding.
    * Short outputs also need history from more than one binding. */
   for (i = 8192; i <= 65536; i *= 2)
   {
      size_t got = decode(comp, comp_len, dst, DATA_SIZE, i, 257,
            false, false, true, orig, 123);
      CHECK(got == DATA_SIZE && !memcmp(dst, orig, DATA_SIZE),
            "deferred window differs after rebinding");
   }

   /* Replace a non-aligned dictionary in one commit, then decode
    * across the new history boundary at and above the window size. */
   for (i = 32768; i <= 32769; i++)
   {
      size_t got = decode(comp, comp_len, dst, DATA_SIZE, i, comp_len,
            false, false, false, orig, 123);
      CHECK(got == DATA_SIZE && !memcmp(dst, orig, DATA_SIZE),
            "full window replacement after a dictionary differs");
   }

   /* Suspend within dynamic headers while the two alphabets share storage. */
   lane("byte", comp, comp_len, orig, DATA_SIZE, dst, DATA_SIZE, 1, false);
   lane("slice", comp, comp_len, orig, DATA_SIZE, dst, 1000, 4096, true);
   /* Split long matches across short buffers and wrap the history ring. */
   lane("short", comp, comp_len, orig, DATA_SIZE, dst, 127, 4096, true);

   /* dict: a primed ring ahead of the stream must not shift where the
    * stream's own history lies once the window is rebound */
   {
      size_t got;
      memset(dst, 0, DATA_SIZE);
      got = decode(comp, comp_len, dst, DATA_SIZE, 65536, 4096, false, false, false,
            orig, 4096);
      printf("[dict  ] window   65536, input slices   4096: %s\n",
            (got == DATA_SIZE && !memcmp(dst, orig, DATA_SIZE))
            ? "matches" : "differs");
      CHECK(got == DATA_SIZE && !memcmp(dst, orig, DATA_SIZE),
            "decoded bytes differ after a dictionary");
   }

   /* A reset must both disable boundary reports and forget whether the
    * first boundary of the previous stream was already reported. */
   {
      void *z = rinflate_new(-15);
      size_t rd, wr;
      CHECK(z != NULL, "create inflater for reset");
      if (z)
      {
         for (i = 0; i < 3; i++)
         {
            int st;
            if (i)
               rinflate_reset(z, -15);
            if (i != 1)
               rinflate_set_stop_at_block(z, 1);
            rinflate_set_in(z, comp, comp_len);
            rinflate_set_out(z, dst, DATA_SIZE);
            st = rinflate_process(z, &rd, &wr);
            if (i == 1)
               CHECK(st == RDEFLATE_PROCESS_END && wr == DATA_SIZE
                     && !memcmp(dst, orig, DATA_SIZE), "reset clears stop mode");
            else
               CHECK(st == RDEFLATE_PROCESS_BLOCK && !wr,
                     "first boundary reported after reset");
         }
         rinflate_free(z);
      }
   }
   small_out_lanes(orig, dst);
   reserved_codes();

   free(comp);
   free(orig);
   free(dst);

   if (failures)
   {
      fprintf(stderr, "%u check(s) failed\n", failures);
      return 1;
   }
   printf("[pass] rinflate_window_test\n");
   return 0;
}
