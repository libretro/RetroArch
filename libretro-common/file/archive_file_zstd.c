/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (archive_file_zstd.c).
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

#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include <boolean.h>
#include <file/archive_file.h>
#include <streams/file_stream.h>
#include <retro_miscellaneous.h>
#include <encodings/crc32.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <compat/strl.h>

/* Either decoder will do; rzstd is preferred where a build has it, and
 * the reference remains available until every platform has moved. */
#include <encodings/rzstd.h>

/* One spelling for whichever decoder is compiled in. */
#define ZSTD_FRAME_HEADER_MAX RZSTD_FRAME_HEADER_MAX

#define ZSTD_MAGIC         "\x28\xB5\x2F\xFD"
#define ZSTD_MAGIC_LEN     4

/* Bigger than this, a file bound for disk is written out a block at a
 * time */
/* A small direct extraction can verify the whole member before
 * opening the destination. Larger ones use the incremental decoder
 * and the archive layer's temporary-file commit. */
#define ZSTD_DIRECT_LIMIT (1024 * 1024)

#define ZSTD_STREAM_OVER   (256 * 1024)

struct zstd_file_context
{
   file_archive_transfer_t *state;
   uint8_t *decompressed_data;
   rzstd_blocks_t *zs;      /* the frame going out a block at a time */
   const uint8_t *view;     /* bytes still lent by the archive stream */
   size_t view_left;
   uint64_t cursor;         /* sequential position, independent of read_at */
   bool whole;
   uint8_t *in;             /* a block of it read, where it is not lent */
   int64_t in_at;           /* where the next is read from */
   char inner_filename[PATH_MAX_LENGTH];
   int64_t archive_size;
   size_t decompressed_size;
   bool parsed;
};

/* Derive the inner filename from the .zst path by stripping the .zst extension */
static void zstd_derive_inner_filename(const char *path, char *s, size_t len)
{
   const char *base = path_basename(path);
   const char *ext;

   strlcpy(s, base, len);
   ext = strrchr(s, '.');
   if (ext && string_is_equal_noncase(ext, ".zst"))
      ((char*)ext)[0] = '\0';
}

/* Keep a partial view for the block decoder when the stream cannot
 * lend the whole frame. Only this decoder uses the stream until end. */
static bool zstd_src_begin(struct zstd_file_context *ctx)
{
   RFILE *f = ctx->state->archive_file;
   int64_t got;

   rzstd_blocks_free(ctx->zs);
   free(ctx->in);
   ctx->zs        = NULL;
   ctx->in        = NULL;
   ctx->in_at     = 0;
   ctx->view      = NULL;
   ctx->view_left = 0;
   ctx->whole     = false;
   ctx->cursor    = UINT64_MAX;
   if ((uint64_t)ctx->archive_size <= (uint64_t)((size_t)-1))
   {
      if (filestream_seek(f, 0, RETRO_VFS_SEEK_POSITION_START) < 0)
         return false;
      got = filestream_view(f, ctx->archive_size, &ctx->view);
      if (got > ctx->archive_size || (got > 0 && !ctx->view))
         return false;
      ctx->cursor = got > 0 ? (uint64_t)got : 0;
      if (got == ctx->archive_size)
      {
         ctx->whole = true;
         return (ctx->zs = rzstd_blocks_begin(ctx->view, (size_t)got)) != NULL;
      }
      if (got > 0)
         ctx->view_left = (size_t)got;
      else
         ctx->view = NULL;
   }
   return (ctx->zs = rzstd_blocks_open()) != NULL;
}

/* Return a complete decoder request. Consume each loan before the next
 * stream call invalidates it. Only split requests need assembly. */
