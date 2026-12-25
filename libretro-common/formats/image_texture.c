/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (image_texture.c).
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
 * What it implements: texture image loading and lifetime management
 * through compiled image backends, including JPEG/WebP EXIF orientation.
 * Orientation follows row-based thumbnail reduction and yields between
 * bounded in-place permutation batches; no second pixel surface is made.
 *
 * What it does not implement: decoding formats whose backend is absent
 * from the build.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <formats/image_narrow.h>
#include <stddef.h>

#include <boolean.h>
#include <formats/image.h>
#ifdef HAVE_RPNG
#include <formats/rpng.h>
#endif
#include <formats/image_orientation.h>
#include <formats/data_transfer.h>
#include "image_transfer_rows.h"
#ifdef HAVE_RGIF
#include <formats/rgif.h>
#endif

enum image_type_enum image_texture_get_type(const char *path)
{
   const char *dot = path ? strrchr(path, '.') : NULL;
   return dot ? image_texture_get_type_ext(dot + 1) : IMAGE_TYPE_NONE;
}

enum image_type_enum image_texture_get_type_len(const char *path, size_t len)
{
   /* Only the last two possible dot positions can match a supported
    * extension. Check the shorter suffix first for adjacent dots. */
   if (path && len >= 4)
   {
      if (path[len - 4] == '.')
         return image_texture_get_type_ext(path + len - 3);
      if (len >= 5 && path[len - 5] == '.')
         return image_texture_get_type_ext(path + len - 4);
   }
   return IMAGE_TYPE_NONE;
}

enum image_type_enum image_texture_get_type_ext(const char *ext)
{
   /* Only three- and four-byte extensions are supported. */
   if (!ext || !ext[0] || !ext[1] || !ext[2] || (ext[3] && ext[4]))
      return IMAGE_TYPE_NONE;

   /* Compare with inline lowering — avoids copy + tolower pass */
   switch (ext[3] ? 4 : 3)
   {
      case 3:
#if defined(HAVE_MENU) && (!defined(HAVE_RPDF) || HAVE_RPDF)
         if ((ext[0] | 0x20) == 'p' && (ext[1] | 0x20) == 'd' &&
             (ext[2] | 0x20) == 'f')
            return IMAGE_TYPE_PDF;
#endif
#ifdef HAVE_RWEBM
         if ((ext[0] | 0x20) == 'm' &&
             (ext[1] | 0x20) == 'k' &&
             (ext[2] | 0x20) == 'v')
            return IMAGE_TYPE_WEBM;
#endif
#ifdef HAVE_RPNG
         if ((ext[0] | 0x20) == 'p' &&
             (ext[1] | 0x20) == 'n' &&
             (ext[2] | 0x20) == 'g')
            return IMAGE_TYPE_PNG;
#endif
#ifdef HAVE_RJPEG
         if ((ext[0] | 0x20) == 'j' &&
             (ext[1] | 0x20) == 'p' &&
             (ext[2] | 0x20) == 'g')
            return IMAGE_TYPE_JPEG;
#endif
#ifdef HAVE_RBMP
         if ((ext[0] | 0x20) == 'b' &&
             (ext[1] | 0x20) == 'm' &&
             (ext[2] | 0x20) == 'p')
            return IMAGE_TYPE_BMP;
#endif
#ifdef HAVE_RTGA
         if ((ext[0] | 0x20) == 't' &&
             (ext[1] | 0x20) == 'g' &&
             (ext[2] | 0x20) == 'a')
            return IMAGE_TYPE_TGA;
#endif
#ifdef HAVE_RGIF
         if ((ext[0] | 0x20) == 'g' &&
             (ext[1] | 0x20) == 'i' &&
             (ext[2] | 0x20) == 'f')
            return IMAGE_TYPE_GIF;
#endif
#ifdef HAVE_RAVI
         if ((ext[0] | 0x20) == 'a' &&
             (ext[1] | 0x20) == 'v' &&
             (ext[2] | 0x20) == 'i')
            return IMAGE_TYPE_AVI;
#endif
#ifdef HAVE_RDDS
         if ((ext[0] | 0x20) == 'd' &&
             (ext[1] | 0x20) == 'd' &&
             (ext[2] | 0x20) == 's')
            return IMAGE_TYPE_DDS;
#endif
#ifdef HAVE_RMP4
#ifdef HAVE_RMPEG4
         if ((ext[0] | 0x20) == 'f' &&
             (ext[1] | 0x20) == 'l' &&
             (ext[2] | 0x20) == 'v')
            return IMAGE_TYPE_MP4;
#endif
         if ((ext[0] | 0x20) == 'm' &&
             (ext[1] | 0x20) == 'o' &&
             (ext[2] | 0x20) == 'v')
            return IMAGE_TYPE_MP4;
         if ((ext[0] | 0x20) == 'm' &&
              ext[1]         == '4' &&
             (ext[2] | 0x20) == 'v')
            return IMAGE_TYPE_MP4;
         if ((ext[0] | 0x20) == 'm' &&
             (ext[1] | 0x20) == 'p' &&
              ext[2]         == '4')
            return IMAGE_TYPE_MP4;
#endif
         break;

      case 4:
#ifdef HAVE_RJPEG
         if ((ext[0] | 0x20) == 'j' &&
             (ext[1] | 0x20) == 'p' &&
             (ext[2] | 0x20) == 'e' &&
             (ext[3] | 0x20) == 'g')
            return IMAGE_TYPE_JPEG;
#endif
#ifdef HAVE_RWEBP
         if ((ext[0] | 0x20) == 'w' &&
             (ext[1] | 0x20) == 'e' &&
             (ext[2] | 0x20) == 'b' &&
             (ext[3] | 0x20) == 'p')
            return IMAGE_TYPE_WEBP;
#endif
#ifdef HAVE_RWEBM
         if ((ext[0] | 0x20) == 'w' &&
             (ext[1] | 0x20) == 'e' &&
             (ext[2] | 0x20) == 'b' &&
             (ext[3] | 0x20) == 'm')
            return IMAGE_TYPE_WEBM;
#endif
         break;
   }

