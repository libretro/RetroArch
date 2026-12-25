/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <formats/data_transfer.h>
#include <streams/data_transfer_file.h>
#include <formats/image.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <features/features_cpu.h>

#include "task_file_transfer.h"
#include "task_image_art.h"
#include "tasks_internal.h"

#include "../configuration.h"
#include "../gfx/gfx_surface.h"

enum image_flags_enum
{
   /* The decode is through; the task completes once the read is too
    * (a still decoded from a prefix declares the read done itself) */
   IMAGE_FLAG_IS_FINISHED                = (1 << 0),
   /* The caller takes half floats (TASK_IMAGE_LOAD_HDR): an HDR video
    * still is asked for them where the driver offers FP16. */
   IMAGE_FLAG_WANT_HDR                   = (1 << 1),
   IMAGE_FLAG_INLINE_RESULT              = (1 << 2)
};

struct nbio_image_handle
{
   image_loader_t *loader;
   task_image_art_t *art;
   unsigned frame_duration;
   unsigned upscale_threshold;
   unsigned downscale_cap;
   enum image_type_enum type;
   uint8_t flags;
   bool supports_rgba;
};

/* The queue owns one allocation. The transfer is first so its address
 * is also the task state passed to the shared file handler. Only audio
 * requests append an artwork scanner. Any owned path comes last. */
struct task_image_state
{
   nbio_handle_t nbio;
   struct nbio_image_handle image;
};

/* Only callbacks opting into borrowed images use this larger state.
 * The queue runs cleanup after the callback has moved any pixels. */
struct task_image_inline
{
   struct task_image_state state;
   struct texture_image result;
};

/* Decode-time window, shared by every image task in a tick.
 *
 * The decode steps below run against frame_duration per task, and
 * retro_task_regular_gather() runs every running task's handler once
 * per frame, so a per-task budget multiplies exactly the way the
 * file-I/O slice in task_file_transfer.c used to: eight concurrent
 * large decodes could each legitimately consume a frame of CPU in a
 * single gather.  Same fix, same shape: a shared allowance of
 * frame_duration per window, with each task keeping its first
 * iteration (the loader runs one before consulting the deadline), so
 * a queue whose window is already spent still progresses.
 *
 * The period is twice the allowance, and the ratio is load-bearing.
 * With period == allowance, a task that consumes its whole allowance
 * has by definition advanced wall time a full period, so the next
 * task in the same gather finds the window expired, resets it, and
 * takes a full allowance too: the multiplication survives intact.
 * (Caught by simulation, not inspection.  The I/O slice never hits
 * this only because its allowance is a quarter of its period.)  At
 * allowance <= period/2 a mid-gather reset is impossible - the
 * spender cannot age the window past the period on its own - while
 * gathers a frame apart still find it expired and replenished.
 *
 * A single task is unchanged: the same frame_duration per gather it
 * always had, at the same sustained rate - the elapsed frame plus
 * the allowance it spent age the window past the period by the next
 * gather.
 *
 * Declined under a threaded task queue for the reason the I/O slice
 * declines: there the handler runs on the worker thread, there is no
 * frame to protect, and a shared static across threads would be a
 * race for no benefit. */
static retro_time_t image_decode_slice_start;
static retro_time_t image_decode_slice_used;

static retro_time_t task_image_decode_slice_open(
      unsigned frame_duration, retro_time_t *start)
{
   retro_time_t now = cpu_features_get_time_usec();
   *start           = now;
   if (task_queue_is_threaded())
      return (retro_time_t)frame_duration;
   if (now - image_decode_slice_start
         >= (retro_time_t)frame_duration * 2)
   {
      image_decode_slice_start = now;
      image_decode_slice_used  = 0;
   }
   return (image_decode_slice_used < (retro_time_t)frame_duration)
      ? (retro_time_t)frame_duration - image_decode_slice_used
      : 0;
}

static void task_image_decode_slice_close(retro_time_t start)
{
   if (task_queue_is_threaded())
      return;
   image_decode_slice_used += cpu_features_get_time_usec() - start;
}