static const uint8_t *zstd_src_input(struct zstd_file_context *ctx, size_t want)
{
   RFILE *f = ctx->state->archive_file;
   size_t copied = 0;
   int64_t got;
   if (want > RZSTD_WANT_MAX || (int64_t)want > ctx->archive_size - ctx->in_at)
      return NULL;
   while (copied < want)
   {
      size_t need = want - copied;
      if (ctx->view && !ctx->view_left)
      {
         got = filestream_view(f, (int64_t)need, &ctx->view);
         if (got > 0)
         {
            if ((uint64_t)got > need || !ctx->view)
               return NULL;
            ctx->cursor += (uint64_t)got;
            ctx->view_left = (size_t)got;
         }
         else
            ctx->view = NULL;
      }
      if (!copied && ctx->view_left >= want)
      {
         const uint8_t *src = ctx->view;
         ctx->view += want;
         ctx->view_left -= want;
         return src;
      }
      if (!ctx->in && !(ctx->in = (uint8_t*)malloc(RZSTD_WANT_MAX)))
         return NULL;
      if (!ctx->view)
      {
         int64_t at = ctx->in_at + (int64_t)copied;
         got = filestream_read_at(f, ctx->in + copied, (int64_t)need, at);
         if (got < 0)
            got = file_archive_read_at_cursor(f, (uint64_t)at,
                  ctx->in + copied, need, &ctx->cursor);
         if (got <= 0 || (uint64_t)got > need)
            return NULL;
         copied += (size_t)got;
         continue;
      }
      if (need > ctx->view_left)
         need = ctx->view_left;
      memcpy(ctx->in + copied, ctx->view, need);
      ctx->view += need;
      ctx->view_left -= need;
      copied += need;
   }
   return ctx->in;
}

/* The frame's next decoded octets: RZSTD_PROCESS_NEXT with some, or
 * RZSTD_PROCESS_END or RZSTD_PROCESS_ERROR */
static int zstd_src_next(struct zstd_file_context *ctx,
      const uint8_t **data, size_t *len)
{
   *data = NULL;
   *len  = 0;
   if (ctx->whole)
      return rzstd_blocks_step(ctx->zs, data, len);
   for (;;)
   {
      const uint8_t *src;
      size_t want = rzstd_blocks_want(ctx->zs);
      /* all of it out, and nothing after it */
      if (!want)
         return ctx->in_at == ctx->archive_size
            ? RZSTD_PROCESS_END : RZSTD_PROCESS_ERROR;
      if (!(src = zstd_src_input(ctx, want)))
         return RZSTD_PROCESS_ERROR;
      ctx->in_at += (int64_t)want;
      if (rzstd_blocks_give(ctx->zs, src, want, data, len)
            != RZSTD_PROCESS_NEXT)
         return RZSTD_PROCESS_ERROR;
      if (*len)
         return RZSTD_PROCESS_NEXT;
   }
}

static void zstd_src_end(struct zstd_file_context *ctx)
{
   rzstd_blocks_free(ctx->zs);
   free(ctx->in);
   ctx->zs = NULL;
   ctx->in = NULL;
}

/* The CRC of what the frame holds, decoded a block at a time */
static bool zstd_frame_crc(struct zstd_file_context *ctx, uint32_t *crc)
{
   const uint8_t *blk;
   size_t         len;
   int            e = RZSTD_PROCESS_ERROR;

   *crc = 0;
   if (zstd_src_begin(ctx))
      while ((e = zstd_src_next(ctx, &blk, &len)) == RZSTD_PROCESS_NEXT)
         *crc = encoding_crc32(*crc, blk, len);
   zstd_src_end(ctx);
   return e == RZSTD_PROCESS_END;
}

static int zstd_parse_file_init(file_archive_transfer_t *state,
      const char *file)
{
   uint8_t header[ZSTD_FRAME_HEADER_MAX];
   const uint8_t *src = header;
   struct zstd_file_context *ctx = NULL;
   size_t len;
   int64_t content_size;

   if (state->archive_size < ZSTD_MAGIC_LEN)
      goto error;

   /* Check the magic and size from the same header. Only the decoded
    * size needs to survive until the first iteration. */
   len = state->archive_size < ZSTD_FRAME_HEADER_MAX
      ? (size_t)state->archive_size : ZSTD_FRAME_HEADER_MAX;
#ifdef VFS_HAVE_FILE_MAPPING
   if (state->archive_mmap_data)
      src = state->archive_mmap_data;
   else
#endif
   if (file_archive_read_at(state->archive_file, 0, header, len) != (int64_t)len)
      goto error;

   if (memcmp(src, ZSTD_MAGIC, ZSTD_MAGIC_LEN) != 0)
      goto error;
   content_size = rzstd_frame_content_size(src, len);
   /* The decoder allocates the member by its stated size. */
   if (content_size < 0 || (uint64_t)content_size > SIZE_MAX)
      goto error;

   ctx = (struct zstd_file_context*)calloc(1, sizeof(*ctx));
   if (!ctx)
      goto error;

   zstd_derive_inner_filename(file, ctx->inner_filename,
         sizeof(ctx->inner_filename));
   ctx->decompressed_size = (size_t)content_size;
   ctx->archive_size      = state->archive_size;
   ctx->state             = state;

   state->context    = ctx;
   state->step_total = 1;

   return 0;

error:
   if (ctx)
      free(ctx);
   state->context = NULL;
   return -1;
}