   return IMAGE_TYPE_NONE;
}

struct image_loader
{
   void *xfer;
   const uint8_t *buf;
   uint32_t *pixels;
   struct texture_compressed *compressed;
   bool (*should_abort)(void *ud);
   void *abort_ud;
   size_t len;
   size_t avail;
#ifdef IMAGE_LOADER_HAS_WINDOW
   data_transfer_t *window;
   size_t window_header;
#endif
#ifdef HAVE_RPNG
   struct rpng_pool *png_pool;
   bool png_stream;
#endif
#ifdef HAVE_RJPEG
   size_t jpeg_pin_lo, jpeg_pin_hi;
   bool jpeg_previews;
   unsigned jpeg_shown;
#endif
   size_t orientation_at;
   unsigned orientation;
   bool orientation_ready;
   bool borrowed_storage;
   struct image_orientation_pixels orientation_pixels;
   unsigned width;
   unsigned height;
   enum image_type_enum type;
   enum image_loader_state state;
   void *keep_source;     /* the data_transfer holding buf, or NULL */
   bool  source_kept;     /* the image took it */
   /* image_loader_set_row_sink: the sink, its cap and, once the
    * decoder has told it the size and it took the image, its state;
    * rows_hook is what the decoder reads the hooks through */
   const struct image_row_sink *sink;
   void *sink_state;
   union image_transfer_rows rows_hook;
   unsigned sink_cap;
   uint8_t phase;  /* 0: the transfer, 1: the pixels */
   bool pix10;
   bool fp16;
   image_texture_request_t req;
};

static bool image_loader_rows_size(void *user, unsigned w, unsigned h)
{
   image_loader_t *l = (image_loader_t*)user;
   if (l->sink->begin)
      l->sink_state = l->sink->begin(w, h, l->sink_cap);
   else
   {
      const struct image_row_sink_context *ctx =
         (const struct image_row_sink_context*)l->sink;
      l->sink_state = ctx->begin_context(ctx->user, w, h);
   }
   return l->sink_state != NULL;
}

static void image_loader_rows_done(void *user, unsigned y,
      const uint8_t *px)
{
   image_loader_t *l = (image_loader_t*)user;
   l->sink->put(l->sink_state, y, px);
}

static void image_loader_rows_end(image_loader_t *l)
{
   if (l->sink_state)
      l->sink->release(l->sink_state);
   l->sink_state = NULL;
}

/* Some downloads retain a PNG extension after JPEG conversion.
 * Use the same decoder for header polling and transfer creation. */
static enum image_type_enum image_loader_source_type(enum image_type_enum type,
      const void *buf, size_t avail)
{
#ifdef HAVE_RJPEG
   if (type == IMAGE_TYPE_PNG && avail >= 3 && !memcmp(buf, "\xff\xd8\xff", 3))
      return IMAGE_TYPE_JPEG;
#else
   (void)buf;
   (void)avail;
#endif
   return type;
}

bool image_loader_ready(enum image_type_enum type,
      const void *buf, size_t avail)
{
   if (!buf || !avail)
      return false;
   switch (image_loader_source_type(type, buf, avail))
   {
      /* The video stills decode against a growing buffer from the
       * first byte; the picture decoders paint from a prefix once
       * their header is resident. */
#ifdef HAVE_RGIF
      case IMAGE_TYPE_GIF:
         return rgif_header_ready((const uint8_t*)buf, avail);
#endif
      case IMAGE_TYPE_WEBM:
      case IMAGE_TYPE_MP4:
         return true;
#ifdef HAVE_RWEBP
      case IMAGE_TYPE_WEBP:
         return avail >= 12 && !memcmp(buf, "RIFF", 4)
               && !memcmp((const uint8_t*)buf + 8, "WEBP", 4);
#endif
#ifdef HAVE_RPNG
      case IMAGE_TYPE_PNG:
         return rpng_header_ready((const uint8_t*)buf, avail);
#endif
#ifdef HAVE_RJPEG
      case IMAGE_TYPE_JPEG:
         return rjpeg_header_ready((const uint8_t*)buf, avail);
#endif
#ifdef HAVE_RTGA
      case IMAGE_TYPE_TGA:
         return rtga_header_ready((const uint8_t*)buf, avail);
#endif
#ifdef HAVE_RBMP
      case IMAGE_TYPE_BMP:
         return rbmp_header_ready((const uint8_t*)buf, avail);
#endif
      default:
         break;
   }
   return false;
}

/* Callers provide zeroed storage. */
static void image_loader_init(image_loader_t *l, enum image_type_enum type,
      const image_texture_request_t *req)
{
   l->type  = type;
   l->state = IMAGE_LOADER_RUNNING;
   if (req)
      l->req = *req;
}

size_t image_loader_size(void)
{
   return sizeof(image_loader_t);
}

image_loader_t *image_loader_init_inplace(void *storage, size_t size,
      enum image_type_enum type, const image_texture_request_t *req)
{
   image_loader_t *l = (image_loader_t*)storage;
   if (!l || size < sizeof(*l) || type == IMAGE_TYPE_NONE)
      return NULL;
   memset(l, 0, sizeof(*l));
   image_loader_init(l, type, req);
   l->borrowed_storage = true;
   return l;
}