static void task_image_cleanup(nbio_handle_t *nbio)
{
   struct nbio_image_handle *image = (struct nbio_image_handle*)nbio->data;

   if (image)
   {
      if (image->flags & IMAGE_FLAG_INLINE_RESULT)
         image_texture_free(&((struct task_image_inline*)nbio)->result);
      image_loader_free(image->loader);
      image->loader = NULL;
      if (image->art)
         task_image_art_free(image->art);
   }
   /* The video early-completion path can finish the task with the
    * read still in flight; both spines cancel it before releasing -
    * for an unwanted (never-detached) thumbnail that is the pay-off:
    * the rest of the file is simply never read. */
   nbio_xfer_close(nbio);
   nbio->path        = NULL;
   nbio->data        = NULL;
}

static void task_image_load_free(retro_task_t *task)
{
   nbio_handle_t *nbio  = task ? (nbio_handle_t*)task->state : NULL;

   if (nbio)
      task_image_cleanup(nbio);
}

/* Open the loader over the nbio buffer and start the decode.  Called
 * from cb_nbio_image_thumbnail when the read completes, and - for the
 * types whose decoders can work against a growing buffer - early,
 * while the read is still running ('partial'): the buffer pointer is
 * stable (every backend sizes or maps it up front), the loader is
 * told how much has arrived, and nbio->is_finished is left unset so
 * the task keeps pumping the file. */
static int task_image_thumbnail_setup(nbio_handle_t *nbio, bool partial)
{
   image_texture_request_t req;
   gfx_surface_requirements_t want;
   void *ptr                       = NULL;
   size_t len                      = 0;
   size_t avail                    = 0;
   struct nbio_image_handle *image = nbio  ? (struct nbio_image_handle*)nbio->data : NULL;
   settings_t *settings            = config_get_ptr();
   float refresh_rate              = 0.0f;

   if (!image)
      return -1;

   ptr = (void*)nbio_xfer_ptr(nbio, &len);
   avail = len;
   if (partial || image->art)
   {
      size_t done = 0, total = 0;
      nbio_xfer_progress(nbio, &done, &total);
      avail = done;
   }
   if (image->art)
   {
      int result = task_image_art_scan(image->art, (const uint8_t*)ptr, len, avail);
      if (image->art->skip_to)
      {
         data_transfer_prefix_inert(nbio->xfer, image->art->skip_from, image->art->skip_to);
         image->art->skip_to = 0;
      }
      if (result == 2) BIT32_SET(nbio->status_flags, NBIO_FLAG_IMAGE_SCAN_READY);
      else BIT32_CLEAR(nbio->status_flags, NBIO_FLAG_IMAGE_SCAN_READY);
      if (result == 2 || (result == 0 && partial)) return 1;
      if (result != 1) return -1;
      image->type = image->art->type;
      ptr = (void*)(image->art->payload ? image->art->payload
            : (const uint8_t*)ptr + image->art->offset);
      len = avail = image->art->size;
   }

   /* The decoders bake the output channel order from the request.
    * It was captured when this load was queued, but the driver's
    * wanted order is reset on every video reinit (core start/stop),
    * so a value sampled in that window can disagree with the driver's
    * actual upload format and yield R/B-swapped images.  Re-sample it
    * here, once, at decode start (after any reinit has settled). */
   gfx_surface_query_requirements(0, &want);
   image->supports_rgba = want.rgba;
   /* Half floats only for a caller that said it takes them: nothing
    * narrows them, and a consumer that reads the pixels itself (RGUI)
    * has no use for linear light. No compressed payload: it would
    * decode on the main thread at upload for a driver that cannot
    * sample it; this task decodes here. */
   gfx_surface_image_request(&req, want.rgba,
         (image->flags & IMAGE_FLAG_WANT_HDR) ? GFX_SURFACE_REQ_HDR : 0);

   req.jpeg_thumbnail = true;
   /* Thumbnail tasks keep the loader after the result descriptor.
    * Initialise only here so the channel order reflects any reinit. */
   if (image->flags & IMAGE_FLAG_INLINE_RESULT)
      image->loader = image_loader_init_inplace(
            (struct task_image_inline*)nbio + 1, image_loader_size(),
            image->type, &req);
   else
      image->loader = image_loader_new(image->type, &req);
   if (!image->loader)
      return -1;
   /* Headed for image_texture_scale's cap: where the decoder can, the
    * rows go straight to that size and the full-size image is never
    * made (the scale then leaves the result as it is) */
   image_loader_set_row_sink(image->loader, image->downscale_cap,
         &image_texture_downscale_sink);

   if (!image_loader_start(image->loader, ptr, len, avail))
   {
      task_image_cleanup(nbio);
      return -1;
   }

   /* Set task iteration duration */
   if (settings)
      refresh_rate = settings->floats.video_refresh_rate;

   if (refresh_rate <= 0.0f)
      refresh_rate = 60.0f;
   image->frame_duration = (unsigned)((1.0 / refresh_rate) * 1000000.0f);

   image->flags                   &= ~IMAGE_FLAG_IS_FINISHED;
   if (!partial || image->art)
      nbio->is_finished            = true;

   return 0;
}