static int zstd_parse_file_iterate_step(void *context,
      const char *valid_exts,
      struct archive_extract_userdata *userdata, file_archive_file_cb file_cb)
{
   struct zstd_file_context *ctx = (struct zstd_file_context*)context;

   if (!ctx || ctx->parsed)
      return 0;

   ctx->parsed = true;

   strlcpy(userdata->current_file_path, ctx->inner_filename,
         sizeof(userdata->current_file_path));

   userdata->crc  = 0;
   userdata->size = (uint64_t)ctx->decompressed_size;

   /* A frame holds no CRC of its content */
   if (userdata->crc_wanted && !zstd_frame_crc(ctx, &userdata->crc))
      return -1;

   if (file_cb && !file_cb(ctx->inner_filename, valid_exts,
            NULL, 0,
            (uint64_t)ctx->archive_size, (uint64_t)ctx->decompressed_size,
            userdata->crc, userdata))
      return 0;

   return 1;
}

static void zstd_parse_file_free(void *context)
{
   struct zstd_file_context *ctx = (struct zstd_file_context*)context;
   if (!ctx)
      return;
   if (ctx->decompressed_data)
      free(ctx->decompressed_data);
   rzstd_blocks_free(ctx->zs);
   free(ctx->in);
   free(ctx);
}

static bool zstd_stream_decompress_data_to_file_init(
      void *context, file_archive_file_handle_t *handle,
      const uint8_t *cdata, unsigned cmode, uint64_t csize, uint64_t size)
{
   struct zstd_file_context *ctx = (struct zstd_file_context*)context;
   if (!ctx)
      return false;
   if (!ctx->state->pending_sink
         || (size <= ZSTD_STREAM_OVER && csize <= ZSTD_DIRECT_LIMIT))
      return true;
   /* A direct extraction may already hold the entire compressed
    * frame. The blocking caller keeps it live through the last step. */
   if (cdata)
   {
      ctx->whole = true;
      return (ctx->zs = rzstd_blocks_begin(cdata, (size_t)csize)) != NULL;
   }
   return zstd_src_begin(ctx);
}

static int zstd_stream_decompress_data_to_file_iterate(
      void *context, file_archive_file_handle_t *handle)
{
   struct zstd_file_context *ctx = (struct zstd_file_context*)context;
   void          *owned = NULL;
   const uint8_t *src;
   size_t result;
   int    e;

   if (!ctx || !handle)
      return -1;

   if (ctx->zs)
   {
      /* a block to the file per call */
      const uint8_t *blk;
      size_t         len;
      e = zstd_src_next(ctx, &blk, &len);
      if (     e == RZSTD_PROCESS_ERROR
            || !file_archive_write_all(ctx->state->pending_sink, blk, len))
         return -1;
      if (e == RZSTD_PROCESS_NEXT)
         return 0;
      zstd_src_end(ctx);
      handle->data = NULL;
      return 1;
   }

   if (ctx->decompressed_data)
   {
      handle->data = ctx->decompressed_data;
      return 1;
   }

   if (!(src = file_archive_whole(ctx->state->archive_file, ctx->archive_size,
               &owned)))
      return -1;

   ctx->decompressed_data = (uint8_t*)malloc(ctx->decompressed_size
         ? ctx->decompressed_size : 1);
   if (!ctx->decompressed_data)
   {
      free(owned);
      return -1;
   }

   e = (rzstd_decode(ctx->decompressed_data, ctx->decompressed_size,
         src, (size_t)ctx->archive_size, &result)
         != RZSTD_PROCESS_END);
   free(owned);

   if (e)
   {
      free(ctx->decompressed_data);
      ctx->decompressed_data = NULL;
      return -1;
   }

   handle->data = ctx->decompressed_data;
   return 1;
}