image_loader_t *image_loader_new(enum image_type_enum type,
      const image_texture_request_t *req)
{
   image_loader_t *l;
   if (type == IMAGE_TYPE_NONE)
      return NULL;
   if (!(l = (image_loader_t*)calloc(1, sizeof(*l))))
      return NULL;
   image_loader_init(l, type, req);
   return l;
}

/* The transfer over l->buf, made and started; with the row sink
 * when @rows (the sink rides the decode, which still runs in its
 * steps against the frontier). */
static bool image_loader_open(image_loader_t *l, bool rows)
{
#ifdef HAVE_RPNG
   if (l->png_pool && l->type == IMAGE_TYPE_PNG)
      l->xfer = rpng_alloc_pooled(l->png_pool);
   else
#endif
      l->xfer = image_transfer_new(l->type);
   if (!l->xfer)
      return false;
   image_transfer_set_buffer_ptr(l->xfer, l->type,
         (uint8_t*)l->buf, l->len);
   if (l->avail < l->len)
      image_transfer_set_avail(l->xfer, l->type, l->avail);
   if (l->req.want_10bit)
      image_transfer_set_want_10bit(l->xfer, l->type, 1);
   if (l->req.want_fp16)
      image_transfer_set_want_fp16(l->xfer, l->type, true);
   /* The channel order now: the JPEG decoder emits final pixels
    * during the transfer, before the process call could name it. */
   image_transfer_set_rgba(l->xfer, l->type, l->req.rgba);
   /* An image headed for a cap goes there a row at a time where the
    * decoder can, never made at full size (8-bit only: the sink sums
    * 8-bit lanes) */
   if (rows && l->sink)
   {
#ifdef HAVE_RJPEG
      /* JPEG always emits 8-bit channels, including on HDR displays. */
      if (l->type == IMAGE_TYPE_JPEG && l->req.jpeg_thumbnail)
         rjpeg_set_thumbnail_cap((rjpeg_t*)l->xfer, l->sink_cap);
      else
#endif
      if (l->req.want_10bit || l->req.want_fp16)
         rows = false;
   }
   if (rows && l->sink)
      image_transfer_bind_rows(&l->rows_hook, l->xfer, l->type,
            image_loader_rows_size, image_loader_rows_done, l);
#ifdef HAVE_RPNG
   l->png_stream = l->type == IMAGE_TYPE_PNG && (l->window || l->avail < l->len);
   if (l->png_stream) l->phase = 1;
#endif
   if (!image_transfer_start(l->xfer, l->type))
   {
      image_transfer_free(l->xfer, l->type);
      l->xfer = NULL;
      image_loader_rows_end(l);
      return false;
   }
   return true;
}

bool image_loader_start(image_loader_t *l, const void *buf, size_t len,
      size_t avail)
{
   if (!l || l->xfer || !buf || !len)
      return false;
   l->buf   = (const uint8_t*)buf;
   l->len   = len;
   l->avail = avail < len ? avail : len;
   l->type  = image_loader_source_type(l->type, buf, l->avail);
   if (!image_loader_open(l, true))
   {
      l->state = IMAGE_LOADER_ERROR;
      return false;
   }
   return true;
}

void image_loader_set_avail(image_loader_t *l, size_t avail)
{
   if (!l || !l->xfer)
      return;
   l->avail = avail < l->len ? avail : l->len;
   image_transfer_set_avail(l->xfer, l->type, avail);
}

void image_loader_set_row_sink(image_loader_t *l, unsigned cap,
      const struct image_row_sink *sink)
{
   if (l && !l->xfer)
   {
      l->sink     = cap ? sink : NULL;
      l->sink_cap = cap;
   }
}

/* The decode finished with its rows in the sink: the image is the
 * sink's.  Should the sink not make it (its last stage refused), the
 * whole decode runs again without it, as when there was no sink, so
 * the caller gets what it always did. */
static enum image_loader_state image_loader_rows_finish(image_loader_t *l)
{
   bool ok = l->sink->finish(l->sink_state, &l->pixels, &l->width,
         &l->height);
   image_loader_rows_end(l);
   if (ok)
   {
      l->pix10 = false;
      l->fp16  = false;
      return IMAGE_LOADER_DONE;
   }
   image_transfer_free(l->xfer, l->type);
   l->xfer  = NULL;
   l->phase = 0;
#ifdef IMAGE_LOADER_HAS_WINDOW
   if (l->window)
   {
      /* Sink declined the result. Restore the header before replay. */
      data_transfer_window_pin(l->window, 0, 0);
#ifdef HAVE_RJPEG
      l->jpeg_pin_lo = l->jpeg_pin_hi = 0;
#endif
      data_transfer_window_rewind(l->window);
      if (!data_transfer_window_extend(l->window, l->window_header))
         return IMAGE_LOADER_ERROR;
      l->avail = l->window_header;
   }
#endif
   if (!image_loader_open(l, false))
      return IMAGE_LOADER_ERROR;
   return IMAGE_LOADER_RUNNING;
}

void image_loader_set_abort(image_loader_t *l,
      bool (*should_abort)(void *ud), void *ud)
{
   if (!l)
      return;
   l->should_abort = should_abort;
   l->abort_ud     = ud;
}

void image_loader_keep_source(image_loader_t *l, void *dt)
{
   if (l)
      l->keep_source = dt;
}

bool image_loader_source_kept(const image_loader_t *l)
{
   return l && l->source_kept;
}