static int cb_nbio_image_thumbnail(void *data, size_t len)
{
   nbio_handle_t *nbio             = (nbio_handle_t*)data;
   struct nbio_image_handle *image = nbio ? (struct nbio_image_handle*)nbio->data : NULL;

   if (!image)
      return -1;
   if (image->loader)
   {
      /* The early path already started the decode while the read was
       * running; the read has now completed - tell the loader the
       * whole buffer is valid and let the task's normal completion
       * gate see the read as done.  The decoder may still be mid-walk
       * (stalled at the byte frontier when the last bytes landed);
       * the next tick resumes and completes it. */
      image_loader_set_avail(image->loader, (size_t)-1);
      nbio->is_finished = true;
      return 0;
   }
   if (image->art)
   {
      nbio->is_finished = true;
      return 0;
   }
   return task_image_thumbnail_setup(nbio, false);
}

bool task_image_load_handler(retro_task_t *task)
{
   uint8_t flg;
   nbio_handle_t            *nbio  = NULL;
   struct nbio_image_handle *image = NULL;

   if (!task || !task->state)
      return false;

   nbio  = (nbio_handle_t*)task->state;
   image = (struct nbio_image_handle*)nbio->data;

   if (image)
   {
      if (!image->loader)
      {
         /* Start decoding while the file is still being read where
          * the decoder can: the still usually needs only the header
          * and the first keyframe (video) or paints incrementally
          * (PNG/JPEG), so the decode overlaps the read instead of
          * waiting for the completion callback.  Cheap: two field
          * reads and a header check on the resident bytes. */
         if (image->art && nbio->xfer)
         {
            if (task_image_thumbnail_setup(nbio, !nbio->is_finished) < 0)
               return false;
         }
         else if (nbio->xfer && !nbio->is_finished)
         {
            size_t done = 0, total = 0;
            if (     nbio_xfer_progress(nbio, &done, &total) && done > 0
                  && image_loader_ready(image->type,
                     nbio_xfer_ptr(nbio, NULL), done))
               task_image_thumbnail_setup(nbio, true);
         }
         return true;
      }

      if (!(image->flags & IMAGE_FLAG_IS_FINISHED))
      {
         retro_time_t start_time;
         retro_time_t allowance;
         enum image_loader_state st;

         /* A decoder painting from a prefix walls at the resident
          * frontier: raise it each tick as the read advances.  A no-op
          * once the read has completed. */
         if (!nbio->is_finished && nbio->xfer && !image->art)
         {
            size_t done = 0, total = 0;
            if (nbio_xfer_progress(nbio, &done, &total))
               image_loader_set_avail(image->loader, done);
         }

         allowance = task_image_decode_slice_open(
               image->frame_duration, &start_time);
         st        = image_loader_step(image->loader,
               cpu_features_get_time_usec, start_time + allowance);
         task_image_decode_slice_close(start_time);

         if (st == IMAGE_LOADER_ERROR)
            return false;
         if (st == IMAGE_LOADER_DONE)
         {
            /* A still decoded from a prefix needs no more of the
             * file: the task completes now and the read is cancelled
             * with it. */
            image->flags     |= IMAGE_FLAG_IS_FINISHED;
            nbio->is_finished = true;
         }
      }
   }

   flg = task_get_flags(task);

   if (     nbio->is_finished
         && (image && (image->flags & IMAGE_FLAG_IS_FINISHED))
         && ((!((flg & RETRO_TASK_FLG_CANCELLED) > 0))))
   {
      bool borrowed = (image->flags & IMAGE_FLAG_INLINE_RESULT) != 0;
      struct texture_image *img = borrowed
            ? &((struct task_image_inline*)nbio)->result
            : (struct texture_image*)malloc(sizeof(*img));

      if (img)
      {
         if (image_loader_finish(image->loader, img))
            image_texture_scale(img,
                  image->upscale_threshold, image->downscale_cap);
         else
         {
            if (!borrowed)
               free(img);
            img = NULL;
         }
      }

      task_set_data(task, img);

      return false;
   }

   return true;
}

