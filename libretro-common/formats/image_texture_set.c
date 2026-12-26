/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (image_texture_set.c).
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
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE
 * OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/*
 * What it implements: batch image work using GCD, worker threads or a
 * serial fallback, with worker cleanup hooks.
 *
 * What it does not implement: a persistent asynchronous job queue; the
 * batch completes before return.
 */

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <formats/image.h>
#include <formats/data_transfer.h>
#include <streams/image_texture_file.h>
#ifdef HAVE_ZIP_ASSETS
#include <file/archive_mount.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <retro_miscellaneous.h>
#endif
#if defined(HAVE_GCD) || defined(HAVE_THREADS)
#include <retro_atomic.h>
#if defined(HAVE_GCD) && !defined(RETRO_ATOMIC_BACKEND_VOLATILE)
#define IMAGE_SET_GCD_POOL
#endif
#endif
#ifdef HAVE_GCD
#include <dispatch/dispatch.h>
#elif defined(HAVE_THREADS)
#include <rthreads/rthreads.h>
#include <features/features_cpu.h>
#if defined(_WIN32) && !defined(_XBOX)
#include <windows.h>
#ifdef HAVE_RPNG
#include "png/rpng_internal.h"
#endif
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0600
#define IMAGE_SET_WIN_POOL
#endif
#endif
#endif

static void image_texture_load_one(unsigned i, void *ud);
static void image_texture_load_batch_item(unsigned i, void *ud,
      struct image_png_batch *batch);

#if defined(IMAGE_SET_GCD_POOL) || (!defined(HAVE_GCD) && defined(HAVE_THREADS))
/* The next index a worker takes */
typedef struct
{
   void (*fn)(unsigned i, void *ud);
   void (*thread_done)(void);
   void *ud;
   retro_atomic_int_t next;
   unsigned n;
} image_texture_set_t;

static void image_texture_set_worker(void *data)
{
   image_texture_set_t *set = (image_texture_set_t*)data;
   struct image_png_batch batch = {0};
#ifdef RPNG_WORKER_POOL
   struct rpng_worker worker = {0};
   struct rpng_worker *prev = NULL;
   if (set->fn == image_texture_load_one)
      prev = rpng_swap_worker_pool(&worker);
#endif
   for (;;)
   {
      unsigned i = (unsigned)retro_atomic_fetch_add_int(&set->next, 1);
      if (i >= set->n)
         break;
      if (set->fn == image_texture_load_one)
         image_texture_load_batch_item(i, set->ud, &batch);
      else
         set->fn(i, set->ud);
   }
   if (set->fn == image_texture_load_one)
      image_png_batch_release(&batch);
#ifdef RPNG_WORKER_POOL
   if (set->fn == image_texture_load_one)
   {
      rpng_swap_worker_pool(prev);
      rpng_pool_release(&worker.pool);
      free(worker.idle);
   }
#endif
}
#endif

#if !defined(HAVE_GCD) && defined(HAVE_THREADS)
static void image_texture_set_thread(void *data)
{
   image_texture_set_t *set = (image_texture_set_t*)data;
   image_texture_set_worker(set);
   if (set->thread_done)
      set->thread_done();
}

#ifdef IMAGE_SET_WIN_POOL
static VOID CALLBACK image_texture_set_work(PTP_CALLBACK_INSTANCE instance,
      PVOID data, PTP_WORK work)
{
   (void)instance;
   (void)work;
   image_texture_set_thread(data);
}
#endif
#endif

void image_texture_set_run(unsigned n,
      void (*fn)(unsigned i, void *ud), void *ud)
{
   image_texture_set_run_ex(n, fn, ud, NULL);
}