static void texture_compressed_free(struct texture_compressed *tc)
{
   if (tc->source)
      data_transfer_free((data_transfer_t*)tc->source);
   /* Loader payloads have the mip table immediately after the header.
    * Keep accepting separately allocated tables and storage. */
   if (tc->mips != (struct texture_mip*)(tc + 1))
   {
      if (!tc->source)
         free(tc->storage);
      free(tc->mips);
   }
   free(tc);
}

/* The transfer is through: valid, and either the compressed payload
 * the caller asked for is copied out, or the pixels are next. */
static enum image_loader_state image_loader_transferred(image_loader_t *l)
{
   struct image_gpu_layout lay;
   if (!image_transfer_is_valid(l->xfer, l->type))
      return IMAGE_LOADER_ERROR;
   l->phase = 1;
   if (     l->req.want_compressed
         && image_transfer_get_gpu_layout(l->xfer, l->type, l->len, &lay))
   {
      /* The header, mip table and optional source copy share a lifetime.
       * A retained transfer already owns the bytes for CPU fallback. */
      size_t header = sizeof(struct texture_compressed)
                    + (size_t)lay.num_mips * sizeof(struct texture_mip);
      size_t copy = l->keep_source ? 0 : l->len;
      struct texture_compressed *tc;
      if (copy <= (size_t)-1 - header &&
            (tc = (struct texture_compressed*)malloc(header + copy)))
      {
         unsigned i;
         tc->mips   = (struct texture_mip*)(tc + 1);
         tc->source = l->keep_source;
         if (l->keep_source)
         {
            tc->storage    = (void*)l->buf;
            l->source_kept = true;
         }
         else
         {
            tc->storage = tc->mips + lay.num_mips;
            memcpy(tc->storage, l->buf, copy);
         }
         tc->storage_len = l->len;
         tc->num_mips    = lay.num_mips;
         tc->format      = lay.format;
         tc->type        = l->type;
         for (i = 0; i < lay.num_mips; i++)
         {
            tc->mips[i].data   = (const unsigned char*)tc->storage
                               + lay.offset[i];
            tc->mips[i].width  = lay.width[i];
            tc->mips[i].height = lay.height[i];
            tc->mips[i].size   = lay.size[i];
         }
         l->compressed = tc;
         l->width      = lay.width[0];
         l->height     = lay.height[0];
         return IMAGE_LOADER_DONE;
      }
      /* Fall back to CPU decoding if allocation failed. */
   }
   return IMAGE_LOADER_RUNNING;
}

static enum image_loader_state image_loader_orient(image_loader_t *l,
      int64_t (*now)(void), int64_t deadline)
{
   int status;
   l->phase = 2;
   do
   {
      status = image_orientation_pixels_step(&l->orientation_pixels, l->pixels,
            &l->width, &l->height, l->orientation);
      if (status) return (l->state = status > 0 ? IMAGE_LOADER_DONE : IMAGE_LOADER_ERROR);
      if (l->should_abort && l->should_abort(l->abort_ud)) return (l->state = IMAGE_LOADER_ERROR);
   } while (!now || now() < deadline);
   return (l->state = IMAGE_LOADER_RUNNING);
}

enum image_loader_state image_loader_step(image_loader_t *l,
      int64_t (*now)(void), int64_t deadline)
{
   if (!l || !l->xfer)
      return IMAGE_LOADER_ERROR;
   if (l->state == IMAGE_LOADER_DONE || l->state == IMAGE_LOADER_ERROR)
      return l->state;
   l->state = IMAGE_LOADER_RUNNING;

   if (l->phase == 2) return image_loader_orient(l, now, deadline);
   if (!l->orientation_ready)
   {
      int status = 1;
      if (l->type == IMAGE_TYPE_JPEG || l->type == IMAGE_TYPE_WEBP)
         do
         {
            status = image_orientation_scan(l->buf, l->len, l->avail,
                  l->type == IMAGE_TYPE_JPEG, &l->orientation_at, &l->orientation);
            if (l->should_abort && l->should_abort(l->abort_ud)) return (l->state = IMAGE_LOADER_ERROR);
         } while (!status && !now);
      if (status < 0) return (l->state = IMAGE_LOADER_WAIT);
      if (!status) return IMAGE_LOADER_RUNNING;
      l->orientation_ready = true;
   }
   if (l->phase == 0)
   {
      do
      {
         if (!image_transfer_iterate(l->xfer, l->type))
         {
            /* False both when the transfer is through and when a
             * decoder painting from a prefix stalled at the byte
             * frontier: the next step resumes once more has arrived. */
            if (image_transfer_need_more(l->xfer, l->type))
               return (l->state = IMAGE_LOADER_WAIT);
            if ((l->state = image_loader_transferred(l)) != IMAGE_LOADER_RUNNING
                  || now)
               return l->state;
            break;
         }
         if (l->should_abort && l->should_abort(l->abort_ud))
            return (l->state = IMAGE_LOADER_ERROR);
#ifdef HAVE_RJPEG
         if (now && l->jpeg_previews
               && rjpeg_preview_stage((const rjpeg_t*)l->xfer) > l->jpeg_shown)
            return IMAGE_LOADER_RUNNING;
#endif
      } while (!now || now() < deadline);
      if (l->phase == 0)
         return IMAGE_LOADER_RUNNING;
   }

   do
   {
      int ret;
#ifdef HAVE_RPNG
      if (l->png_stream)
         ret = rpng_stream_step((rpng_t*)l->xfer, (void**)&l->pixels,
               &l->width, &l->height, l->req.rgba);
      else
#endif
         ret = image_transfer_process(l->xfer, l->type,
            &l->pixels, l->len, &l->width, &l->height, l->req.rgba);
#ifdef HAVE_RWEBP
      /* Also reclaim between slices in the blocking file loader. */
      if (l->window && l->type == IMAGE_TYPE_WEBP
            && (ret == IMAGE_PROCESS_NEXT || ret == IMAGE_PROCESS_WAIT))
      {
         size_t lo, hi;
         size_t at = rwebp_still_consumed_pinned((const rwebp_t*)l->xfer, &lo, &hi);
         if (!data_transfer_window_pin(l->window, lo, hi))
            return (l->state = IMAGE_LOADER_ERROR);
         data_transfer_window_advance(l->window, at);
      }
#endif
      switch (ret)
      {
         case IMAGE_PROCESS_NEXT:
            /* Pass by pass (inflate + unfilter), the abort hook between */
            if (l->should_abort && l->should_abort(l->abort_ud))
               return (l->state = IMAGE_LOADER_ERROR);
            break;
         case IMAGE_PROCESS_WAIT:
            /* The decoder needs another input span. */
            return (l->state = IMAGE_LOADER_WAIT);
         case IMAGE_PROCESS_END:
            if (l->sink_state)
            {
               if ((l->state = image_loader_rows_finish(l)) != IMAGE_LOADER_RUNNING)
                  return l->state == IMAGE_LOADER_DONE ? image_loader_orient(l, now, deadline) : l->state;
               /* Decoding again, whole: back to the transfer */
               return image_loader_step(l, now, deadline);
            }
            l->pix10 = image_transfer_is_10bit(l->xfer, l->type);
            l->fp16  = image_transfer_is_fp16(l->xfer, l->type);
            return image_loader_orient(l, now, deadline);
         default:
            return (l->state = IMAGE_LOADER_ERROR);
      }
   } while (!now || now() < deadline);
   return IMAGE_LOADER_RUNNING;
}

