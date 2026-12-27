/* Copyright  (C) 2010-2024 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (trans_stream_deflate.c).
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

/* A trans_stream backend built on the clean-room, zlib-free DEFLATE codec in
 * encodings/deflate.c.  It provides the same deflate/inflate transcoding
 * service as the zlib backend, so RetroArch's compression paths (rzip,
 * rpng, netplay) work with no external zlib dependency. */

#include <stdlib.h>
#include <string.h>

#include <encodings/deflate.h>
#include <streams/trans_stream.h>

struct deflate_trans_stream
{
   void    *stream;       /* rdeflate/rinflate handle                     */
   void    *idle;         /* finalized codec, only while stream is NULL */
   int      window_bits;
   int      level;
   int      is_inflate;
   uint32_t in_size;      /* size of the buffer last given to set_in       */
   uint32_t in_done;      /* input consumed so far from the current set_in  */
};

static void *deflate_trans_stream_new(void)
{
   struct deflate_trans_stream *st;
   void *tail;
   void *codec = rdeflate_alloc_with_tail(sizeof(*st), &tail);
   if (!codec)
      return NULL;
   st = (struct deflate_trans_stream*)tail;
   st->idle = codec;
   st->window_bits = 15;   /* zlib-wrapped by default                     */
   st->level       = 9;
   st->is_inflate  = 0;
   return (void*)st;
}

static void *inflate_trans_stream_alloc(size_t extra)
{
   struct deflate_trans_stream *st;
   void *tail;
   void *codec;
   if (extra > (size_t)-1 - sizeof(*st))
      return NULL;
   codec = rinflate_alloc_with_tail(sizeof(*st) + extra, &tail);
   if (!codec)
      return NULL;
   /* The first buffer activates the codec with the requested wrapper.
    * Only clear the adapter, leaving the decode tables untouched. */
   st = (struct deflate_trans_stream*)tail;
   memset(st, 0, sizeof(*st));
   st->idle = codec;
   st->window_bits = 15;
   st->is_inflate  = 1;
   return (void*)st;
}

static void *inflate_trans_stream_new(void)
{
   return inflate_trans_stream_alloc(0);
}

void *trans_stream_inflate_with_tail(size_t bytes, void **tail)
{
   struct deflate_trans_stream *st;
   if (!tail || bytes > (size_t)-1 - 15)
      return NULL;
   st = (struct deflate_trans_stream*)inflate_trans_stream_alloc(bytes + 15);
   if (st)
      *tail = (void*)(((uintptr_t)(st + 1) + 15) & ~(uintptr_t)15);
   return st;
}

static void deflate_trans_stream_free(void *data)
{
   struct deflate_trans_stream *st = (struct deflate_trans_stream*)data;
   if (!st)
      return;
   if (st->is_inflate)
   {
      /* st lives in the inflater allocation. */
      rinflate_free(st->stream ? st->stream : st->idle);
      return;
   }
   rdeflate_free(st->stream ? st->stream : st->idle);
}

static bool deflate_define(void *data, const char *prop, uint32_t val)
{
   struct deflate_trans_stream *st = (struct deflate_trans_stream*)data;
   if (!st)
      return false;
   if (strcmp(prop, "level") == 0)
   {
      st->level = (int)val;
      return true;
   }
   else if (strcmp(prop, "window_bits") == 0)
   {
      st->window_bits = (int)val;
      return true;
   }
   return false;
}

static bool inflate_define(void *data, const char *prop, uint32_t val)
{
   struct deflate_trans_stream *st = (struct deflate_trans_stream*)data;
   if (!st)
      return false;
   if (strcmp(prop, "window_bits") == 0)
   {
      st->window_bits = (int)val;
      return true;
   }
   if (strcmp(prop, "extend_out") == 0 && st->stream)
   {
      rinflate_extend_out(st->stream, val);
      return true;
   }
   if (strcmp(prop, "borrow_window") == 0)
      return rinflate_borrow_window(st->stream) != 0;
   if (strcmp(prop, "release_ring") == 0)
      return rinflate_release_ring(st->stream) != 0;
   if (strcmp(prop, "finish_in_ring") == 0)
      return rinflate_finish_in_ring(st->stream, val) != 0;
   if (strcmp(prop, "defer_window") == 0)
      return rinflate_defer_window_until(st->stream, val) != 0;
   if (strcmp(prop, "output_history") == 0)
      return rinflate_use_output_history(st->stream, val) != 0;
   if (strcmp(prop, "output_ring") == 0)
      return rinflate_use_output_ring(st->stream, val) != 0;
   return false;
}

/* Start the next independent stream on whichever buffer arrives
 * first. A caller may change window_bits between frames. */
static void deflate_prepare(struct deflate_trans_stream *st)
{
   st->stream = st->idle;
   st->idle = NULL;
   if (st->is_inflate)
      rinflate_reset(st->stream, st->window_bits);
   else
      rdeflate_reset(st->stream, st->level, st->window_bits);
}