size_t task_image_source_size(retro_task_t *task)
{
   nbio_handle_t *nbio = task ? (nbio_handle_t*)task->state : NULL;
   size_t length = 0;
   if (nbio && nbio->xfer && BIT32_GET(nbio->status_flags, NBIO_FLAG_IMAGE_TASK))
      data_transfer_ptr(nbio->xfer, &length);
   return length;
}

bool task_image_detach_video_stream(retro_task_t *task,
      void **stream, enum image_type_enum *type,
      struct data_transfer **xfer_owner, void **buf, size_t *len)
{
   nbio_handle_t *nbio;
   struct nbio_image_handle *image;
   void *s;
   void *ptr;
   size_t l                        = 0;

   if (!task || !stream || !type || !xfer_owner || !buf || !len)
      return false;
   if (!(nbio = (nbio_handle_t*)task->state))
      return false;
   /* nbio->data is only a struct nbio_image_handle for image-load
    * tasks; the audio mixer tasks share nbio_handle_t with a different
    * payload. */
   if (!BIT32_GET(nbio->status_flags, NBIO_FLAG_IMAGE_TASK))
      return false;
   if (!(image = (struct nbio_image_handle*)nbio->data))
      return false;
   if (!image->loader)
      return false;
   /* The stream borrows the transfer's buffer, so without a transfer
    * to hand over there is nothing to detach onto: leave the stream
    * attached (the loader's free closes it).  Video loads always
    * travel the data_transfer spine. */
   if (!nbio->xfer)
      return false;
   if (!(ptr = (void*)data_transfer_ptr(nbio->xfer, &l)) || !l)
      return false;

   if (!(s = image_loader_detach_anim_stream(image->loader)))
      return false;

   *stream       = s;
   *type         = image->type;
   *buf          = ptr;
   *len          = l;
   /* Hand over the transfer: the buffer the stream borrows lives
    * inside it, and its fill may still be in flight (the adopter
    * pumps it on).  task_image_cleanup tolerates the NULL. */
   *xfer_owner   = nbio->xfer;
   nbio->xfer    = NULL;
   return true;
}

int task_image_png_probe(retro_task_t *task)
{
   nbio_handle_t *nbio;
   struct nbio_image_handle *image;

   if (!task || !(nbio = (nbio_handle_t*)task->state))
      return -1;
   if (!BIT32_GET(nbio->status_flags, NBIO_FLAG_IMAGE_TASK))
      return -1;
   if (!(image = (struct nbio_image_handle*)nbio->data))
      return -1;
   /* Only a completed read is a verdict: a short or detached transfer
    * reports unknown and the caller probes the file, as it always
    * did. */
   if (!nbio->xfer || !data_transfer_complete(nbio->xfer))
      return -1;
   return image_loader_png_probe(image->loader);
}

/* ---- A set of stills ---------------------------------------------- */

typedef struct
{
   /* The worker consumes the path before publishing its result. */
   union
   {
      const char *path;
      struct texture_image *img;
   } data;
   void *ud;
   int png_probe;
} task_image_set_item_t;

typedef struct
{
   uint64_t tag;
   task_image_set_cb_t cb;
   image_texture_request_t req;
   struct texture_image *images; /* optional inline results after items */
   unsigned n;
   unsigned upscale_threshold;
   unsigned downscale_cap;
   uint8_t flags;
} task_image_set_t;

/* The items immediately follow the header in the same allocation. */
static INLINE task_image_set_item_t *task_image_set_items(task_image_set_t *set)
{
   return (task_image_set_item_t*)(set + 1);
}

static bool task_image_set_cancelled(void *ud)
{
   return (task_get_flags((retro_task_t*)ud) & RETRO_TASK_FLG_CANCELLED)
      ? true : false;
}

/* One file of the set, on whichever thread the set runs it: read
 * whole, decoded to the set's request, resampled. The read and the
 * decode both stop once the set is cancelled. */