#ifdef IMAGE_LOADER_HAS_WINDOW
bool image_loader_window_supported(enum image_type_enum type)
{
   switch (type)
   {
#ifdef HAVE_RJPEG
      case IMAGE_TYPE_JPEG: return true;
#endif
#ifdef HAVE_RGIF
      case IMAGE_TYPE_GIF: return true;
#endif
#ifdef HAVE_RPNG
      case IMAGE_TYPE_PNG: return true;
#endif
#ifdef HAVE_RWEBP
      case IMAGE_TYPE_WEBP: return true;
#endif
#ifdef HAVE_RBMP
      case IMAGE_TYPE_BMP: return true;
#endif
#ifdef HAVE_RTGA
      case IMAGE_TYPE_TGA: return true;
#endif
      default: return false;
   }
}

enum image_loader_state image_loader_step_window(image_loader_t *l,
      data_transfer_t *dt, int64_t (*now)(void), int64_t deadline)
{
   enum image_loader_state st;
   if (!l || !dt || !image_loader_window_supported(l->type)
         || ((l->xfer || l->window) && dt != l->window))
      return IMAGE_LOADER_ERROR;
   if (l->state == IMAGE_LOADER_DONE || l->state == IMAGE_LOADER_ERROR)
      return l->state;
   l->window = dt;
   if (!l->xfer || l->state == IMAGE_LOADER_WAIT)
   {
      size_t len, end;
      const uint8_t *base = data_transfer_window_base(dt, &len);
      if (!base || l->avail >= len || (l->should_abort && l->should_abort(l->abort_ud)))
         return (l->state = IMAGE_LOADER_ERROR);
      end = len - l->avail > 65536 ? l->avail + 65536 : len;
      if (!data_transfer_window_extend(dt, end))
         return (l->state = IMAGE_LOADER_ERROR);
      if (!l->xfer)
      {
         if (end < len && !image_loader_ready(l->type, base, end))
         {
            l->avail = end;
            return IMAGE_LOADER_RUNNING;
         }
         if (!image_loader_start(l, base, len, end))
            return (l->state = IMAGE_LOADER_ERROR);
         l->window_header = end;
      }
      else
         image_loader_set_avail(l, end);
   }
   st = image_loader_step(l, now, deadline);
   if (st == IMAGE_LOADER_WAIT && l->avail == l->len)
      return (l->state = IMAGE_LOADER_ERROR);
#ifdef HAVE_RGIF
   if (l->type == IMAGE_TYPE_GIF && st == IMAGE_LOADER_WAIT)
      data_transfer_window_advance(dt, rgif_consumed((const rgif_t*)l->xfer));
#endif
#ifdef HAVE_RBMP
   if (l->type == IMAGE_TYPE_BMP && (st == IMAGE_LOADER_WAIT || st == IMAGE_LOADER_RUNNING))
      data_transfer_window_advance(dt, rbmp_consumed((const rbmp_t*)l->xfer));
#endif
#ifdef HAVE_RTGA
   if (l->type == IMAGE_TYPE_TGA && (st == IMAGE_LOADER_WAIT || st == IMAGE_LOADER_RUNNING))
   {
      size_t lo, hi;
      size_t at = rtga_consumed((const rtga_t*)l->xfer, &lo, &hi);
      if (!data_transfer_window_pin(dt, lo, hi))
         return (l->state = IMAGE_LOADER_ERROR);
      data_transfer_window_advance(dt, at);
   }
#endif
#ifdef HAVE_RPNG
   if (l->png_stream && (st == IMAGE_LOADER_WAIT || st == IMAGE_LOADER_RUNNING))
      data_transfer_window_advance(dt, rpng_stream_consumed((const rpng_t*)l->xfer));
#endif
#ifdef HAVE_RJPEG
   if (l->type == IMAGE_TYPE_JPEG && (st == IMAGE_LOADER_WAIT || st == IMAGE_LOADER_RUNNING)
         && l->orientation_ready && !l->phase)
   {
      size_t at = rjpeg_consumed_pinned((const rjpeg_t*)l->xfer,
            &l->jpeg_pin_lo, &l->jpeg_pin_hi);
      if (!data_transfer_window_pin(dt, l->jpeg_pin_lo, l->jpeg_pin_hi))
         return (l->state = IMAGE_LOADER_ERROR);
      data_transfer_window_advance(dt, at);
   }
   else if (l->jpeg_pin_hi)
   {
      data_transfer_window_pin(dt, 0, 0);
      l->jpeg_pin_lo = l->jpeg_pin_hi = 0;
   }
#endif
   return st == IMAGE_LOADER_WAIT ? IMAGE_LOADER_RUNNING : st;
}
#endif