static void image_texture_set_run_internal(unsigned n,
      void (*fn)(unsigned i, void *ud), void *ud,
      void (*thread_done)(void), void (*on_caller)(void*), void *arg,
      bool pooled)
{
   unsigned i;
   /* A dispatch pool's threads live on, and their pools with them:
    * bounded, as the task queue's own are */
   (void)thread_done;
   (void)pooled;
   if (!n || !fn)
      return;
#ifdef HAVE_GCD
   if (n > 1)
   {
      if (on_caller)
         on_caller(arg);
#ifdef IMAGE_SET_GCD_POOL
      if (fn == image_texture_load_one)
      {
         /* dispatch_apply joins before returning. Capture the pointer
          * so all blocks claim work from the same cursor, with private
          * decoder storage released when each block finishes. */
         image_texture_set_t set;
         image_texture_set_t *shared = &set;
         set.fn = fn;
         set.ud = ud;
         set.n  = n;
         set.thread_done = NULL;
         retro_atomic_int_init(&set.next, 0);
         dispatch_apply(n < 8 ? n : 8,
               dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
               ^(size_t at) { (void)at; image_texture_set_worker(shared); });
         return;
      }
#endif
      dispatch_apply(n,
            dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
            ^(size_t at) { fn((unsigned)at, ud); });
      return;
   }
#elif defined(HAVE_THREADS)
   {
      unsigned workers = cpu_features_get_core_amount();
      if (workers > 8)
         workers = 8;
      if (workers > 1 && n > 1)
      {
         /* This thread works alongside the others; a worker that
          * could not be made costs nothing but its share */
         image_texture_set_t set;
         sthread_t *thread[8];
         unsigned t, spawned = workers - 1;
         set.fn          = fn;
         set.thread_done = thread_done;
         set.ud          = ud;
         set.n           = n;
         retro_atomic_int_init(&set.next, 0);
         if (spawned > n - 1)
            spawned = n - 1;
#ifdef IMAGE_SET_WIN_POOL
         /* Only decoders and callbacks that explicitly allow shared
          * workers may run here. Join before releasing the stack set. */
         if (fn == image_texture_load_one || pooled)
         {
            PTP_WORK work = CreateThreadpoolWork(image_texture_set_work, &set, NULL);
            if (work)
            {
               for (t = 0; t < spawned; t++)
                  SubmitThreadpoolWork(work);
               if (on_caller)
                  on_caller(arg);
               image_texture_set_worker(&set);
               WaitForThreadpoolWorkCallbacks(work, TRUE);
               CloseThreadpoolWork(work);
               return;
            }
            if (pooled)
            {
               image_texture_set_worker(&set);
               return;
            }
         }
#endif
         for (t = 0; t < spawned; t++)
            thread[t] = sthread_create(image_texture_set_thread, &set);
         if (on_caller)
            on_caller(arg);
         image_texture_set_worker(&set);
         for (t = 0; t < spawned; t++)
            if (thread[t])
               sthread_join(thread[t]);
         return;
      }
   }
#endif
   if (on_caller)
      on_caller(arg);
   if (fn == image_texture_load_one && n > 1)
   {
      struct image_png_batch batch = {0};
      for (i = 0; i < n; i++)
         image_texture_load_batch_item(i, ud, &batch);
      image_png_batch_release(&batch);
   }
   else
      for (i = 0; i < n; i++)
         fn(i, ud);
}

void image_texture_set_run_ex(unsigned n,
      void (*fn)(unsigned i, void *ud), void *ud,
      void (*thread_done)(void))
{
   image_texture_set_run_internal(n, fn, ud, thread_done, NULL, NULL, false);
}

/* Small raster batches do not justify creating private threads. */
bool image_texture_set_has_pool(void)
{
#if defined(IMAGE_SET_WIN_POOL) || defined(HAVE_GCD)
   return true;
#else
   return false;
#endif
}

void image_texture_set_run_pooled(unsigned n,
      void (*fn)(unsigned i, void *ud), void *ud)
{
#if defined(IMAGE_SET_WIN_POOL) || defined(HAVE_GCD)
   image_texture_set_run_internal(n, fn, ud, NULL, NULL, NULL, true);
#else
   unsigned i;
   if (!fn)
      return;
   for (i = 0; i < n; i++)
      fn(i, ud);
#endif
}

typedef struct
{
   const char *const *paths;
   struct texture_image *imgs;
   const image_texture_request_t *req;
#ifdef HAVE_ASSET_MOUNTS
   file_archive_batch_t batch;
   bool archive_only;
#endif
} image_texture_load_set_t;

#ifdef HAVE_ASSET_MOUNTS
/* One directory snapshot per batch. A loose directory, even an empty
 * one, keeps the normal per-file lookup and override precedence. */
