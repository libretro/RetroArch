/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (image_texture_file.c).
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


/* The path side of image loading: formats/image_texture.c decodes the
 * bytes it is given, and this reads them from the file. */

#include <stdlib.h>
#include <string.h>

#include <formats/image.h>
#include <formats/data_transfer.h>
#include <streams/data_transfer_file.h>
#include <streams/image_texture_file.h>

struct image_file_abort
{
   bool (*should_abort)(void *ud);
   void *ud;
};

static bool image_file_continue(void *userdata, size_t avail, size_t len)
{
   struct image_file_abort *abort = (struct image_file_abort*)userdata;
   (void)avail;
   (void)len;
   return !abort->should_abort(abort->ud);
}

bool image_texture_load_request(struct texture_image *out_img,
      const char *path, const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud)
{
   return image_texture_load_request_ex(out_img, path, req,
         should_abort, ud, NULL);
}

bool image_texture_load_request_sink_probe(struct texture_image *out_img,
      const char *path, const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud, int *png_probe,
      unsigned cap, const struct image_row_sink *sink)
{
   return image_texture_load_request_sink_batch(NULL, out_img, path, req,
         should_abort, ud, png_probe, cap, sink);
}

void image_png_batch_release(struct image_png_batch *batch)
{
#ifdef HAVE_RPNG
   rpng_pool_release(&batch->pool);
#endif
   data_transfer_free(batch->input);
   batch->input = NULL;
   free(batch->file_spare);
   batch->file_spare = NULL;
}

bool image_texture_load_request_sink_batch(struct image_png_batch *batch,
      struct texture_image *out_img,
      const char *path, const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud, int *png_probe,
      unsigned cap, const struct image_row_sink *sink)
{
   enum image_type_enum type = image_texture_get_type(path);

   if (png_probe)
      *png_probe = -1;
   if (should_abort && should_abort(ud))
      goto failed;

#ifdef IMAGE_LOADER_HAS_WINDOW
   if (out_img && image_loader_window_supported(type)
         && data_transfer_reserve_supported())
   {
      /* A blocking PNG thumbnail can use one resident read instead of
       * reserving virtual memory and refilling in 64 KiB steps. The limit
       * is a threshold, not an allocation size. Keep cancellable opens
       * lazy and retain the usual 64 KiB plus short tail for other loads. */
      bool thumbnail = !should_abort && type == IMAGE_TYPE_PNG && cap && sink;
      bool reuse = batch && !should_abort && type == IMAGE_TYPE_PNG;
      size_t first_read = thumbnail ? 1024 * 1024 : (64 + 4) * 1024;
      data_transfer_t *window = data_transfer_open_window_batch(path, 0,
            should_abort ? 0 : first_read, reuse ? &batch->input : NULL,
            reuse ? &batch->file_spare : NULL);
      if (window)
      {
         bool loaded;
         if ((thumbnail || reuse) && data_transfer_complete(window))
         {
            /* Borrow the whole resident span only for this decode. */
            size_t len;
            const uint8_t *bytes = data_transfer_window_base(window, &len);
            loaded = image_texture_load_buffer_sink_pooled(batch ? &batch->pool : NULL,
                  NULL, NULL, out_img,
                  type, bytes, len, req, NULL, NULL, png_probe, cap, sink);
         }
         else
            loaded = image_texture_load_window_sink_probe(window, out_img,
                  type, req, should_abort, ud, png_probe, cap, sink);
         if (!batch || window != batch->input)
            data_transfer_free(window);
         if (loaded) return true;
         type = IMAGE_TYPE_NONE;
      }
   }
#endif
   if (type != IMAGE_TYPE_NONE)
   {
      /* A zero budget fills to completion in one blocking call, which
       * is this API's contract */
      struct data_transfer *dt = data_transfer_open_prefix(path, 0);
      if (dt)
      {
         size_t file_len    = 0;
         const uint8_t *ptr = NULL;
         bool kept          = false;
         bool loaded;

         if (should_abort)
         {
            struct image_file_abort abort;
            abort.should_abort = should_abort;
            abort.ud = ud;
            data_transfer_iterate_while(dt, 0, image_file_continue, &abort);
         }
         else
            data_transfer_iterate(dt, 0);
         ptr = data_transfer_ptr(dt, &file_len);
         loaded = data_transfer_complete(dt) && ptr && file_len
            && image_texture_load_buffer_sink_probe(dt, &kept, out_img, type,
                  ptr, file_len, req, should_abort, ud, png_probe, cap, sink);
         if (!kept)
            data_transfer_free(dt);
         if (loaded)
            return true;
      }
   }
failed:
   /* nothing to decode leaves the image empty */
   if (out_img)
      image_texture_load_buffer_probe(NULL, NULL, out_img, type, NULL, 0,
            req, NULL, NULL, NULL);
   return false;
}


bool image_texture_load_request_ex(struct texture_image *out_img,
      const char *path, const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud, int *png_probe)
{
   return image_texture_load_request_sink_probe(out_img, path, req, should_abort,
         ud, png_probe, 0, NULL);
}

bool image_texture_load_request_sink(struct texture_image *out_img,
      const char *path, const image_texture_request_t *req,
      unsigned cap, const struct image_row_sink *sink)
{
   return image_texture_load_request_sink_probe(out_img, path, req, NULL, NULL,
         NULL, cap, sink);
}

bool image_texture_load_request_sink_ex(struct texture_image *out_img,
      const char *path, const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud,
      unsigned cap, const struct image_row_sink *sink)
{
   return image_texture_load_request_sink_probe(out_img, path, req, should_abort,
         ud, NULL, cap, sink);
}

bool image_texture_load_ex(struct texture_image *out_img,
      const char *path, bool (*should_abort)(void *ud), void *ud)
{
   image_texture_request_t req;
   req.rgba            = out_img->supports_rgba;
   req.want_10bit      = out_img->pix10;
   req.want_fp16       = false;
   req.want_compressed = true;
   req.jpeg_thumbnail  = false;
   return image_texture_load_request(out_img, path, &req,
         should_abort, ud);
}

bool image_texture_load(struct texture_image *out_img, const char *path)
{
   return image_texture_load_ex(out_img, path, NULL, NULL);
}