#ifdef HAVE_RJPEG
enum image_loader_state image_loader_step_jpeg_window(image_loader_t *l,
      data_transfer_t *dt, int64_t (*now)(void), int64_t deadline)
{
   if (!l || l->type != IMAGE_TYPE_JPEG) return IMAGE_LOADER_ERROR;
   return image_loader_step_window(l, dt, now, deadline);
}

void image_loader_enable_jpeg_previews(image_loader_t *l)
{
   if (l && l->type == IMAGE_TYPE_JPEG)
      l->jpeg_previews = true;
}

bool image_loader_jpeg_preview(image_loader_t *l, struct texture_image *img)
{
   struct image_orientation_pixels orient;
   unsigned w, h, stage;
   uint32_t *pixels;
   int status;
   if (!l || !img || l->type != IMAGE_TYPE_JPEG || !l->orientation_ready)
      return false;
   stage = rjpeg_preview_stage((const rjpeg_t*)l->xfer);
   if (stage <= l->jpeg_shown || !rjpeg_preview((const rjpeg_t*)l->xfer, NULL, &w, &h))
      return false;
   /* Do not keep yielding at the same stage on allocation failure. */
   l->jpeg_shown = stage;
   pixels = (uint32_t*)malloc(w * h * sizeof(*pixels));
   if (!pixels || !rjpeg_preview((const rjpeg_t*)l->xfer, pixels, &w, &h))
   {
      free(pixels);
      return false;
   }
   memset(&orient, 0, sizeof(orient));
   do
      status = image_orientation_pixels_step(&orient, pixels, &w, &h, l->orientation);
   while (!status);
   free(orient.seen);
   if (status < 0)
   {
      free(pixels);
      return false;
   }
   memset(img, 0, sizeof(*img));
   img->pixels = pixels;
   img->width = w;
   img->height = h;
   img->supports_rgba = l->req.rgba;
   return true;
}
#endif

bool image_loader_finish(image_loader_t *l, struct texture_image *img)
{
   if (!l || !img || l->state != IMAGE_LOADER_DONE)
      return false;
   img->pixels        = l->pixels;
   img->compressed    = l->compressed;
   img->planar        = NULL;
   img->width         = l->width;
   img->height        = l->height;
   img->supports_rgba = l->req.rgba;
   img->pix10         = l->pix10;
   img->fp16          = l->fp16;
   l->pixels          = NULL;
   l->compressed      = NULL;
   return true;
}

int image_loader_png_probe(const image_loader_t *l)
{
#ifdef HAVE_RPNG
   int more = 0;
   /* Only a complete read is a verdict: over a partial buffer the walk
    * can only say "not yet", which would read as "still" */
   if (!l || l->type != IMAGE_TYPE_PNG || !l->buf || l->avail < l->len)
      return -1;
   if (l->png_stream)
      return rpng_stream_apng((const rpng_t*)l->xfer);
   if (rpng_is_apng_ex(l->buf, l->len, &more))
      return 1;
   return 0;
#else
   (void)l;
   return -1;
#endif
}

void *image_loader_detach_anim_stream(image_loader_t *l)
{
   if (!l || !l->xfer)
      return NULL;
   return image_transfer_detach_anim_stream(l->xfer, l->type);
}

static void image_loader_release(image_loader_t *l)
{
#ifdef IMAGE_LOADER_HAS_WINDOW
   if (l->window)
      data_transfer_window_pin(l->window, 0, 0);
#endif
   if (l->xfer)
      image_transfer_free(l->xfer, l->type);
   /* After the transfer: the decoder reads the hooks until it goes */
   image_loader_rows_end(l);
   if (l->compressed)
      texture_compressed_free(l->compressed);
   free(l->orientation_pixels.seen);
   free(l->pixels);
}

void image_loader_free(image_loader_t *l)
{
   if (!l)
      return;
   image_loader_release(l);
   if (!l->borrowed_storage)
      free(l);
}

static void image_texture_clear(struct texture_image *img)
{
   img->supports_rgba = false;
   img->pixels        = NULL;
   img->width         = 0;
   img->height        = 0;
   img->compressed    = NULL;
   img->planar        = NULL;
   img->pix10         = false;
   img->fp16          = false;
}

#ifdef IMAGE_LOADER_HAS_WINDOW
bool image_texture_load_window_sink_probe(struct data_transfer *window,
      struct texture_image *out_img, enum image_type_enum type,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud, int *png_probe,
      unsigned cap, const struct image_row_sink *sink)
{
   image_loader_t loader;
   enum image_loader_state st;
   bool loaded;

   memset(&loader, 0, sizeof(loader));
   image_loader_init(&loader, type, req);
   image_loader_set_abort(&loader, should_abort, ud);
   image_loader_set_row_sink(&loader, cap, sink);
   do
      st = image_loader_step_window(&loader, window, NULL, 0);
   while (st == IMAGE_LOADER_RUNNING);
   loaded = st == IMAGE_LOADER_DONE && image_loader_finish(&loader, out_img);
   if (loaded && png_probe)
      *png_probe = image_loader_png_probe(&loader);
   image_loader_release(&loader);
   return loaded;
}
#endif