static void task_image_set_one(unsigned i, void *ud)
{
   retro_task_t          *task = (retro_task_t*)ud;
   task_image_set_t      *set  = (task_image_set_t*)task->state;
   task_image_set_item_t *item = task_image_set_items(set) + i;
   const char *path            = item->data.path;
   enum image_type_enum type   = image_texture_get_type(path);
   struct data_transfer *dt;
   task_image_art_t art;
   const uint8_t *ptr;
   size_t len = 0;
   bool kept  = false;
   bool artwork = type == IMAGE_TYPE_NONE && task_image_art_path(path);

   item->data.img  = NULL;
   item->png_probe = -1;
   if (     (type == IMAGE_TYPE_NONE && !artwork)
         || task_image_set_cancelled(task)
         || !(dt = task_image_transfer_open(path)))
      return;
   if (artwork)
   {
      int result = 0;
      memset(&art, 0, sizeof(art));
      do
      {
         if (task_image_set_cancelled(task)) break;
         ptr = data_transfer_ptr(dt, &len);
         result = task_image_art_scan(&art, ptr, len, data_transfer_avail(dt));
         if (art.skip_to)
         {
            data_transfer_prefix_inert(dt, art.skip_from, art.skip_to);
            art.skip_to = 0;
         }
         if (result == 2) continue;
         if (result != 0 || data_transfer_complete(dt)
               || data_transfer_failed(dt) || data_transfer_capped(dt)) break;
         data_transfer_iterate(dt, 65536);
      } while (true);
      if (task_image_set_cancelled(task) || result != 1)
      {
         task_image_art_free(&art);
         data_transfer_free(dt);
         return;
      }
      ptr = art.payload ? art.payload : data_transfer_ptr(dt, &len) + art.offset;
      len = art.size;
      type = art.type;
   }
   else
   {
      data_transfer_iterate(dt, 0);
      ptr = data_transfer_ptr(dt, &len);
   }
   if (     (artwork || data_transfer_complete(dt)) && ptr && len
         && (item->data.img = set->images ? &set->images[i]
            : (struct texture_image*)malloc(sizeof(*item->data.img))))
   {
      if (image_texture_load_buffer_sink_probe(dt, &kept, item->data.img,
               type, ptr, len, &set->req, task_image_set_cancelled,
               task, &item->png_probe, set->downscale_cap,
               &image_texture_downscale_sink))
         image_texture_scale(item->data.img,
               set->upscale_threshold, set->downscale_cap);
      else
      {
         if (!set->images)
            free(item->data.img);
         item->data.img = NULL;
      }
   }
   if (artwork)
      task_image_art_free(&art);
   if (!kept)
      data_transfer_free(dt);
}

/* The worker: the whole set at once, then done. Its decodes run
 * alongside one another, not alongside the other tasks' slices; a set
 * is a few images, the cores' worth. */