static bool zstd_output_blocks(RFILE *file, const char *path,
      const uint8_t *frame, int64_t packed, size_t size)
{
   /* Keep the path buffers off small thread stacks. */
   struct zstd_transfer
   {
      file_archive_transfer_t state;
      struct archive_extract_userdata userdata;
      struct zstd_file_context ctx;
   } *t;
   bool ok;
   if (strlen(path) >= PATH_MAX_LENGTH
         || !(t = (struct zstd_transfer*)calloc(1, sizeof(*t))))
      return false;
   t->state.backend      = &zstd_backend;
   t->state.archive_file = file;
   t->state.archive_size = packed;
   t->state.context      = &t->ctx;
   t->ctx.state          = &t->state;
   t->ctx.archive_size   = packed;
   t->ctx.decompressed_size = size;
   t->userdata.transfer  = &t->state;
   ok = file_archive_perform_mode(path, NULL, frame, 0,
         (uint64_t)packed, size, 0, &t->userdata);
   zstd_src_end(&t->ctx);
   free(t->ctx.decompressed_data);
   free(t);
   return ok;
}

/* Extract the file from a .zst archive (single-file container).
 * If needle doesn't match the derived inner filename, returns -1.
 * If optional_outfile is set, writes to that file instead of buf. */
static int64_t zstd_file_read(
      const char *path,
      const char *needle, void **buf,
      const char *optional_outfile)
{
   char inner_name[PATH_MAX_LENGTH];
   int64_t        file_size;
   int64_t        content_size;
   void          *owned        = NULL;
   const uint8_t *src;
   uint8_t       *decompressed = NULL;
   size_t         result       = 0;
   int            e            = 1;
   RFILE         *file;

   zstd_derive_inner_filename(path, inner_name, sizeof(inner_name));

   if (!string_is_equal(inner_name, needle))
      return -1;

   if (!(file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               file_archive_open_hints(path_get_size(path)))))
      return -1;

   if ((file_size = filestream_get_size(file)) <= 0)
      goto done;

   src = NULL;
   if (optional_outfile && file_size > ZSTD_DIRECT_LIMIT)
   {
      uint8_t header[ZSTD_FRAME_HEADER_MAX];
      if (file_archive_read_at(file, 0, header, sizeof(header)) != sizeof(header))
         goto done;
      content_size = rzstd_frame_content_size(header, sizeof(header));
   }
   else
   {
      if (!(src = file_archive_whole(file, file_size, &owned)))
         goto done;
      content_size = rzstd_frame_content_size(src, (size_t)file_size);
   }
   if (content_size < 0)
      goto done;

   /* Reject sizes that would overflow the "+1" NUL-byte allocation or
    * truncate when cast to size_t on 32-bit hosts.  Without this guard
    * content_size = 0xFFFFFFFF on a 32-bit host wraps the +1 to zero,
    * malloc(0) may return a non-NULL pointer, and the following
    * decode writes 4 GiB into it. */
   if ((uint64_t)content_size >= (uint64_t)SIZE_MAX)
      goto done;

   if (optional_outfile && (!src || content_size > ZSTD_DIRECT_LIMIT))
   {
      e = !zstd_output_blocks(file, optional_outfile, src,
            file_size, (size_t)content_size);
      result = (size_t)content_size;
      goto done;
   }

   if (!(decompressed = (uint8_t*)malloc((size_t)content_size + 1)))
      goto done;

   e = (rzstd_decode(decompressed, (size_t)content_size,
         src, (size_t)file_size, &result)
         != RZSTD_PROCESS_END);

done:
   free(owned);
   filestream_close(file);

   if (e)
   {
      free(decompressed);
      return -1;
   }

   if (!optional_outfile)
   {
      decompressed[result] = '\0';
      *buf = decompressed;
   }
   else if (decompressed)
   {
      RFILE *out = filestream_open(optional_outfile, RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
      bool ok = out && file_archive_write_all(out, decompressed, result);
      free(decompressed);
      if (!out)
         return -1;
      if (filestream_close(out) != 0 || !ok)
      {
         filestream_delete(optional_outfile);
         return -1;
      }
   }
   return (int64_t)result;
}

const struct file_archive_file_backend zstd_backend = {
   zstd_parse_file_init,
   zstd_parse_file_iterate_step,
   zstd_parse_file_free,
   zstd_stream_decompress_data_to_file_init,
   zstd_stream_decompress_data_to_file_iterate,
   encoding_crc32,
   zstd_file_read,
   "zstd"
};