bool image_texture_load_buffer_sink_probe(data_transfer_t *keep,
      bool *kept, struct texture_image *out_img,
      enum image_type_enum type, const void *ptr, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *abort_ud, int *png_probe,
      unsigned cap, const struct image_row_sink *sink)
{
   return image_texture_load_buffer_sink_pooled(NULL, keep, kept, out_img,
         type, ptr, len, req, should_abort, abort_ud, png_probe, cap, sink);
}

bool image_texture_load_buffer_sink_pooled(struct rpng_pool *pool,
      data_transfer_t *keep,
      bool *kept, struct texture_image *out_img,
      enum image_type_enum type, const void *ptr, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *abort_ud, int *png_probe,
      unsigned cap, const struct image_row_sink *sink)
{
   image_loader_t loader;
   image_loader_t *l = &loader;
   enum image_loader_state st;

   if (!out_img)
      return false;
   out_img->compressed = NULL;
   out_img->planar     = NULL;
   if (!ptr || !len || type == IMAGE_TYPE_NONE)
   {
      image_texture_clear(out_img);
      return false;
   }
   memset(l, 0, sizeof(*l));
   image_loader_init(l, type, req);
   image_loader_set_abort(l, should_abort, abort_ud);
   image_loader_set_row_sink(l, cap, sink);
#ifdef HAVE_RPNG
   l->png_pool = pool;
#else
   (void)pool;
#endif
   image_loader_keep_source(l, keep);
   if (!image_loader_start(l, ptr, len, len))
   {
      image_loader_release(l);
      return false;
   }
   st = image_loader_step(l, NULL, 0);
   if (kept)
      *kept = image_loader_source_kept(l);
   if (st == IMAGE_LOADER_DONE && image_loader_finish(l, out_img))
   {
      if (png_probe)
         *png_probe = image_loader_png_probe(l);
      image_loader_release(l);
      return true;
   }
   image_loader_release(l);
   image_texture_clear(out_img);
   return false;
}

bool image_texture_load_buffer_probe(data_transfer_t *keep,
      bool *kept, struct texture_image *out_img,
      enum image_type_enum type, const void *ptr, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *abort_ud, int *png_probe)
{
   return image_texture_load_buffer_sink_probe(keep, kept, out_img, type, ptr, len,
         req, should_abort, abort_ud, png_probe, 0, NULL);
}

bool image_texture_load_buffer_sink(data_transfer_t *keep,
      bool *kept, struct texture_image *out_img,
      enum image_type_enum type, const void *ptr, size_t len,
      const image_texture_request_t *req, unsigned cap,
      const struct image_row_sink *sink)
{
   return image_texture_load_buffer_sink_probe(keep, kept, out_img, type, ptr, len,
         req, NULL, NULL, NULL, cap, sink);
}

bool image_texture_load_buffer_sink_ex(data_transfer_t *keep,
      bool *kept, struct texture_image *out_img,
      enum image_type_enum type, const void *ptr, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *abort_ud,
      unsigned cap, const struct image_row_sink *sink)
{
   return image_texture_load_buffer_sink_probe(keep, kept, out_img, type, ptr, len,
         req, should_abort, abort_ud, NULL, cap, sink);
}

bool image_texture_load_buffer_request(struct texture_image *out_img,
      enum image_type_enum type, const void *ptr, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *abort_ud)
{
   return image_texture_load_buffer_probe(NULL, NULL, out_img, type, ptr, len, req,
         should_abort, abort_ud, NULL);
}

/* The request the plain loads carry: the caller's image, whose
 * ->pix10 asks for 10-bit on the way in */
static void image_texture_request_of(const struct texture_image *img,
      image_texture_request_t *req)
{
   req->rgba            = img->supports_rgba;
   req->want_10bit      = img->pix10;
   req->want_fp16       = false;
   req->want_compressed = true;
   req->jpeg_thumbnail  = false;
}


void image_texture_free(struct texture_image *img)
{
   if (!img)
      return;

   if (img->compressed)
   {
      texture_compressed_free(img->compressed);
      img->compressed = NULL;
   }
   if (img->pixels)
      free(img->pixels);
   img->width  = 0;
   img->height = 0;
   img->pixels = NULL;
}

bool image_texture_realize_rgba(struct texture_image *img)
{
   struct texture_compressed *tc;
   void    *decoded = NULL;
   void    *xfer;
   unsigned w       = 0;
   unsigned h       = 0;
   int      ret;

   if (!img)
      return false;
   if (img->pixels)               /* already decoded */
      return true;
   tc = img->compressed;
   if (!tc || !tc->storage)
      return false;

   xfer = image_transfer_new(tc->type);
   if (!xfer)
      return false;
   image_transfer_set_buffer_ptr(xfer, tc->type,
         (uint8_t*)tc->storage, tc->storage_len);
   if (!image_transfer_start(xfer, tc->type))
   {
      image_transfer_free(xfer, tc->type);
      return false;
   }
   while (image_transfer_iterate(xfer, tc->type));
   if (!image_transfer_is_valid(xfer, tc->type))
   {
      image_transfer_free(xfer, tc->type);
      return false;
   }
   do
   {
      ret = image_transfer_process(xfer, tc->type,
            (uint32_t**)&decoded, tc->storage_len, &w, &h,
            img->supports_rgba);
   } while (ret == IMAGE_PROCESS_NEXT);
   image_transfer_free(xfer, tc->type);

   if (     ret == IMAGE_PROCESS_ERROR
         || ret == IMAGE_PROCESS_ERROR_END
         || !decoded)
      return false;

   img->pixels = (uint32_t*)decoded;
   img->width  = w;
   img->height = h;
   return true;
}