static void deflate_set_in(void *data, const uint8_t *in, uint32_t in_size)
{
   struct deflate_trans_stream *st = (struct deflate_trans_stream*)data;
   if (!st)
      return;
   if (!st->stream)
      deflate_prepare(st);
   st->in_size = in_size;
   st->in_done = 0;
   if (st->stream)
      rdeflate_set_in(st->stream, in, (size_t)in_size);
}

static void inflate_set_in(void *data, const uint8_t *in, uint32_t in_size)
{
   struct deflate_trans_stream *st = (struct deflate_trans_stream*)data;
   if (!st)
      return;
   if (!st->stream)
      deflate_prepare(st);
   st->in_size = in_size;
   st->in_done = 0;
   if (st->stream)
      rinflate_set_in(st->stream, in, (size_t)in_size);
}

static void deflate_set_out(void *data, uint8_t *out, uint32_t out_size)
{
   struct deflate_trans_stream *st = (struct deflate_trans_stream*)data;
   if (!st)
      return;
   /* Create the codec lazily here too: callers may set the output buffer
    * before the first set_in (the zlib backend tolerates this because its
    * z_stream always exists). */
   if (!st->stream)
      deflate_prepare(st);
   if (!st->stream)
      return;
   if (st->is_inflate)
      rinflate_set_out(st->stream, out, (size_t)out_size);
   else
      rdeflate_set_out(st->stream, out, (size_t)out_size);
}

static bool deflate_trans(
      void *data, bool flush,
      uint32_t *rd, uint32_t *wn,
      enum trans_stream_error *err)
{
   struct deflate_trans_stream *st = (struct deflate_trans_stream*)data;
   size_t read_amt = 0, wrote_amt = 0;
   int status;

   if (!st || !st->stream)
   {
      if (err)
         *err = TRANS_STREAM_ERROR_INVALID;
      return false;
   }

   /* `flush` means the caller has supplied all remaining input in the
    * current buffer and wants the stream finalized. */
   if (flush && !st->is_inflate)
      rdeflate_finish(st->stream);

   /* The codec's process() already loops internally -- ingesting input,
    * parsing, emitting blocks and sliding its window -- until either the
    * output buffer fills or the stream ends.  One call therefore consumes
    * as much of the provided input as the output room allows. */
   {
      size_t r = 0, w = 0;
      if (st->is_inflate)
         status = rinflate_process(st->stream, &r, &w);
      else
         status = rdeflate_process(st->stream, &r, &w);
      read_amt  = r;
      wrote_amt = w;
      st->in_done += (uint32_t)r;
   }

   if (rd)
      *rd = (uint32_t)read_amt;
   if (wn)
      *wn = (uint32_t)wrote_amt;

   if (status == RDEFLATE_PROCESS_ERROR)
   {
      if (err)
         *err = TRANS_STREAM_ERROR_OTHER;
      return false;
   }

   if (status == RDEFLATE_PROCESS_END)
   {
      if (flush)
      {
         st->idle = st->stream;
         st->stream = NULL;
      }
      if (err)
         *err = TRANS_STREAM_ERROR_NONE;
      return true;
   }

   /* status == RDEFLATE_PROCESS_NEXT: more work remains.  If any input is
    * still unconsumed the caller must not advance past it.  Because a
    * caller may invoke trans() several times for one set_in (re-pointing
    * the output on each BUFFER_FULL), the test uses the cumulative input
    * consumed since the last set_in, not just this call's amount.  When
    * output filled with input still pending, report BUFFER_FULL so the
    * caller drains and retries; once all input is consumed, report AGAIN
    * (the codec may be holding buffered data awaiting more input or a
    * finalizing flush -- the normal "send more" signal). */
   if (st->in_done < st->in_size)
   {
      if (err)
         *err = TRANS_STREAM_ERROR_BUFFER_FULL;
      return false;
   }

   if (err)
      *err = TRANS_STREAM_ERROR_AGAIN;
   return true;
}

/* The built-in inflater rewinds in place (rinflate_reset), keeping its
 * 32 KB window and tables. An idle inflater resets on its next buffer. */
static void inflate_reset(void *data)
{
   struct deflate_trans_stream *st = (struct deflate_trans_stream*)data;
   if (!st)
      return;
   if (st->stream)
      rinflate_reset(st->stream, st->window_bits);
   st->in_size  = 0;
   st->in_done  = 0;
}

extern const struct trans_stream_backend deflate_deflate_backend;
extern const struct trans_stream_backend deflate_inflate_backend;

const struct trans_stream_backend deflate_deflate_backend = {
   "deflate_deflate",
   &deflate_inflate_backend,
   deflate_trans_stream_new,
   deflate_trans_stream_free,
   deflate_define,
   deflate_set_in,
   deflate_set_out,
   deflate_trans,
   NULL
};

const struct trans_stream_backend deflate_inflate_backend = {
   "deflate_inflate",
   &deflate_deflate_backend,
   inflate_trans_stream_new,
   deflate_trans_stream_free,
   inflate_define,
   inflate_set_in,
   deflate_set_out,
   deflate_trans,
   inflate_reset
};