static void task_image_set_handler(retro_task_t *task)
{
   task_image_set_t *set = (task_image_set_t*)task->state;
   gfx_surface_requirements_t want;

   /* Asked now rather than at the push: the driver's answers reset on
    * a reinit, which may have happened since. */
   gfx_surface_query_requirements(0, &want);
   gfx_surface_image_request(&set->req, want.rgba,
         (set->flags & IMAGE_FLAG_WANT_HDR) ? GFX_SURFACE_REQ_HDR : 0);

   set->req.jpeg_thumbnail = true;
   image_texture_set_run_ex(set->n, task_image_set_one, task,
         data_transfer_pool_flush);
   /* All indices have run and joined, including cancelled items.
    * Until then cleanup must never interpret a path as an image. */
   set->flags |= IMAGE_FLAG_IS_FINISHED;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* Main thread: every file to its caller, in order */
static void task_image_set_done(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   task_image_set_t *set = (task_image_set_t*)task->state;
   unsigned i;
   (void)task_data;
   (void)user_data;
   (void)error;
   if (!set)
      return;
   for (i = 0; i < set->n; i++)
   {
      task_image_set_item_t *item = task_image_set_items(set) + i;
      if (set->flags & IMAGE_FLAG_IS_FINISHED)
      {
         set->cb(item->data.img, item->png_probe, item->ud);
         if (set->images && item->data.img)
            image_texture_free(item->data.img);
      }
      else
         set->cb(NULL, 0, item->ud);
   }
   /* All results have been delivered or released. Cleanup only needs
    * to walk the items when retirement skipped delivery. */
   set->n = 0;
}

static void task_image_set_release_images(task_image_set_t *set)
{
   unsigned i;
   unsigned n = (set->flags & IMAGE_FLAG_IS_FINISHED) ? set->n : 0;
   for (i = 0; i < n; i++)
   {
      task_image_set_item_t *item = task_image_set_items(set) + i;
      if (item->data.img)
      {
         image_texture_free(item->data.img);
         if (!set->images)
            free(item->data.img);
      }
   }
}

static void task_image_set_cleanup(retro_task_t *task)
{
   if (task && task->state)
      task_image_set_release_images((task_image_set_t*)task->state);
}

bool task_push_image_load_set(const char *const *paths,
      void *const *item_uds, unsigned n, unsigned load_flags,
      unsigned upscale_threshold, unsigned downscale_cap,
      task_image_set_cb_t cb, uint64_t tag)
{
   task_image_set_t *set;
   retro_task_t *t;
   unsigned i;
   size_t count = n;
   bool inline_images = (load_flags & TASK_IMAGE_LOAD_BORROW_IMAGES) != 0;
   size_t stride = sizeof(task_image_set_item_t)
         + (inline_images ? sizeof(struct texture_image) : 0);
   size_t bytes;
   char *dst = NULL;
   bool borrow = (load_flags & TASK_IMAGE_LOAD_BORROW_PATHS) != 0;

   /* Owned strings follow the items and share their lifetime. Borrowed
    * strings need neither a sizing pass nor storage in the set. */
   if (!paths || !n || !cb
         || count > ((size_t)-1 - sizeof(*set)) / stride)
      return false;
   bytes = sizeof(*set) + count * stride;
   if (!borrow)
      for (i = 0; i < n; i++)
      {
         size_t len = paths[i] ? strlen(paths[i]) : 0;
         if (len >= (size_t)-1 - bytes)
            return false;
         bytes += len + 1;
      }
   if (!(t = task_init_with_state(bytes)))
      return false;
   set = (task_image_set_t*)t->state;
   set->n = n;
   set->images = inline_images
         ? (struct texture_image*)(task_image_set_items(set) + count) : NULL;
   if (!borrow)
      dst = (char*)task_image_set_items(set) + count * stride;
   for (i = 0; i < n; i++)
   {
      task_image_set_item_t *item = task_image_set_items(set) + i;
      const char *path = paths[i] ? paths[i] : "";
      if (dst)
      {
         size_t len = strlen(path) + 1;
         memcpy(dst, path, len);
         path = dst;
         dst += len;
      }
      item->data.path = path;
      item->ud = item_uds ? item_uds[i] : NULL;
   }
   set->cb                = cb;
   set->tag               = tag;
   set->upscale_threshold = upscale_threshold;
   set->downscale_cap     = downscale_cap;
   set->flags             = (load_flags & TASK_IMAGE_LOAD_HDR)
      ? IMAGE_FLAG_WANT_HDR : 0;
   if (load_flags & TASK_IMAGE_LOAD_HDR)
   {
      gfx_surface_requirements_t want;
      gfx_surface_query_requirements(0, &want);
   }
   t->handler  = task_image_set_handler;
   t->cleanup  = task_image_set_cleanup;
   t->callback = task_image_set_done;
   task_queue_push(t);
   return true;
}

bool task_image_set_tag(retro_task_t *task, uint64_t *tag)
{
   if (!task || task->handler != task_image_set_handler || !task->state)
      return false;
   if (tag)
      *tag = ((task_image_set_t*)task->state)->tag;
   return true;
}

bool task_push_image_load(const char *fullpath,
      bool supports_rgba, unsigned upscale_threshold,
      unsigned downscale_cap,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_image_load_ex(fullpath,
         supports_rgba ? TASK_IMAGE_LOAD_RGBA : 0,
         upscale_threshold, downscale_cap, cb, user_data);
}

bool task_push_image_load_ex(const char *fullpath, unsigned load_flags,
      unsigned upscale_threshold, unsigned downscale_cap,
      retro_task_callback_t cb, void *user_data)
{
   bool supports_rgba = (load_flags & TASK_IMAGE_LOAD_RGBA) ? true : false;
   enum image_type_enum type = image_texture_get_type(fullpath);
   bool artwork = type == IMAGE_TYPE_NONE && task_image_art_path(fullpath);
   nbio_handle_t             *nbio   = NULL;
   struct nbio_image_handle   *image = NULL;
   retro_task_t                   *t;
   struct task_image_state *state;
   bool borrowed = (load_flags & TASK_IMAGE_LOAD_BORROW_IMAGES) != 0;
   size_t base_size = borrowed
         ? sizeof(struct task_image_inline) + image_loader_size()
         : sizeof(*state);
   size_t state_size = base_size + (artwork ? sizeof(task_image_art_t) : 0);
   size_t path_size = 0;

   /* Unsupported audio has no artwork loader; do not read its audio payload just
    * to discover that it is not an image. */
   if (type == IMAGE_TYPE_NONE && !artwork) return false;
   if (!(load_flags & TASK_IMAGE_LOAD_BORROW_PATHS))
   {
      path_size = strlen(fullpath) + 1;
      if (path_size > (size_t)-1 - state_size)
         return false;
   }
   if (!(t = task_init_with_state(state_size + path_size)))
      return false;
   state = (struct task_image_state*)t->state;
   nbio  = &state->nbio;
   image = &state->image;
   if (path_size)
   {
      nbio->path = (char*)state + state_size;
      memcpy(nbio->path, fullpath, path_size);
   }
   else
      nbio->path = (char*)fullpath;

   nbio->type          = NBIO_TYPE_NONE;
   nbio->is_finished   = false;
   nbio->status        = NBIO_STATUS_INIT;
   nbio->status_flags  = 0;
   nbio->data          = NULL;
   nbio->xfer          = NULL;
   nbio->cb            = &cb_nbio_image_thumbnail;

   if (supports_rgba)
      BIT32_SET(nbio->status_flags, NBIO_FLAG_IMAGE_SUPPORTS_RGBA);
   BIT32_SET(nbio->status_flags, NBIO_FLAG_IMAGE_TASK);

   image->type                       = type;
   image->loader                     = NULL;
   image->art = artwork ? (task_image_art_t*)((char*)state + base_size) : NULL;
   if (image->art)
      memset(image->art, 0, sizeof(*image->art));
   image->frame_duration             = 0;
   image->upscale_threshold          = upscale_threshold;
   image->downscale_cap              = downscale_cap;

   image->flags                      = (load_flags & TASK_IMAGE_LOAD_HDR)
      ? IMAGE_FLAG_WANT_HDR : 0;

   if (borrowed)
   {
      struct task_image_inline *in = (struct task_image_inline*)state;
      memset(&in->result, 0, sizeof(in->result));
      image->flags |= IMAGE_FLAG_INLINE_RESULT;
   }
   image->supports_rgba              = supports_rgba;
   /* HDR can have been switched since the last look: the decode reads
    * what this leaves. */
   if (load_flags & TASK_IMAGE_LOAD_HDR)
   {
      gfx_surface_requirements_t want;
      gfx_surface_query_requirements(0, &want);
   }

   switch (image->type)
   {
      case IMAGE_TYPE_PNG:
         nbio->type = NBIO_TYPE_PNG;
         break;
      case IMAGE_TYPE_JPEG:
         nbio->type = NBIO_TYPE_JPEG;
         break;
      case IMAGE_TYPE_BMP:
         nbio->type = NBIO_TYPE_BMP;
         break;
      case IMAGE_TYPE_TGA:
         nbio->type = NBIO_TYPE_TGA;
         break;
      case IMAGE_TYPE_WEBP:
         nbio->type = NBIO_TYPE_WEBP;
         break;
      case IMAGE_TYPE_WEBM:
         nbio->type = NBIO_TYPE_WEBM;
         break;
      case IMAGE_TYPE_MP4:
         nbio->type = NBIO_TYPE_MP4;
         break;
      case IMAGE_TYPE_GIF:
         nbio->type = NBIO_TYPE_GIF;
         break;
      default:
         nbio->type = NBIO_TYPE_NONE;
         break;
   }

   if (image->art)
   {
      nbio->type = NBIO_TYPE_IMAGE_ART;
      BIT32_SET(nbio->status_flags, NBIO_FLAG_IMAGE_TASK);
   }
   nbio->data          = (struct nbio_image_handle*)image;

   t->handler         = task_file_load_handler;
   t->cleanup         = task_image_load_free;
   t->callback        = cb;
   t->user_data       = user_data;

   task_queue_push(t);

   return true;
}

