/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (archive_file_bz2.c).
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

/* .bz2 files: one bzip2 stream, standing for the file named as the
 * .bz2 is without its extension. A stream does not say how long it
 * decodes to, so it is decoded when it is listed, a block at a time,
 * for its size and CRC; a member that comes to no more than
 * ARCHIVE_BZ2_KEEP octets is kept for the extraction that usually
 * follows, a bigger one is decoded again when it is extracted, to its
 * file a block at a time. The stream is decoded where the file stream
 * lends it whole, or else read through a ring that holds at least the
 * most a block can take ahead of the decoder. */

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <file/archive_file.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <encodings/crc32.h>
#include <encodings/rbzip2.h>
#include <string/stdstring.h>
#include <compat/strl.h>

#ifndef ARCHIVE_BZ2_KEEP
#define ARCHIVE_BZ2_KEEP  (8 * 1024 * 1024)
#endif

/* How far the stream is read ahead of the decoder, in a ring of twice
 * it */
#ifndef ARCHIVE_BZ2_AHEAD
#define ARCHIVE_BZ2_AHEAD RBZIP2_AHEAD
#endif

/* The stream, a block at a time */
struct bz2_src
{
   rbzip2_t *bz;
   RFILE    *file;
   const uint8_t *prefix; /* borrowed until the next stream call */
   uint8_t  *ring;
   uint64_t  origin;    /* file offset at ring index zero */
   uint64_t  at;        /* end of available input */
   uint64_t  size;
   size_t    cap;       /* the ring's */
};

struct bz2_file_context
{
   file_archive_transfer_t *state;
   struct bz2_src src;
   uint8_t *data;             /* the member, kept or decoded whole */
   size_t   size;
   char     inner_filename[PATH_MAX_LENGTH];
   bool     parsed;
   bool     streaming;        /* extracting to the sink a block a call */
};

/* The member's name: the .bz2's without its extension */
static void bz2_inner_filename(const char *path, char *s, size_t len)
{
   char *ext;
   strlcpy(s, path_basename(path), len);
   if ((ext = strrchr(s, '.')) && string_is_equal_noncase(ext, ".bz2"))
      *ext = '\0';
}

/* The ring read on, up to a whole ring past @taken or the end */
static bool bz2_fill(struct bz2_src *s, uint64_t taken)
{
   uint64_t to = taken + s->cap;
   if (to > s->size)
      to = s->size;
   /* The decoder owns the stream from begin through the last block.
    * Each lend and read has already advanced it to s->at. */
   while (s->at < to)
   {
      size_t at = (size_t)((s->at - s->origin) % s->cap);
      size_t n  = s->cap - at;
      int64_t got;
      if (n > to - s->at)
         n = (size_t)(to - s->at);
      got = filestream_read(s->file, s->ring + at, (int64_t)n);
      if (got <= 0 || (uint64_t)got > n)
         return false;
      s->at += (uint64_t)got;
   }
   return true;
}

/* Start the ring at the first unread byte. Preserve any remainder
 * of the loan and rebind the decoder before reading invalidates it. */
static bool bz2_start_ring(struct bz2_src *s, uint64_t taken)
{
   size_t cap = 2 * (size_t)ARCHIVE_BZ2_AHEAD;
   size_t left = (size_t)(s->at - taken);
   if (s->size - taken < cap)
      cap = (size_t)(s->size - taken);
   if (!s->ring || s->cap < cap)
   {
      free(s->ring);
      if (!(s->ring = (uint8_t*)malloc(cap)))
         return false;
   }
   s->origin = taken;
   s->cap = cap;
   if (left)
      memcpy(s->ring, s->prefix + (size_t)taken, left);
   s->prefix = NULL;
   if (taken)
      rbzip2_input(s->bz, s->ring, left, NULL, 0);
   return bz2_fill(s, taken);
}

static bool bz2_src_begin(struct bz2_src *s, RFILE *file, int64_t size,
      uint8_t *dst, size_t capacity)
{
   int64_t got;
   if (size < 4 || (uint64_t)size > (uint64_t)((size_t)-1))
      return false;
   if (!s->bz && !(s->bz = rbzip2_new()))
      return false;
   s->file = file;
   s->size = (uint64_t)size;
   s->prefix = NULL;
   if (filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_START) < 0)
      return false;
   got = filestream_view(file, size, &s->prefix);
   if (got > size || (got > 0 && !s->prefix))
      return false;
   if (got <= 0)
      s->prefix = NULL;
   s->at = got > 0 ? (uint64_t)got : 0;
   if (got != size && got < (int64_t)ARCHIVE_BZ2_AHEAD + 4
         && !bz2_start_ring(s, 0))
      return false;
   if (dst)
      return rbzip2_begin(s->bz, dst, capacity,
            s->prefix ? s->prefix : s->ring, (size_t)s->at) == RBZIP2_OK;
   return rbzip2_begin_blocks(s->bz, s->prefix ? s->prefix : s->ring,
         (size_t)s->at) == RBZIP2_OK;
}