static bool image_set_archive_only(const char *const *paths, unsigned n)
{
   char dir[PATH_MAX_LENGTH];
   size_t prefix = 0;
   unsigned i;
   if (n < 4 || !file_archive_mounted(0))
      return false;
   for (i = 0; i < n; i++)
   {
      const char *path = paths[i];
      const char *slash;
      if (!path || !*path)
         continue;
      if (!(slash = find_last_slash(path)))
         return false;
      if (!prefix)
      {
         prefix = slash - path + 1;
         if (prefix < 2 || prefix >= sizeof(dir))
            return false;
         memcpy(dir, path, prefix);
         dir[prefix] = '\0';
         if (!filestream_archive_only_dir(dir))
            return false;
      }
      else if ((size_t)(slash - path + 1) != prefix || memcmp(path, dir, prefix))
         return false;
      if (image_texture_get_type(slash + 1) != IMAGE_TYPE_PNG)
         return false;
   }
   return prefix != 0;
}

typedef struct
{
   struct texture_image *img;
   const image_texture_request_t *req;
   struct image_png_batch *batch;
} image_set_png_t;

static void image_set_decode_png(const uint8_t *data, size_t len, void *ud)
{
   image_set_png_t *png = (image_set_png_t*)ud;
   if (!image_texture_load_buffer_sink_pooled(png->batch ? &png->batch->pool : NULL,
            NULL, NULL, png->img, IMAGE_TYPE_PNG, data, len, png->req,
            NULL, NULL, NULL, 0, NULL))
      png->img->pixels = NULL;
}
#endif

static void image_texture_load_one(unsigned i, void *ud)
{
   image_texture_load_batch_item(i, ud, NULL);
}

static void image_texture_load_batch_item(unsigned i, void *ud,
      struct image_png_batch *batch)
{
   image_texture_load_set_t *set = (image_texture_load_set_t*)ud;
   struct texture_image *img     = &set->imgs[i];
#ifdef HAVE_ASSET_MOUNTS
   if (set->archive_only && set->paths[i] && *set->paths[i])
   {
      image_set_png_t png;
      png.batch = batch;
      png.img = img;
      png.req = set->req;
      if (file_archive_batch_visit(&set->batch, set->paths[i],
               image_set_decode_png, &png))
         return;
   }
#endif
   if (     !set->paths[i] || !*set->paths[i]
         || !image_texture_load_request_sink_batch(batch, img, set->paths[i],
            set->req, NULL, NULL, NULL, 0, NULL))
      img->pixels = NULL;
}

unsigned image_texture_load_set(const char *const *paths,
      struct texture_image *imgs, unsigned n,
      const image_texture_request_t *req)
{
   return image_texture_load_set_with_work(paths, imgs, n, req, NULL, NULL);
}

unsigned image_texture_load_set_with_work(const char *const *paths,
      struct texture_image *imgs, unsigned n,
      const image_texture_request_t *req, void (*work)(void*), void *ud)
{
   unsigned i, done = 0;
   image_texture_load_set_split(paths, imgs, n, req, 0, work, ud);
   if (!paths || !imgs)
      return 0;
   for (i = 0; i < n; i++)
      if (imgs[i].pixels || imgs[i].compressed)
         done++;
   return done;
}

void image_texture_load_set_split(const char *const *paths,
      struct texture_image *imgs, unsigned n,
      const image_texture_request_t *req, unsigned head,
      void (*work)(void*), void *ud)
{
   image_texture_load_set_t set;
   if (!paths || !imgs || !n)
   {
      if (work)
         work(ud);
      return;
   }
   memset(imgs, 0, (size_t)n * sizeof(*imgs));
   set.paths = paths;
   set.imgs  = imgs;
   set.req   = req;
#ifdef HAVE_ASSET_MOUNTS
   set.archive_only = image_set_archive_only(paths, n);
   if (set.archive_only)
      file_archive_batch_begin(&set.batch);
#endif
   if (head)
   {
      if (head > n)
         head = n;
      image_texture_set_run_ex(head, image_texture_load_one, &set,
            data_transfer_pool_flush);
      set.paths += head;
      set.imgs  += head;
   }
   if (head < n)
      image_texture_set_run_internal(n - head, image_texture_load_one, &set,
            data_transfer_pool_flush, work, ud, false);
   else if (work)
      work(ud);
#ifdef HAVE_ASSET_MOUNTS
   if (set.archive_only)
      file_archive_batch_end(&set.batch);
#endif
}