void image_texture_narrow_10bit(struct texture_image *img)
{
   if (!img || !img->pix10 || !img->pixels)
      return;
   image_texture_narrow_10bit_row(img->pixels, img->pixels,
         (size_t)img->width * img->height, img->supports_rgba);
   img->pix10 = false;
}

static void image_texture_gx_row(uint16_t *d, const uint16_t *s, unsigned tiles)
{
   unsigned x;
   for (x = 0; x < tiles; x++, s += 8)
   {
      uint16_t *out = d + (size_t)32 * x;
      /* The last tile can overlap its own input. Load it first. */
      uint16_t ar0 = s[0], gb0 = s[1], ar1 = s[2], gb1 = s[3];
      uint16_t ar2 = s[4], gb2 = s[5], ar3 = s[6], gb3 = s[7];
      out[ 0] = ar0;
      out[16] = gb0;
      out[ 1] = ar1;
      out[17] = gb1;
      out[ 2] = ar2;
      out[18] = gb2;
      out[ 3] = ar3;
      out[19] = gb3;
   }
}

bool image_texture_tile_gx(struct texture_image *img)
{
   unsigned tiles, i, direct[4];
   size_t pitch, saved;
   uint16_t *band, *dst;

   if (!img || !img->pixels || !img->width || !img->height)
      return false;

   pitch = (size_t)img->width * 2;
   tiles = img->width / 4;
   if (!tiles || img->height < 4)
   {
      img->width  &= ~3u;
      img->height &= ~3u;
      return true;
   }

   /* In units of four pixels, k tiles write up to 4*k while the next
    * input in row r starts at or beyond r*tiles + k. Process these
    * safe prefixes in row order: each ends before the next row starts.
    * Rounding the output width down only increases the separation. */
   direct[0] = 0;
   direct[1] = tiles / 3;
   direct[2] = 2 * tiles / 3;
   direct[3] = tiles;
   saved     = (size_t)8 * (3 * tiles - direct[1] - direct[2]);
   if (!(band = (uint16_t*)malloc(saved * sizeof(*band))))
      return false;

   img->width  &= ~3u;
   img->height &= ~3u;
   dst          = (uint16_t*)img->pixels;

   for (i = 0; i < img->height; i += 4, dst += (size_t)32 * tiles)
   {
      const uint16_t *src = (const uint16_t*)img->pixels + i * pitch;
      uint16_t *tail = band;
      unsigned row;

      /* Save each suffix before writing its row's prefix. */
      for (row = 0; row < 4; row++, src += pitch)
      {
         size_t n = (size_t)8 * (tiles - direct[row]);
         if (n)
         {
            memcpy(tail, src + (size_t)8 * direct[row], n * sizeof(*tail));
            tail += n;
         }
         if (direct[row])
            image_texture_gx_row(dst + row * 4, src, direct[row]);
      }
      tail = band;
      for (row = 0; row < 3; row++)
      {
         unsigned n = tiles - direct[row];
         image_texture_gx_row(dst + (size_t)32 * direct[row] + row * 4,
               tail, n);
         tail += (size_t)8 * n;
      }
   }

   free(band);
   return true;
}

size_t image_texture_tile_gx_size(unsigned width, unsigned height)
{
   return (size_t)((width + 3) & ~3u) * ((height + 3) & ~3u)
      * sizeof(uint32_t);
}

/* See image.h. A tile is 32 halfwords: AR of its sixteen texels row by
 * row, then GB. Values, not memory order, so it is right on the GX's
 * big-endian bus whatever host runs the tests. */
void image_texture_tile_gx_copy(uint16_t *dst, const uint32_t *src,
      unsigned width, unsigned height, bool rgba)
{
   unsigned tx, ty, r, c;
   unsigned tw = (width + 3) & ~3u;
   unsigned th = (height + 3) & ~3u;

   for (ty = 0; ty < th; ty += 4)
      for (tx = 0; tx < tw; tx += 4, dst += 32)
         for (r = 0; r < 4; r++)
            for (c = 0; c < 4; c++)
            {
               unsigned x = tx + c;
               unsigned y = ty + r;
               unsigned k = r * 4 + c;
               if (x >= width || y >= height)
               {
                  dst[k]      = 0;
                  dst[16 + k] = 0;
               }
               else if (rgba)
               {
                  const uint8_t *b = (const uint8_t*)(src
                        + (size_t)y * width + x);
                  dst[k]      = (uint16_t)((b[3] << 8) | b[0]);
                  dst[16 + k] = (uint16_t)((b[1] << 8) | b[2]);
               }
               else
               {
                  uint32_t p  = src[(size_t)y * width + x];
                  dst[k]      = (uint16_t)(p >> 16);
                  dst[16 + k] = (uint16_t)p;
               }
            }
}

bool image_texture_load_buffer(struct texture_image *out_img,
   enum image_type_enum type, void *buffer, size_t buffer_len)
{
   image_texture_request_t req;
   image_texture_request_of(out_img, &req);
   return image_texture_load_buffer_request(out_img, type, buffer,
         buffer_len, &req, NULL, NULL);
}