static bool bz2_src_ready(struct bz2_src *s)
{
   if (     s->at < s->size
         && s->at - rbzip2_taken(s->bz) < ARCHIVE_BZ2_AHEAD)
   {
      /* the ring filled again up to what the decoder still needs, and
       * that handed over again, in two where it wraps */
      uint64_t t    = rbzip2_taken(s->bz);
      size_t   from;
      size_t   have;
      if (s->prefix ? !bz2_start_ring(s, t) : !bz2_fill(s, t))
         return false;
      from = (size_t)((t - s->origin) % s->cap);
      have = (size_t)(s->at - t);
      if (have > s->cap - from)
         rbzip2_input(s->bz, s->ring + from, s->cap - from,
               s->ring, have - (s->cap - from));
      else
         rbzip2_input(s->bz, s->ring + from, have, NULL, 0);
   }
   return true;
}

static int bz2_src_next(struct bz2_src *s, const uint8_t **blk, size_t *len)
{
   if (!bz2_src_ready(s))
      return RBZIP2_ERROR_DATA;
   return rbzip2_step_block(s->bz, blk, len);
}

static void bz2_src_free(struct bz2_src *s)
{
   rbzip2_free(s->bz);
   free(s->ring);
   s->bz   = NULL;
   s->ring = NULL;
}

static bool bz2_write(RFILE *out, const uint8_t *blk, size_t len)
{
   while (len)
   {
      int64_t n = filestream_write(out, blk, (int64_t)len);
      if (n <= 0 || (uint64_t)n > len)
         return false;
      blk += n;
      len -= (size_t)n;
   }
   return true;
}

static bool bz2_to_file(struct bz2_src *s, RFILE *file, RFILE *out)
{
   const uint8_t *blk;
   size_t len;
   int e;
   if (!bz2_src_begin(s, file, filestream_get_size(file), NULL, 0))
      return false;
   while ((e = bz2_src_next(s, &blk, &len)) == RBZIP2_PENDING)
      if (!bz2_write(out, blk, len))
         return false;
   return e == RBZIP2_OK;
}

static int bz2_parse_file_init(file_archive_transfer_t *state,
      const char *file)
{
   uint8_t magic[4];
   struct bz2_file_context *ctx;

   state->context = NULL;
   if (state->archive_size < 4)
      return -1;
   if (     file_archive_read_at(state->archive_file, 0, magic, 4) != 4
         || memcmp(magic, "BZh", 3) || magic[3] < '1' || magic[3] > '9')
      return -1;
   if (!(ctx = (struct bz2_file_context*)calloc(1, sizeof(*ctx))))
      return -1;
   bz2_inner_filename(file, ctx->inner_filename, sizeof(ctx->inner_filename));
   ctx->state        = state;
   state->context    = ctx;
   state->step_total = 1;
   return 0;
}

static int bz2_parse_file_iterate_step(void *context,
      const char *valid_exts,
      struct archive_extract_userdata *userdata, file_archive_file_cb file_cb)
{
   struct bz2_file_context *ctx = (struct bz2_file_context*)context;
   uint32_t crc = 0;
   size_t total = 0;

   if (!ctx || ctx->parsed)
      return 0;
   ctx->parsed = true;

   if (!bz2_src_begin(&ctx->src, ctx->state->archive_file,
            ctx->state->archive_size, NULL, 0))
      return -1;

   /* Hash each block before the next step can move the decoder's
    * buffer. Only a verified end hands that buffer to the archive.
    * Past the retention limit, reuse it for one block at a time. */
   for (;;)
   {
      const uint8_t *blk;
      size_t len, wrote;
      int e;
      if (!bz2_src_ready(&ctx->src))
         return -1;
      if (total <= ARCHIVE_BZ2_KEEP)
         e = rbzip2_step_alloc_view(ctx->src.bz, &ctx->data, &wrote,
               &blk, &len);
      else
         e = rbzip2_step_block(ctx->src.bz, &blk, &len);
      if (e == RBZIP2_OK)
         break;
      if (e != RBZIP2_PENDING || len > UINT32_MAX - total
            || len > SIZE_MAX - total)
         return -1;
      crc = encoding_crc32(crc, blk, len);
      total += len;
   }
   ctx->size = total;

   strlcpy(userdata->current_file_path, ctx->inner_filename,
         sizeof(userdata->current_file_path));
   userdata->crc  = crc;
   userdata->size = total;

   if (file_cb && !file_cb(ctx->inner_filename, valid_exts, NULL, 0,
            (uint32_t)ctx->state->archive_size, (uint32_t)ctx->size,
            crc, userdata))
      return 0;
   return 1;
}

static void bz2_parse_file_free(void *context)
{
   struct bz2_file_context *ctx = (struct bz2_file_context*)context;
   if (!ctx)
      return;
   bz2_src_free(&ctx->src);
   free(ctx->data);
   free(ctx);
}

static bool bz2_stream_decompress_data_to_file_init(
      void *context, file_archive_file_handle_t *handle,
      const uint8_t *cdata, unsigned cmode, uint64_t csize, uint64_t size)
{
   struct bz2_file_context *ctx = (struct bz2_file_context*)context;
   (void)handle;
   (void)cdata;
   (void)cmode;
   (void)csize;
   (void)size;
   if (!ctx)
      return false;
   ctx->streaming = false;
   if (ctx->data || !ctx->state->pending_sink)
      return true;
   ctx->streaming = true;
   return bz2_src_begin(&ctx->src, ctx->state->archive_file,
         ctx->state->archive_size, NULL, 0);
}

/* The member kept from its listing; or to the file a block a call; or
 * else decoded whole, where it was listed too big to keep */
static int bz2_stream_decompress_data_to_file_iterate(
      void *context, file_archive_file_handle_t *handle)
{
   struct bz2_file_context *ctx = (struct bz2_file_context*)context;
   if (!ctx || !handle)
      return -1;
   if (ctx->streaming)
   {
      const uint8_t *blk;
      size_t         len;
      int            e = bz2_src_next(&ctx->src, &blk, &len);
      if (e == RBZIP2_PENDING)
         return bz2_write(ctx->state->pending_sink, blk, len) ? 0 : -1;
      ctx->streaming = false;
      handle->data   = NULL;
      return e == RBZIP2_OK ? 1 : -1;
   }
   if (!ctx->data)
   {
      /* Listing already measured the member. Decode into its final
       * allocation even when the compressed input wraps in the ring. */
      int e;
      size_t wrote = 0;
      uint8_t *dst = (uint8_t*)malloc(ctx->size ? ctx->size : 1);
      if (!dst || !bz2_src_begin(&ctx->src, ctx->state->archive_file,
               ctx->state->archive_size, dst, ctx->size))
      {
         free(dst);
         return -1;
      }
      do
      {
         e = bz2_src_ready(&ctx->src)
               ? rbzip2_step(ctx->src.bz, &wrote) : RBZIP2_ERROR_DATA;
      } while (e == RBZIP2_PENDING);
      if (e != RBZIP2_OK || wrote != ctx->size)
      {
         free(dst);
         return -1;
      }
      ctx->data = dst;
   }
   handle->data = ctx->data;
   return 1;
}

/* The member of @path, named @needle, into *@buf (NUL after it) or the
 * file @optional_outfile, a block at a time; returns its size, or -1. */
static int64_t bz2_file_read(const char *path, const char *needle,
      void **buf, const char *optional_outfile)
{
   char           inner[PATH_MAX_LENGTH];
   struct bz2_src src;
   bool           ok;
   int64_t        size = -1;
   RFILE         *file;

   bz2_inner_filename(path, inner, sizeof(inner));
   if (!string_is_equal(inner, needle))
      return -1;
   if (!(file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               file_archive_open_hints(path_get_size(path)))))
      return -1;
   memset(&src, 0, sizeof(src));

   if (optional_outfile)
   {
      RFILE *out = filestream_open(optional_outfile,
            RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
      ok = out && bz2_to_file(&src, file, out);
      if (out)
      {
         if (ok)
            size = filestream_tell(out);
         if (filestream_close(out) != 0)
            size = -1;
         /* no part of a member that did not decode is left */
         if (size < 0)
            filestream_delete(optional_outfile);
      }
   }
   else if (bz2_src_begin(&src, file, filestream_get_size(file), NULL, 0))
   {
      uint8_t *dst = NULL;
      size_t wrote = 0;
      int e;
      do
      {
         e = bz2_src_ready(&src)
               ? rbzip2_step_alloc(src.bz, &dst, &wrote) : RBZIP2_ERROR_DATA;
      } while (e == RBZIP2_PENDING);
      if (e == RBZIP2_OK && dst)
      {
         dst[wrote] = 0;
         *buf = dst;
         size = (int64_t)wrote;
      }
   }
   bz2_src_free(&src);
   filestream_close(file);
   return size;
}

const struct file_archive_file_backend bz2_backend = {
   bz2_parse_file_init,
   bz2_parse_file_iterate_step,
   bz2_parse_file_free,
   bz2_stream_decompress_data_to_file_init,
   bz2_stream_decompress_data_to_file_iterate,
   encoding_crc32,
   bz2_file_read,
   "bzip2"
};
