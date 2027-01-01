/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2026 - Daniel De Matteis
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

/* Regression oracle for the file-browser animated-thumbnail path.
 *
 * The unit under test is the real gfx/gfx_thumbnail.c, compiled from
 * the tree; only the frontend surface (video driver, config, menu,
 * playlist) is stubbed, and the video-driver stub is the observation
 * point: it CRCs every texture upload, so "it animates" is measured as
 * "distinct frames reached the texture", not as any internal flag.
 *
 * Two ways this path has actually broken, each invisible to every
 * other test in the tree, each asserted here:
 *
 *  1. The request must carry the file's path to the upload callback.
 *     gfx_thumbnail_request_file once malloc'd its tag and never set
 *     tag->path, so gfx_thumbnail_anim_open read uninitialised heap -
 *     an empty string or garbage - and returned without touching the
 *     file.  Undefined behaviour, not a stable failure: a recycled
 *     tag often still held the previous entry's valid path, so the
 *     bug appeared and vanished with allocation order and survived a
 *     bisect.  The lane drives anim_open with a garbage path and with
 *     the real one, and requires open-failure and animation
 *     respectively.
 *
 *  2. A windowed animation must never be marked read-pending.
 *     anim_install used !data_transfer_complete() as the pending
 *     test.  A window never completes - done stays clear for its
 *     whole life - and the pump animate() uses declines windows by
 *     design, so a windowed animation deadlocked: pending forced the
 *     pump branch, the pump was a no-op, and animate() returned
 *     before ever advancing a frame, forever.  Every path-based open
 *     (animated WEBP, APNG, WEBM/MP4 with no still stream to adopt -
 *     the whole file-browser preview) froze behind its static
 *     thumbnail.  The lane opens the animation and requires at least
 *     two distinct frame uploads within a bounded number of paced
 *     vsyncs; a pending deadlock times out at zero.
 *
 * The animation is a 188-byte 3-frame lossless WEBP embedded below,
 * written to a temp file at startup, so the test needs no fixtures.
 *
 * Build:  make                (SANITIZER=address,undefined, or thread)
 *         make sweep          (all three passes)
 * The Makefile compiles gfx_thumbnail.c with -O0 -fno-inline and
 * globalizes the static gfx_thumbnail_anim_open via objcopy so the
 * test can call it directly, upstream of the task queue.
 */

#include <features/features_cpu.h>
#include <file/file_path.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif
#include <retro_timers.h>
#include <boolean.h>
#include <queues/task_queue.h>
#include "gfx/gfx_thumbnail.h"
#include "gfx/gfx_anim_preview.h"
#include "gfx/gfx_surface.h"
#include "gfx/gfx_instrument.h"
#include "../../../tasks/tasks_internal.h"
#include <formats/image_yuv_blit.h>

static const unsigned char anim_webp[] = {
   0x52, 0x49, 0x46, 0x46, 0xb4, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50,
   0x56, 0x50, 0x38, 0x58, 0x0a, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   0x03, 0x00, 0x00, 0x03, 0x00, 0x00, 0x41, 0x4e, 0x49, 0x4d, 0x06, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x41, 0x4e, 0x4d, 0x46,
   0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00,
   0x00, 0x03, 0x00, 0x00, 0x32, 0x00, 0x00, 0x02, 0x56, 0x50, 0x38, 0x4c,
   0x0f, 0x00, 0x00, 0x00, 0x2f, 0x03, 0xc0, 0x00, 0x00, 0x07, 0x10, 0xfd,
   0x8f, 0xfe, 0x07, 0x22, 0xa2, 0xff, 0x01, 0x00, 0x41, 0x4e, 0x4d, 0x46,
   0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00,
   0x00, 0x03, 0x00, 0x00, 0x32, 0x00, 0x00, 0x00, 0x56, 0x50, 0x38, 0x4c,
   0x0f, 0x00, 0x00, 0x00, 0x2f, 0x03, 0xc0, 0x00, 0x00, 0x07, 0x10, 0xd1,
   0xff, 0xfe, 0x07, 0x22, 0xa2, 0xff, 0x01, 0x00, 0x41, 0x4e, 0x4d, 0x46,
   0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00,
   0x00, 0x03, 0x00, 0x00, 0x32, 0x00, 0x00, 0x00, 0x56, 0x50, 0x38, 0x4c,
   0x0f, 0x00, 0x00, 0x00, 0x2f, 0x03, 0xc0, 0x00, 0x00, 0x07, 0xd0, 0xff,
   0x88, 0xfe, 0x07, 0x22, 0xa2, 0xff, 0x01, 0x00
};

int      gt_uploads;
unsigned gt_last_crc;
extern int gt_async_mode, gt_async_posted, gt_async_pending;
extern int gt_can_update, gt_updates, gt_drop_updates, gt_drop_retried;
extern int gt_lend_mode, gt_lends, gt_lend_violations, gt_lent_uploads,
       gt_lend_stale;
extern void gt_lend_reset(void);
extern int  gt_lend_owned, gt_update_fail, gt_lend_freed, gt_lend_refuse;
void gt_async_flush(void);
int gt_surface_outcome_test(void);
int gt_thumbnail_lookup_test(void);
int gt_thumbnail_turn_test(void);

/* Whether the thumbnail's animation surface has a frame on its way to
 * the video thread. */
static int anim_inflight(const gfx_thumbnail_t *th)
{
   const gfx_surface_t *s = (const gfx_surface_t*)th->anim_surface;
   return s ? s->inflight : 0;
}

void gfx_thumbnail_anim_open(gfx_thumbnail_t *t, const char *path);

static void reset_thumb(gfx_thumbnail_t *t)
{
   memset(t, 0, sizeof(*t));
   /* what gfx_thumbnail_handle_upload leaves behind just before it
    * reaches the animation block: a still shown, its texture the
    * surface's */
   t->status  = GFX_THUMBNAIL_STATUS_AVAILABLE;
   t->dims    = VIDEO_SCALE_PACK(4, 4);
}

/* Lane 14: the still load's callback, captured by the task stub */
extern retro_task_callback_t gt_still_cb;
extern void *gt_still_ud;
extern const char *gt_still_path;
extern int   gt_still_capture;
extern unsigned gt_still_flags;

/* A decoded still as the load task would hand it over: 4x4, @seed
 * telling one from another for the upload counter. */
static struct texture_image *gt_still_image(uint32_t seed, int fp16)
{
   struct texture_image *img = (struct texture_image*)
         calloc(1, sizeof(*img));
   unsigned w;
   if (!img)
      return NULL;
   img->width  = 4;
   img->height = 4;
   img->fp16   = fp16 ? true : false;
   if (!(img->pixels = (uint32_t*)malloc(16 * sizeof(uint32_t)
         * (fp16 ? 2 : 1))))
   {
      free(img);
      return NULL;
   }
   for (w = 0; w < 16 * (fp16 ? 2u : 1u); w++)
      img->pixels[w] = seed + w * 2654435761u;
   return img;
}

/* The callback run as the load task runs it. A request may ask to be
 * lent the image, and then what the callback left of it is the task's
 * to free; otherwise the callback owns it. */
static void gt_still_deliver(struct texture_image *img)
{
   bool lent = (gt_still_flags & TASK_IMAGE_LOAD_BORROW_IMAGES) != 0;
   gt_still_cb(NULL, img, gt_still_ud, NULL);
   if (!lent)
      return;
   image_texture_free(img);
   free(img);
}

/* The still path end to end on the real gfx_thumbnail.c: a request
 * whose task is stubbed, its callback run with an image here. */
static int gt_still_request(const char *path, gfx_thumbnail_t *th,
      uint32_t seed, int fp16)
{
   struct texture_image *img;
   gt_still_cb = NULL;
   gfx_thumbnail_request_file(path, th, 0);
   if (     !gt_still_cb
         || (int)th->status != GFX_THUMBNAIL_STATUS_PENDING)
      return 0;
   if (!(img = gt_still_image(seed, fp16)))
      return 0;
   gt_still_deliver(img);
   return 1;
}

/* Lane 13: a release that frees its surface, as gfx_display's texture
 * loads do; after it the completion may not touch the surface. */
static int gt_free_next, gt_freed_in_release;
static void gt_release_frees(void *user, gfx_surface_t *s, unsigned slot)
{
   (void)user;
   (void)slot;
   if (!gt_free_next)
      return;
   gt_free_next = 0;
   gt_freed_in_release++;
   gfx_surface_free(s);
}

/* Lane 17: a live source's frames. */
static int live_ends;
static void live_end(void *user) { (*(int*)user)++; }

static int test_live(void)
{
   enum { W = 8, H = 6 };
   static uint8_t y[W * H], uv[W * (H / 2)];
   static uint32_t px[(W + 3) * H];
   const uint8_t *planes[3];
   size_t strides[3];
   gfx_thumbnail_t a, b, c;
   gfx_surface_t *s;
   int ok = 1;

   memset(y, 81, sizeof(y));
   memset(uv, 0, sizeof(uv));
   {
      unsigned i;
      for (i = 0; i < sizeof(uv); i += 2)
      {
         uv[i]     = 90;
         uv[i + 1] = 240;
      }
   }
   planes[0]  = y;  strides[0] = W;
   planes[1]  = uv; strides[1] = W;
   planes[2]  = uv + 1; strides[2] = W;
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   memset(&c, 0, sizeof(c));
   live_ends    = 0;
   gt_async_mode = 0;

#define LIVE_CHECK(cond, what) do { if (!(cond)) { \
      printf("[FAIL] live: %s\n", what); ok = 0; } } while (0)

   gfx_thumbnail_live_begin(&a, live_end, &live_ends);
   LIVE_CHECK(a.status == GFX_THUMBNAIL_STATUS_PENDING, "begin leaves it pending");
   LIVE_CHECK(!gfx_thumbnail_live_planes(&b, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H), 0, 0), "a thumbnail not live took a frame");
   LIVE_CHECK(!gfx_thumbnail_live_planes(&a, planes, strides, 3,
            VIDEO_SCALE_PACK(W, H), 0, 0), "a chroma step of 3 was taken");

   gt_uploads = 0;
   gt_updates = 0;
   LIVE_CHECK(gfx_thumbnail_live_planes(&a, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H), 0, 0), "planes refused");
   LIVE_CHECK(a.status == GFX_THUMBNAIL_STATUS_AVAILABLE && a.texture
         && a.dims == VIDEO_SCALE_PACK(W, H), "first frame not shown");
   LIVE_CHECK(gt_uploads + gt_updates == 1, "first frame not uploaded once");
   s = (gfx_surface_t*)a.anim_surface;
   LIVE_CHECK(s && s->pixfmt == IMAGE_PIXFMT_NV12, "no NV12 surface");
   LIVE_CHECK(gfx_thumbnail_live_planes(&a, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H), 0, 0) && a.anim_surface == s
         && gt_uploads + gt_updates == 2,
         "second frame did not reuse the surface");

   /* A new size replaces the surface. */
   LIVE_CHECK(gfx_thumbnail_live_planes(&a, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H - 2), IMAGE_YUV_FLAG_FULL_RANGE, 0)
         && a.dims == VIDEO_SCALE_PACK(W, H - 2)
         && a.status == GFX_THUMBNAIL_STATUS_AVAILABLE,
         "resized frame not shown");

   /* 0RGB words, rows padded: copied into the slot. */
   memset(px, 0x7f, sizeof(px));
   LIVE_CHECK(gfx_thumbnail_live_pixels(&a, px, VIDEO_SCALE_PACK(W, H),
            (W + 3) * 4) && a.status == GFX_THUMBNAIL_STATUS_AVAILABLE
         && ((gfx_surface_t*)a.anim_surface)->pixfmt == IMAGE_PIXFMT_8888,
         "padded pixels not shown");
   LIVE_CHECK(!gfx_thumbnail_live_pixels(&a, px, VIDEO_SCALE_PACK(W, H),
            W * 4 - 4), "a pitch under a row was taken");
   LIVE_CHECK(gfx_thumbnail_live_pixels(&a, px, VIDEO_SCALE_PACK(W, H),
            W * 4), "packed pixels refused");
   s = (gfx_surface_t*)a.anim_surface;
   LIVE_CHECK(s && ((const uint32_t*)s->slots[0])[0] == 0xFF7F7F7Fu,
         "XRGB not uploaded opaque");

   /* A turned frame goes up as it came; the thumbnail is the turned
    * picture's size and draws its texture turned. */
   LIVE_CHECK(gfx_thumbnail_live_planes(&a, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H - 2), 0, 90)
         && a.status == GFX_THUMBNAIL_STATUS_AVAILABLE
         && a.dims == VIDEO_SCALE_PACK(H - 2, W)
         && GFX_THUMB_TURNS(a.flags) == 1
         && ((gfx_surface_t*)a.anim_surface)->dims
            == VIDEO_SCALE_PACK(W, H - 2),
         "a quarter-turned frame not shown turned");
   LIVE_CHECK(gfx_thumbnail_live_planes(&a, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H - 2), 0, 180)
         && a.dims == VIDEO_SCALE_PACK(W, H - 2)
         && GFX_THUMB_TURNS(a.flags) == 2,
         "a half-turned frame not shown turned");
   LIVE_CHECK(gfx_thumbnail_live_planes(&a, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H - 2), 0, 45)
         && a.dims == VIDEO_SCALE_PACK(W, H - 2)
         && !GFX_THUMB_TURNS(a.flags),
         "a turn not a quarter one was kept");

   /* Another thumbnail going live ends the first. */
   gt_async_mode = 1;
   gfx_thumbnail_live_begin(&c, live_end, &live_ends);
   LIVE_CHECK(live_ends == 1 && a.status == GFX_THUMBNAIL_STATUS_UNKNOWN
         && !a.anim_surface, "the first thumbnail did not end");
   LIVE_CHECK(!gfx_thumbnail_live_planes(&a, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H), 0, 0), "an ended thumbnail took a frame");

   /* Under the thread wrapper: shown when the video thread takes it,
    * and one frame in flight at a time. */
   LIVE_CHECK(gfx_thumbnail_live_planes(&c, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H), 0, 0), "queued frame refused");
   LIVE_CHECK(c.status == GFX_THUMBNAIL_STATUS_PENDING,
         "queued frame shown before the video thread took it");
   LIVE_CHECK(!gfx_thumbnail_live_planes(&c, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H), 0, 0), "a second frame in flight was taken");
   gt_async_flush();
   LIVE_CHECK(c.status == GFX_THUMBNAIL_STATUS_AVAILABLE && c.texture,
         "taken frame not shown");
   /* A turned frame on its way: the turn is shown with it */
   LIVE_CHECK(gfx_thumbnail_live_planes(&c, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H), 0, 270)
         && !GFX_THUMB_TURNS(c.flags) && c.dims == VIDEO_SCALE_PACK(W, H),
         "a queued frame's turn shown before the frame");
   gt_async_flush();
   LIVE_CHECK(GFX_THUMB_TURNS(c.flags) == 3
         && c.dims == VIDEO_SCALE_PACK(H, W),
         "a queued frame's turn not shown with it");
   LIVE_CHECK(gfx_thumbnail_live_planes(&c, planes, strides, 2,
            VIDEO_SCALE_PACK(W, H), 0, 0), "next frame refused");
   /* Reset with a frame in flight: the end runs once, the flush
    * reaches no thumbnail. */
   gfx_thumbnail_reset(&c);
   LIVE_CHECK(live_ends == 2, "reset did not end the source once");
   gt_async_flush();
   LIVE_CHECK(c.status == GFX_THUMBNAIL_STATUS_UNKNOWN && !c.texture,
         "a frame landed on a reset thumbnail");
   gfx_thumbnail_reset(&c);
   LIVE_CHECK(live_ends == 2, "a second reset ended the source again");
   gt_async_mode = 0;
#undef LIVE_CHECK
   if (ok)
      printf("[ok]   live: frames shown in place, resized, as pixels, "
             "turned, queued one at a time with their turn, and the "
             "source ended once by the reset or the next live thumbnail\n");
   return ok;
}

static bool test_spread_present(void *owner, struct texture_image *image,
      unsigned page, bool spread)
{
   if (!spread || !image || !image->pixels)
      return false;
   *(unsigned*)owner = page;
   return true;
}

static int test_spread_paths(void)
{
   struct gfx_spread_reader *reader;
   struct texture_image view = {0};
   char path[128];
   unsigned i, page = 0;
   uint32_t first_pixel = 0;
   int bad = 0;
   path_mkdir("lookup-fixture/spread");
   for (i = 9; i; i--)
   {
      FILE *file;
      snprintf(path, sizeof(path), "lookup-fixture/spread/page%u%s.webp",
            i, i == 9 ? "-long-final-page" : "");
      if (!(file = fopen(path, "wb")))
         return 1;
      if (fwrite(anim_webp, 1, sizeof(anim_webp), file) != sizeof(anim_webp))
         bad = 1;
      fclose(file);
      /* Exercise the inline paths and the first directory that uses
       * shared decode slots, with the longest name sorted last. */
      if (i >= 7)
      {
         reader = gfx_spread_open(NULL, 0, path, false);
         if (!reader || !gfx_spread_move(reader, 0, &view, &page) || page
               || view.width != (i == 9 ? 4u : 12u))
            bad = 1;
         if (i == 7 && (!gfx_spread_move(reader, 1, &view, &page) || page != 2
                  || !gfx_spread_move(reader, -1, &view, &page) || page))
            bad = 1;
         gfx_spread_close(reader);
      }
   }
   reader = gfx_spread_open(NULL, 0, "lookup-fixture/spread/page2.webp", false);
   if (!reader || !gfx_spread_move(reader, 0, &view, &page) || page != 1
         || gfx_spread_view(reader)->pixels != view.pixels
         || view.width != 12 || view.height != 4 || !view.pixels[0]
         || view.pixels[4] || view.pixels[7] || view.pixels[0] != view.pixels[8]
         || !gfx_spread_animate(reader, 1000000)
         || !gfx_spread_move(reader, 0, &view, &page)
         || view.pixels[0] != view.pixels[8] || view.pixels[5]
         || !gfx_spread_move(reader, 1, &view, &page) || page != 3
         || view.pixels[0] || view.pixels[24] || !view.pixels[36]
         || !gfx_spread_animate(reader, 2000000)
         || gfx_spread_view(reader)->pixels[0] || gfx_spread_view(reader)->pixels[32]
         || !gfx_spread_move(reader, 2, &view, &page) || page != 7
         || view.pixels[0] || !view.pixels[36]
         || !gfx_spread_move(reader, -1, &view, &page) || page != 5
         || !gfx_spread_move(reader, GFX_SPREAD_HOME, &view, &page) || page != 0
         || !gfx_spread_move(reader, 4, &view, &page) || page != 8)
      bad = 1;
   gfx_spread_close(reader);
   reader = gfx_spread_open(NULL, 0, "lookup-fixture/spread/missing.webp", false);
   if (reader)
      bad = 1;
   gfx_spread_close(reader);
   {
      struct gfx_spread_job *job = NULL;
      unsigned shown = ~0u;
      reader = NULL;
      task_queue_init(false, NULL);
      strcpy(path, "lookup-fixture/spread/page1.webp");
      if (!gfx_spread_request(&job, &reader, &shown, test_spread_present,
               path, true, false, 0))
         bad = 1;
      path[0] = 'x';
      if (!task_queue_wait_timeout(NULL, NULL, 5000000) || job || !reader || shown)
         bad = 1;
      if (!gfx_spread_request(&job, &reader, &shown, test_spread_present,
               NULL, true, false, 2) || !job || reader)
         bad = 1;
      if (!task_queue_wait_timeout(NULL, NULL, 5000000) || job || !reader || shown != 4)
         bad = 1;
      if (!gfx_spread_request(&job, &reader, &shown, test_spread_present,
               NULL, true, false, 1.5f) || !job)
         bad = 1;
      gfx_spread_cancel(&job);
      if (!task_queue_wait_timeout(NULL, NULL, 5000000) || job || reader || shown != 4)
         bad = 1;
      gfx_spread_close(reader);
      task_queue_deinit();
   }
   /* Transition from the first pair to a two-row viewport. The last
    * two scanlines come from the separator above the second pair. */
   reader = gfx_spread_open(NULL, 0, "lookup-fixture/spread/page1.webp", true);
   if (!reader || !gfx_spread_move(reader, 0, &view, &page)
         || view.width != 12 || view.height != 4
         || !view.supports_rgba || !view.pixels[36]
         || !gfx_spread_move(reader, 0.5f, &view, &page)
         || gfx_spread_view(reader)->pixels != view.pixels
         || !view.pixels[0] || view.pixels[24] || view.pixels[36])
      bad = 1;
   else
      first_pixel = view.pixels[0];
   if (bad || !gfx_spread_animate(reader, 1000000)
         || !gfx_spread_move(reader, 0, &view, &page)
         || !gfx_spread_animate(reader, 2000000)
         || !gfx_spread_move(reader, 0, &view, &page)
         || view.pixels[0] == first_pixel || view.pixels[24] || view.pixels[36]
         || !gfx_spread_move(reader, 0.25f, &view, &page)
         || !view.pixels[0] || view.pixels[12]
         || !gfx_spread_move(reader, GFX_SPREAD_HOME, &view, &page)
         || !view.pixels[36])
      bad = 1;
   gfx_spread_close(reader);
   /* A failed replacement in slot zero must leave the current pair intact. */
   reader = gfx_spread_open(NULL, 0, "lookup-fixture/spread/page1.webp", false);
   if (!reader || !gfx_spread_move(reader, 0, &view, &page)
         || remove("lookup-fixture/spread/page5.webp")
         || gfx_spread_move(reader, 2, &view, &page)
         || !gfx_spread_move(reader, 0, &view, &page) || page != 0
         || !view.pixels[0] || view.pixels[0] != view.pixels[8])
      bad = 1;
   gfx_spread_close(reader);
   for (i = 1; i <= 9; i++)
   {
      snprintf(path, sizeof(path), "lookup-fixture/spread/page%u%s.webp",
            i, i == 9 ? "-long-final-page" : "");
      remove(path);
   }
   printf("[%s] spread paths, odd start, Home and last page\n", bad ? "FAIL" : "ok");
   return bad;
}

static int test_document_poster(void)
{
   gfx_thumbnail_t th;
   unsigned pass;
   int bad = 0;
   gt_async_mode = 1;
   task_queue_init(false, NULL);
   for (pass = 0; pass < 3; pass++)
   {
      char path[] = "poster.pdf";
      uint64_t bytes = 0;
      reset_thumb(&th);
      if (pass == 2)
         path[0] = 'x';
      gfx_thumbnail_request_poster(path, &th, 192, NULL, &bytes);
      /* The caller can reuse its path and tile before the worker runs. */
      path[0] = 'y';
      if (pass == 1)
         gfx_thumbnail_reset(&th);
      if (!task_queue_wait_timeout(NULL, NULL, 5000000))
         bad = 1;
      /* Finish the renderer's read after the task and its tag retire. */
      if (!pass && !gt_async_pending)
         bad = 1;
      gt_async_flush();
      if (!pass && (!th.texture || bytes != 1234))
         bad = 1;
      if (pass && (th.texture || bytes))
         bad = 1;
      gfx_thumbnail_reset(&th);
   }
   task_queue_deinit();
   gt_async_mode = 0;
   printf("[%s] document poster path, reset and failed open\n", bad ? "FAIL" : "ok");
   return bad;
}

static int test_folder_poster(void)
{
   const char *folder = "lookup-fixture/poster";
   const char *cover = "lookup-fixture/poster/cover.webp";
   const char *other = "lookup-fixture/poster/other.txt";
   gfx_thumbnail_t th;
   FILE *file;
   int bad = 0;
   unsigned pass;
   path_mkdir(folder);
   if (!(file = fopen(other, "wb")))
      return 1;
   fclose(file);
   if (!(file = fopen(cover, "wb")))
      return 1;
   fclose(file);
   task_queue_init(true, NULL);
   gt_still_capture = 1;
   for (pass = 0; pass < 3; pass++)
   {
      reset_thumb(&th);
      gt_still_cb = NULL;
      gfx_thumbnail_request_poster(folder, &th, 192, NULL, NULL);
      if (pass == 1)
         gfx_thumbnail_reset(&th);
      if (!task_queue_wait_timeout(NULL, NULL, 5000000))
         bad = 1;
      /* The scanner is retired. The queued image still owns its path
       * through the tag, while the tile identifies the folder. */
      if (pass != 1 && (!gt_still_cb || !gt_still_path
               || !(gt_still_flags & TASK_IMAGE_LOAD_BORROW_IMAGES)
               || !(gt_still_flags & TASK_IMAGE_LOAD_BORROW_PATHS)
               || strcmp(path_basename(gt_still_path), "cover.webp")
               || !gfx_thumbnail_has_file(&th, folder)))
         bad = 1;
      if (pass == 1 && gt_still_cb)
         bad = 1;
      if (gt_still_cb)
      {
         struct texture_image *img = gt_still_image(0x7142u, 0);
         if (pass == 2)
            gfx_thumbnail_reset(&th);
         if (!img)
            bad = 1;
         gt_still_deliver(img);
         if ((!pass && !th.texture) || (pass == 2 && th.texture))
            bad = 1;
      }
      gfx_thumbnail_reset(&th);
   }
   gt_still_capture = 0;
   task_queue_deinit();
   remove(cover);
   remove(other);
   printf("[%s] folder cover lifetime and stale slot\n", bad ? "FAIL" : "ok");
   return bad;
}

static int test_poster_return(const char *path)
{
   gfx_thumbnail_t th;
   struct texture_image *img;
   void *poster;
   unsigned pass, i;
   int64_t duration = 0;
   int bad = 0;
   reset_thumb(&th);
   gt_async_mode = 0;
   gt_still_capture = 1;
   gt_still_cb = NULL;
   gfx_thumbnail_request_poster(path, &th, 192, &duration, NULL);
   gt_still_capture = 0;
   if (!gt_still_cb || !(gt_still_flags & TASK_IMAGE_LOAD_BORROW_IMAGES)
         || !(img = gt_still_image(0x7142u, 0)))
      return 1;
   gt_still_deliver(img);
   poster = th.anim_surface;
   if (!poster || !th.texture)
   {
      printf("[FAIL] poster unavailable before selection\n");
      gfx_thumbnail_reset(&th);
      return 1;
   }
   ((gfx_surface_t*)poster)->handle = th.texture = 17;
   gt_async_mode = 1;
   /* Leave before delivery, after delivery, and during a later upload. */
   for (pass = 0; pass < 3; pass++)
   {
      gfx_thumbnail_play_poster(&th, path, false);
      for (i = 0; i < 120 && !gt_async_pending; i++)
      {
         gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
         retro_sleep(5);
      }
      if (!gt_async_pending || th.texture != 17)
         bad = 1;
      if (pass)
      {
         gt_async_flush();
         if (th.texture != 2)
            bad = 1;
      }
      if (pass == 2)
      {
         for (i = 0; i < 120 && !gt_async_pending; i++)
         {
            gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
            retro_sleep(5);
         }
         if (!gt_async_pending)
            bad = 1;
      }
      if (!gfx_thumbnail_stop_poster(&th) || th.texture != 17 ||
          th.anim_surface != poster || th.status != GFX_THUMBNAIL_STATUS_AVAILABLE ||
          th.dims != VIDEO_SCALE_PACK(4,4) || th.anim_player ||
          !gfx_thumbnail_has_file(&th, path))
         bad = 1;
      gt_async_flush();
      if (th.texture != 17 || th.anim_surface != poster)
         bad = 1;
      if (bad)
      {
         printf("[FAIL] poster return on pass %u\n", pass);
         break;
      }
   }
   gfx_thumbnail_reset(&th);
   gt_async_mode = 0;
   if (!bad)
      printf("[ok]   same poster restored on three preview exits\n");
   return bad;
}

static int test_canvas_close(const char *path)
{
   gfx_thumbnail_t th;
   gfx_surface_player_t *player;
   gfx_surface_player_cbs_t cb;
   gfx_surface_t *surface;
   unsigned i;
   gfx_thumbnail_t viewer;
   int bad = 0, freed;
   reset_thumb(&th);
   gt_async_mode = 0;
   gfx_thumbnail_anim_open(&th, path);
   player = (gfx_surface_player_t*)th.anim_player;
   if (!player) return 1;
   cb = player->cb;
   gfx_surface_player_free(player);
   th.anim_player = gfx_surface_player_new(th.anim, (enum image_type_enum)th.anim_type,
         0, &th.anim_surface, &cb, VIDEO_PLAYER_INLINE | GFX_SURFACE_PLAYER_HOLD_CANVAS);
   if (!th.anim_player) { gfx_thumbnail_reset(&th); return 1; }
   th.anim_surface = gfx_surface_new_still(TEXTURE_FILTER_LINEAR);
   if (!th.anim_surface) { gfx_thumbnail_reset(&th); return 1; }
   ((gfx_surface_t*)th.anim_surface)->handle = th.texture = 17;
   gt_async_mode = 1;
   for (i = 0; i < 100 && !gt_async_pending; i++)
      gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
   surface = (gfx_surface_t*)th.anim_surface;
   if (!gt_async_pending || !surface || surface->img.pixels == surface->slots[0])
   {
      printf("[FAIL] canvas close: no borrowed decoder upload\n");
      bad = 1;
   }
   gfx_thumbnail_init_blank(&viewer);
   player = (gfx_surface_player_t*)th.anim_player;
   if (gfx_thumbnail_take_preview(&viewer, &th, "other.gif")
         || !gfx_thumbnail_take_preview(&viewer, &th, path)
         || viewer.texture != 17 || th.anim_player || th.anim_surface
         || viewer.anim_player != player
         || player->cb.user != &viewer || player->surface != &viewer.anim_surface
         || !surface || surface->user != &viewer)
   {
      printf("[FAIL] live preview handoff during upload\n");
      bad = 1;
   }
   gfx_thumbnail_reset(&viewer);
   gfx_thumbnail_reset(&th);
   if (surface && surface->dying)
   {
      printf("[FAIL] canvas close: retired the surface before releasing its canvas\n");
      bad = 1;
   }
   freed = gfx_instrument_get(GFX_INSTR_SURFACE_FREE);
   gt_async_flush();
   gfx_thumbnail_anim_worker_deinit();
   if (gfx_instrument_get(GFX_INSTR_SURFACE_FREE) <= freed)
   {
      printf("[FAIL] canvas close: canvas owner did not retire after release\n");
      bad = 1;
   }
   if (gt_async_pending)
   {
      printf("[FAIL] canvas close: queued upload outlived retirement\n");
      bad = 1;
   }
   gt_async_mode = 0;
   if (!bad) printf("[ok]   borrowed canvas survives viewer close until upload completion\n");
   return bad;
}

void gfx_thumbnail_init_fade(gfx_thumbnail_state_t *state, gfx_thumbnail_t *thumbnail);

static gfx_animation_ctx_entry_t fade_entry;
static unsigned fade_pushes, fade_kills;
static bool refuse_fade;

bool gfx_animation_push(gfx_animation_ctx_entry_t *entry)
{
   fade_entry = *entry;
   fade_pushes++;
   return !refuse_fade;
}

bool gfx_animation_kill_by_tag(uintptr_t *tag)
{
   (void)tag;
   fade_kills++;
   return true;
}

static int test_fade_lifecycle(void)
{
   gfx_thumbnail_state_t state = {0};
   gfx_thumbnail_t th;
   int bad;
   state.fade_duration = 50;
   state.fade_missing = true;
   reset_thumb(&th);
   gfx_thumbnail_set_missing(&th);
   gfx_thumbnail_init_fade(&state, &th);
   gfx_thumbnail_init_fade(&state, &th);
   bad = fade_pushes != 1 || !(th.flags & GFX_THUMB_FLAG_FADE_ACTIVE);
   if (fade_entry.cb)
      fade_entry.cb(fade_entry.userdata);
   bad |= (th.flags & GFX_THUMB_FLAG_FADE_ACTIVE) != 0;
   gfx_thumbnail_reset(&th);
   bad |= fade_kills != 0;

   gfx_thumbnail_set_missing(&th);
   refuse_fade = true;
   gfx_thumbnail_init_fade(&state, &th);
   refuse_fade = false;
   bad |= th.alpha != 1.0f || (th.flags & GFX_THUMB_FLAG_FADE_ACTIVE);
   gfx_thumbnail_init_fade(&state, &th);
   gfx_thumbnail_reset(&th);
   bad |= fade_kills != 1;
   printf("[%s] thumbnail fade completion, refusal and cancellation\n", bad ? "FAIL" : "ok");
   return bad;
}

int main(void)
{
   gfx_thumbnail_t th;
   char path[256];
   int i, bad = 0;

   bad |= test_fade_lifecycle();

   /* materialise the embedded animation */
   snprintf(path, sizeof(path), "/tmp/gfx_thumb_anim_%d.webp",
         (int)getpid());
   {
      FILE *f = fopen(path, "wb");
      if (!f) return 0;             /* cannot test here; do not fail */
      fwrite(anim_webp, 1, sizeof(anim_webp), f);
      fclose(f);
   }

   /* 1. a garbage path must not install an animation - this is what
    *    request_file used to pass, when the heap was unkind */
   reset_thumb(&th);
   {
      char garbage[64];
      for (i = 0; i < 63; i++)
         garbage[i] = (char)(0x41 + (i * 7) % 26);
      garbage[63] = 0;
      gfx_thumbnail_anim_open(&th, garbage);
   }
   if (th.anim || (th.flags & GFX_THUMB_FLAG_ANIM_ACTIVE))
   {
      printf("[FAIL] a nonexistent path installed an animation\n");
      bad = 1;
   }
   else
      printf("[ok]   garbage path: no stream installed\n");
   gfx_thumbnail_reset(&th);

   /* 2. the real path must install AND ADVANCE.  Bounded paced
    *    vsyncs: the read-pending deadlock scores zero uploads here
    *    and fails on the timeout, it does not hang the suite. */
   reset_thumb(&th);
   gt_uploads = 0;
   gt_last_crc = 0;
   gfx_thumbnail_anim_open(&th, path);
   if (!th.anim)
   {
      printf("[FAIL] the animation never installed (anim=NULL)\n");
      bad = 1;
   }
   else
   {
      if (th.anim_read_pending && th.anim_windowed)
      {
         /* the exact deadlock, named before the timeout proves it */
         printf("[FAIL] a windowed animation is marked read-pending: "
                "animate() will never advance it\n");
         bad = 1;
      }
      /* The install must reflect the real mapping: a reservation build
       * is windowed here (WebP is small, but the open reserves). */
      if (!th.anim_windowed)
      {
         printf("[FAIL] a reserved open produced a non-windowed thumbnail\n");
         bad = 1;
      }
      for (i = 0; i < 240 && gt_uploads < 3; i++)
      {
         gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
         retro_sleep(17);
      }
      if (gt_uploads >= 2)
         printf("[ok]   real path: %d distinct frames uploaded in %d "
                "paced vsyncs\n", gt_uploads, i);
      else
      {
         printf("[FAIL] animation installed but never advanced "
                "(%d uploads in %d vsyncs)\n", gt_uploads, i);
         bad = 1;
      }
   }
   gfx_thumbnail_reset(&th);

   /* 3. threaded video: frames leave through the asynchronous upload
    *    and the decoder's buffer is copied, one frame in flight at a
    *    time. Nothing reaches the driver until delivery; a frame that
    *    is decoded while one is travelling is skipped, not queued; and
    *    a reset while one is in flight discards it on delivery. */
   reset_thumb(&th);
   /* A movie tile already has a visible poster when selected. */
   th.anim_surface = gfx_surface_new_still(TEXTURE_FILTER_LINEAR);
   if (!th.anim_surface)
      return 1;
   ((gfx_surface_t*)th.anim_surface)->handle = th.texture = 17;
   gt_uploads = 0;
   gt_last_crc = 0;
   gt_async_mode = 1;
   gt_async_posted = gt_async_pending = 0;
   gfx_thumbnail_anim_open(&th, path);
   if (!th.anim)
   {
      printf("[FAIL] async: the animation never installed\n");
      bad = 1;
   }
   else
   {
      int posted_before_flush;
      for (i = 0; i < 120 && gt_async_posted < 1; i++)
      {
         gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
         retro_sleep(17);
      }
      /* keep animating without delivering: nothing more may be posted */
      for (i = 0; i < 20; i++)
      {
         gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
         retro_sleep(17);
      }
      posted_before_flush = gt_async_posted;
      if (posted_before_flush != 1 || gt_uploads != 0 || !anim_inflight(&th))
      {
         printf("[FAIL] async: %d posted, %d uploaded, inflight=%d before "
                "delivery (want 1, 0, 1)\n", posted_before_flush,
                gt_uploads, anim_inflight(&th));
         bad = 1;
      }
      if (th.texture != 17 || th.status != GFX_THUMBNAIL_STATUS_AVAILABLE)
      {
         printf("[FAIL] async: lost poster before first frame delivery\n");
         bad = 1;
      }
      gt_async_flush();
      if (gt_uploads != 1 || anim_inflight(&th) || th.texture != 2)
      {
         printf("[FAIL] async: after delivery %d uploaded, inflight=%d, "
                "texture=%lu\n", gt_uploads, anim_inflight(&th),
                (unsigned long)th.texture);
         bad = 1;
      }
      /* the next frame may travel now */
      for (i = 0; i < 120 && gt_async_posted < 2; i++)
      {
         gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
         retro_sleep(17);
      }
      if (gt_async_posted != 2)
      {
         printf("[FAIL] async: second frame never posted after delivery\n");
         bad = 1;
      }
      /* reset with a frame in flight: delivery must not touch it */
      gfx_thumbnail_reset(&th);
      gt_async_flush();
      if (th.texture != 0 || anim_inflight(&th) || gt_async_pending != 0)
      {
         printf("[FAIL] async: delivery after reset installed texture=%lu "
                "inflight=%d pending=%d\n", (unsigned long)th.texture,
                anim_inflight(&th), gt_async_pending);
         bad = 1;
      }
      if (!bad)
         printf("[ok]   async: one frame in flight, delivered on flush, "
                "discarded after reset\n");
   }
   gt_async_mode = 0;

   /* 4. what a played animation costs, counted where it happens
    *    rather than argued from the source (Phase 0 of the surface
    *    plan): with threaded video the steady state must allocate no
    *    slot per frame, copy no frame out of a canvas, create and
    *    destroy no texture, and post one descriptor a frame. The
    *    numbers are printed either way; the check is on the ones the
    *    plan states as budgets. */
   {
      int frames, direct, copies, loads, unloads, updates, posts;
      int news, submits;

      reset_thumb(&th);
      gt_async_mode   = 1;
      gt_async_posted = gt_async_pending = 0;
      gfx_instrument_reset();
      gfx_thumbnail_anim_open(&th, path);
      for (i = 0; i < 240 && gfx_instrument_get(GFX_INSTR_ANIM_FRAME) < 12; i++)
      {
         gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
         gt_async_flush();
         retro_sleep(17);
      }
      frames  = gfx_instrument_get(GFX_INSTR_ANIM_FRAME);
      direct  = gfx_instrument_get(GFX_INSTR_ANIM_DIRECT);
      copies  = gfx_instrument_get(GFX_INSTR_ANIM_COPY);
      loads   = gfx_instrument_get(GFX_INSTR_TEX_LOAD);
      unloads = gfx_instrument_get(GFX_INSTR_TEX_UNLOAD);
      updates = gfx_instrument_get(GFX_INSTR_TEX_UPDATE);
      posts   = gfx_instrument_get(GFX_INSTR_ASYNC_POST);
      news    = gfx_instrument_get(GFX_INSTR_SURFACE_NEW);
      submits = gfx_instrument_get(GFX_INSTR_SUBMIT_QUEUED)
              + gfx_instrument_get(GFX_INSTR_SUBMIT_DONE);

      printf("[baseline] %d frames: %d direct, %d canvas copies, "
             "%d loads, %d updates, %d unloads, %d posts, "
             "%d surfaces, %d submits\n",
             frames, direct, copies, loads, updates, unloads,
             posts, news, submits);

      if (frames < 12)
      {
         printf("[FAIL] baseline: only %d frames decoded\n", frames);
         bad = 1;
      }
      /* One surface for the animation, not one per frame. */
      if (news != 1)
      {
         printf("[FAIL] baseline: %d surfaces for one animation\n", news);
         bad = 1;
      }
      /* Complete replacement frames can be borrowed directly while delta
       * frames still compose on a canvas. Each decoded frame takes one
       * route; a mixed animation must not be charged twice per frame. */
      if (direct + copies != frames)
      {
         printf("[FAIL] baseline: %d direct and %d copied frames\n",
                direct, copies);
         bad = 1;
      }
      /* The texture is made once and updated after that; with a driver
       * that cannot update, a load and an unload a frame is the
       * fallback and the stub here is that driver. */
      if (updates && loads > 1)
      {
         printf("[FAIL] baseline: %d loads beside %d in-place updates\n",
                loads, updates);
         bad = 1;
      }
      if (!bad)
         printf("[ok]   baseline: one surface, %d posts\n",
                posts);

      gfx_thumbnail_reset(&th);
      gt_async_flush();
      gt_async_mode = 0;
   }

   /* 5. the surface's two routes to the driver. With in-place updates
    *    every frame after the first is an update of the one texture;
    *    without them (a driver with no update path) each frame is a
    *    replacement load and the previous texture is unloaded once
    *    the new one is in. Either way the frames all arrive. */
   {
      int route;
      for (route = 0; route < 2 && !bad; route++)
      {
         reset_thumb(&th);
         gt_can_update   = route == 0;
         gt_uploads      = 0;
         gt_last_crc     = 0;
         gt_updates      = 0;
         gt_async_mode   = 1;
         gt_async_posted = gt_async_pending = 0;
         gfx_thumbnail_anim_open(&th, path);
         for (i = 0; i < 240 && gt_uploads < 3; i++)
         {
            gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
            gt_async_flush();
            retro_sleep(17);
         }
         if (gt_uploads < 3 || th.texture != 2
               || (route == 0 && gt_updates < 2)
               || (route == 1 && gt_updates != 0))
         {
            printf("[FAIL] route %s: %d distinct frames, %d updates, "
                   "texture=%lu\n", route == 0 ? "update" : "reload",
                   gt_uploads, gt_updates, (unsigned long)th.texture);
            bad = 1;
         }
         else
            printf("[ok]   route %s: %d distinct frames, %d in-place "
                   "updates\n", route == 0 ? "update" : "reload",
                   gt_uploads, gt_updates);
         gfx_thumbnail_reset(&th);
         gt_async_flush();
         gt_async_mode = 0;
      }
      gt_can_update = 1;
   }

   /* 6. thumbnails closed while their jobs still wait for the worker.
    *    A waiting job cannot be pulled out from under the worker, so
    *    it is cancelled and its block kept until the worker has let it
    *    go: freed any sooner, the worker walks into freed memory. The
    *    worker must pass every one of them over and still serve the
    *    thumbnail that comes after. */
   {
      static gfx_thumbnail_t many[24];
      int r, k, opened = 0;
      for (r = 0; r < 20; r++)
      {
         for (k = 0; k < 24; k++)
         {
            reset_thumb(&many[k]);
            gfx_thumbnail_anim_open(&many[k], path);
            if (many[k].anim)
               opened++;
            gfx_thumbnail_animate(&many[k], cpu_features_get_time_usec());
         }
         for (k = 0; k < 24; k++)
            gfx_thumbnail_reset(&many[k]);
      }
      reset_thumb(&th);
      gt_uploads  = 0;
      gt_last_crc = 0;
      gfx_thumbnail_anim_open(&th, path);
      for (i = 0; i < 240 && gt_uploads < 3; i++)
      {
         gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
         retro_sleep(17);
      }
      if (opened && gt_uploads >= 2)
         printf("[ok]   %d animations closed with a job waiting; the "
                "next one still animates\n", opened);
      else
      {
         printf("[FAIL] after %d animations closed with a job waiting, "
                "the next uploaded %d frames\n", opened, gt_uploads);
         bad = 1;
      }
      gfx_thumbnail_reset(&th);
   }
   /* 7. direct video lends the job pipeline's slots the driver's
    *    upload memory: jobs decode straight into it, are handed a slot
    *    only once the GPU is done with it, and every upload from it
    *    carries a frame a job wrote there. */
   reset_thumb(&th);
   gt_async_mode = 0;
   gt_can_update = 1;
   gt_lend_mode  = 1;
   gt_lends = gt_lend_violations = gt_lent_uploads = gt_lend_stale = 0;
   gt_uploads    = 0;
   gt_last_crc   = 0;
   gfx_thumbnail_anim_open(&th, path);
   for (i = 0; i < 480 && gt_lent_uploads < 6; i++)
   {
      gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
      retro_sleep(17);
   }
   if (     th.anim && gt_lends >= 2 && gt_lent_uploads >= 6
         && !gt_lend_violations && !gt_lend_stale)
      printf("[ok]   lent slots: %d lends, %d uploads from lent memory, "
             "none written early or stale\n", gt_lends, gt_lent_uploads);
   else
   {
      printf("[FAIL] lent slots: %d lends, %d lent uploads, %d written "
             "while on the GPU, %d stale\n", gt_lends, gt_lent_uploads,
             gt_lend_violations, gt_lend_stale);
      bad = 1;
   }
   gfx_thumbnail_reset(&th);
   gt_lend_mode = 0;
   gt_lend_reset();

   /* 8. a texture owns the memory it lends, and a producer holding a
    *    slot keeps it valid: with both slots lent, slot 0 is taken as a
    *    job takes it, an in-place update is refused so the texture is
    *    replaced, and the taken memory is written after - the old
    *    texture must survive until the slot comes back, then go.
    *    Unloading it at the replacement would free memory still being
    *    written, which AddressSanitizer reports. */
   {
      gfx_surface_t *s8;
      uint32_t      *held;
      unsigned       k, n8 = 64u * 48u;
      int            freed_at_replace;
      gt_async_mode  = 0;
      gt_can_update  = 1;
      gt_lend_mode   = 1;
      gt_lend_owned  = 1;
      gt_lend_freed  = 0;
      gt_update_fail = 0;
      s8 = gfx_surface_new(VIDEO_SCALE_PACK(64, 48), 2,
            IMAGE_PIXFMT_8888, TEXTURE_FILTER_LINEAR, NULL, NULL);
      if (!s8)
      {
         printf("[FAIL] lane 8: no surface\n");
         bad = 1;
      }
      else
      {
         for (k = 0; k < 4; k++) /* load, update, then each slot lent */
         {
            unsigned slot = k & 1, w;
            for (w = 0; w < n8; w++)
               s8->slots[slot][w] = 0xff000000u | (k * 0x10101u + w);
            gfx_surface_submit(s8, slot, false);
         }
         held = gfx_surface_slot_begin(s8, 0);
         gt_update_fail = 1;
         gfx_surface_submit(s8, 1, false);
         freed_at_replace = gt_lend_freed;
         for (k = 0; k < n8; k++)
            held[k] = 0xff123456u; /* the job, still writing */
         gfx_surface_slot_end(s8, 0);
         if (     s8->lent == 0 && gt_update_fail == 0
               && freed_at_replace == 0 && gt_lend_freed >= 1
               && !s8->retired_handle)
            printf("[ok]   a texture replaced while a slot it lent was "
                   "taken kept that memory until the slot came back "
                   "(%d buffers freed then)\n", gt_lend_freed);
         else
         {
            printf("[FAIL] replacement under a taken lent slot: lent %u, "
                   "refusal %s, %d buffers freed at the replacement, %d "
                   "after, retired %s\n", (unsigned)s8->lent,
                   gt_update_fail ? "never reached" : "taken",
                   freed_at_replace, gt_lend_freed,
                   s8->retired_handle ? "still held" : "gone");
            bad = 1;
         }
         gfx_surface_free(s8);
      }
      gt_lend_mode  = 0;
      gt_lend_owned = 0;
      gt_lend_reset();
   }

   /* 9. partial lending: the driver lends one slot and refuses the
    *    other. A two-slot surface lends just the slot it was given and
    *    copies into the other; a one-slot surface, which needs both to
    *    stay double buffered, lends neither. Every frame still lands. */
   {
      unsigned nslots, k, w, n9 = 64u * 48u;
      int      ok9 = 1;
      gt_async_mode  = 0;
      gt_can_update  = 1;
      gt_lend_mode   = 1;
      gt_lend_owned  = 1;
      gt_lend_refuse = 1;
      for (nslots = 2; nslots >= 1; nslots--)
      {
         gfx_surface_t *s9 = gfx_surface_new(VIDEO_SCALE_PACK(64, 48),
               nslots, IMAGE_PIXFMT_8888, TEXTURE_FILTER_LINEAR,
               NULL, NULL);
         int up0 = gt_uploads;
         if (!s9)
         {
            ok9 = 0;
            break;
         }
         for (k = 0; k < 6; k++)
         {
            unsigned slot = k % nslots;
            for (w = 0; w < n9; w++)
               s9->slots[slot][w] = 0xff000000u
                  | ((nslots * 64u + k) * 0x01030507u + w);
            if (gfx_surface_submit(s9, slot, false)
                  != GFX_SURFACE_SUBMIT_DONE)
               ok9 = 0;
         }
         if (     gt_uploads - up0 != 6
               || s9->lent != (nslots == 2 ? 1u : 0u))
         {
            printf("[FAIL] partial lending, %u slot(s): lent %u, %d of 6 "
                   "frames uploaded\n", nslots, (unsigned)s9->lent,
                   gt_uploads - up0);
            ok9 = 0;
         }
         gfx_surface_free(s9);
      }
      if (ok9)
         printf("[ok]   a driver lending one slot of two: a two-slot "
                "surface lent that one, a one-slot surface neither; every "
                "frame landed\n");
      else
         bad = 1;
      gt_lend_refuse = -1;
      gt_lend_mode   = 0;
      gt_lend_owned  = 0;
      gt_lend_reset();
   }

   /* 10. cancellation and teardown under lending: an animation is
    *     closed over and over with its jobs queued or decoding into
    *     memory its texture lent (the GPU is never behind here, so jobs
    *     start the moment they may). Closing waits a running decode out
    *     and keeps a queued one from starting, before the surface and
    *     texture go: a job writing after them writes freed memory,
    *     which AddressSanitizer reports. */
   {
      int closes = 0, lent_closes = 0, round;
      gt_async_mode  = 0;
      gt_can_update  = 1;
      gt_lend_mode   = 1;
      gt_lend_owned  = 1;
      gt_lend_freed  = 0;
      for (round = 0; round < 60; round++)
      {
         reset_thumb(&th);
         gfx_thumbnail_anim_open(&th, path);
         for (i = 0; i < 6 + (round % 6); i++)
         {
            gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
            retro_sleep(4);
         }
         if (th.anim)
            closes++;
         if (     th.anim_surface
               && ((gfx_surface_t*)th.anim_surface)->lent)
            lent_closes++;
         gfx_thumbnail_reset(&th);
      }
      if (closes >= 50 && lent_closes >= 20 && gt_lend_freed >= 20)
         printf("[ok]   %d animations closed, %d while lending, with jobs "
                "on lent memory; %d lent buffers freed after them\n",
                closes, lent_closes, gt_lend_freed);
      else
      {
         printf("[FAIL] closing under lending: %d closes, %d while "
                "lending, %d lent buffers freed\n", closes, lent_closes,
                gt_lend_freed);
         bad = 1;
      }
      gt_lend_mode  = 0;
      gt_lend_owned = 0;
      gt_lend_reset();
   }

   /* 11. threaded video, an update the video thread's driver drops:
    *     the frame comes back to the slot's release, which sends the
    *     same frame again rather than leaving the texture behind. */
   reset_thumb(&th);
   gt_async_mode   = 1;
   gt_can_update   = 1;
   gt_async_posted = gt_async_pending = 0;
   gt_drop_retried = 0;
   gfx_thumbnail_anim_open(&th, path);
   {
      int posted, updates;
      /* the first frame loads, the second goes in place */
      for (i = 0; i < 240 && gt_async_posted < 2; i++)
      {
         gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
         if (gt_async_pending)
            gt_async_flush();
         retro_sleep(17);
      }
      for (i = 0; i < 240 && !gt_async_pending; i++)
      {
         gfx_thumbnail_animate(&th, cpu_features_get_time_usec());
         retro_sleep(17);
      }
      posted          = gt_async_posted;
      updates         = gt_updates;
      gt_drop_updates = 1;
      gt_async_flush();               /* dropped: sent again from release */
      if (     gt_async_posted != posted + 1 || !anim_inflight(&th)
            || gt_drop_updates != 0)
      {
         printf("[FAIL] threaded drop: %d posted after the drop (want %d), "
                "inflight=%d\n", gt_async_posted, posted + 1,
                anim_inflight(&th));
         bad = 1;
      }
      gt_async_flush();               /* and lands */
      if (gt_drop_retried == 1 && gt_updates == updates + 1)
         printf("[ok]   threaded drop: the dropped frame was sent again "
                "and landed\n");
      else
      {
         printf("[FAIL] threaded drop: retried %d, %d updates landed\n",
               gt_drop_retried, gt_updates - updates);
         bad = 1;
      }
   }
   gfx_thumbnail_reset(&th);
   gt_async_flush();
   gt_async_mode = 0;

   gfx_thumbnail_anim_worker_deinit();

   /* 12. the surface's direct-video outcomes, slot by slot */
   gt_lend_mode = 0;
   if (gt_surface_outcome_test())
      bad = 1;

   /* thumbnail lookup order */
   if (gt_thumbnail_lookup_test())
      bad = 1;

   /* a turned thumbnail's draw */
   if (gt_thumbnail_turn_test())
      bad = 1;

   /* 13. threaded video, a release that frees its surface - a load's
    *     completion, then a dropped update's, whose release reads
    *     dropped: the completion's last touch is the release, so
    *     AddressSanitizer sees nothing write the surface after it. */
   {
      unsigned w, n13 = 64u * 48u;
      int ok13 = 1, round;
      gt_async_mode = 1;
      gt_can_update = 1;
      gt_lend_mode  = 0;
      gt_freed_in_release = 0;
      for (round = 0; round < 2; round++)
      {
         gfx_surface_t *s13 = gfx_surface_new(VIDEO_SCALE_PACK(64, 48), 1,
               IMAGE_PIXFMT_8888, TEXTURE_FILTER_LINEAR,
               gt_release_frees, NULL);
         if (!s13)
         {
            ok13 = 0;
            break;
         }
         for (w = 0; w < n13; w++)
            s13->slots[0][w] = 0xff000000u | (w * 2654435761u >> 8);
         if (round == 1)
         {
            /* the load first, kept; then an update that drops */
            gfx_surface_submit(s13, 0, false);
            gt_async_flush();
            for (w = 0; w < n13; w++)
               s13->slots[0][w] ^= 0x00ffffffu;
            gt_drop_updates = 1;
         }
         gt_free_next = 1;
         if (gfx_surface_submit(s13, 0, false) != GFX_SURFACE_SUBMIT_QUEUED)
            ok13 = 0;
         gt_async_flush();             /* done -> release frees */
         gt_drop_updates = 0;
      }
      if (ok13 && gt_freed_in_release == 2)
         printf("[ok]   threaded completions whose release freed the "
                "surface: a load's and a dropped update's\n");
      else
      {
         printf("[FAIL] release-frees lane: %d freed in release (want 2)\n",
               gt_freed_in_release);
         bad = 1;
      }
      gt_async_mode = 0;
   }

   /* 14. the still, through the thumbnail's own surface: under
    *     threaded video it is queued and the thumbnail stays PENDING
    *     until the upload lands; a second request while the first is
    *     on its way shows the second; a reset while one is on its way
    *     installs nothing; direct video shows it at once; a half-float
    *     image the driver cannot sample is refused and freed. */
   {
      char still[256];
      int ok14 = 1;
      snprintf(still, sizeof(still), "/tmp/gfx_thumb_still_%d.bin",
            (int)getpid());
      {
         FILE *f = fopen(still, "wb");
         if (f)
         {
            fwrite("still", 1, 5, f);
            fclose(f);
         }
      }
      /* the still's submit asks whether it runs on the main thread */
      task_queue_init(false, NULL);
      gt_still_capture = 1;
      gt_async_mode    = 1;
      gt_async_posted  = gt_async_pending = 0;
      gt_uploads       = 0;
      gt_last_crc      = 0;
      memset(&th, 0, sizeof(th));

      if (!gt_still_request(still, &th, 0x1000u, 0))
         ok14 = 0;
      if (     (int)th.status != GFX_THUMBNAIL_STATUS_PENDING
            || th.texture || !anim_inflight(&th) || gt_async_posted != 1
            || th.dims != VIDEO_SCALE_PACK(4, 4))
      {
         printf("[FAIL] still: queued upload left status=%d texture=%lu "
                "inflight=%d posted=%d\n", (int)th.status,
                (unsigned long)th.texture, anim_inflight(&th),
                gt_async_posted);
         ok14 = 0;
      }
      /* a second request before the first lands */
      if (!gt_still_request(still, &th, 0x2000u, 0))
         ok14 = 0;
      gt_async_flush();
      if (     (int)th.status != GFX_THUMBNAIL_STATUS_AVAILABLE
            || th.texture != 2 || anim_inflight(&th) || gt_async_pending
            || gt_uploads != 2)
      {
         printf("[FAIL] still: after two requests status=%d texture=%lu "
                "inflight=%d pending=%d uploads=%d\n", (int)th.status,
                (unsigned long)th.texture, anim_inflight(&th),
                gt_async_pending, gt_uploads);
         ok14 = 0;
      }
      /* reset with the still on its way: delivery installs nothing */
      if (!gt_still_request(still, &th, 0x3000u, 0))
         ok14 = 0;
      gfx_thumbnail_reset(&th);
      gt_async_flush();
      if (     th.texture || th.anim_surface || gt_async_pending
            || (int)th.status != GFX_THUMBNAIL_STATUS_UNKNOWN)
      {
         printf("[FAIL] still: delivery after reset left texture=%lu "
                "surface=%p status=%d\n", (unsigned long)th.texture,
                th.anim_surface, (int)th.status);
         ok14 = 0;
      }
      /* direct video: shown from the callback */
      gt_async_mode = 0;
      if (!gt_still_request(still, &th, 0x4000u, 0))
         ok14 = 0;
      if (     (int)th.status != GFX_THUMBNAIL_STATUS_AVAILABLE
            || th.texture != 2 || gt_async_posted != 3)
      {
         printf("[FAIL] still: direct upload left status=%d texture=%lu "
                "posted=%d\n", (int)th.status, (unsigned long)th.texture,
                gt_async_posted);
         ok14 = 0;
      }
      /* half floats the driver cannot sample: no still */
      gt_async_mode = 1;
      if (!gt_still_request(still, &th, 0x5000u, 1))
         ok14 = 0;
      if (     (int)th.status != GFX_THUMBNAIL_STATUS_MISSING
            || th.texture || anim_inflight(&th) || gt_async_posted != 3)
      {
         printf("[FAIL] still: refused half floats left status=%d "
                "texture=%lu posted=%d\n", (int)th.status,
                (unsigned long)th.texture, gt_async_posted);
         ok14 = 0;
      }
      gfx_thumbnail_reset(&th);
      gt_async_flush();
      gt_async_mode    = 0;
      /* A still WebP callback must use the original header verdict.
       * Replacing the file while the task is queued makes a second open
       * observable as a spurious animation on the completed still. */
      {
         const char *path = "gt-still-header.webp";
         unsigned char head[32];
         FILE *fp = fopen(path, "wb");
         memcpy(head, anim_webp, sizeof(head));
         head[20] = 0;
         if (fp)
         {
            fwrite(head, 1, sizeof(head), fp);
            fclose(fp);
         }
         gt_still_cb = NULL;
         gfx_thumbnail_request_file(path, &th, 0);
         fp = fopen(path, "wb");
         if (fp)
         {
            fwrite(anim_webp, 1, sizeof(anim_webp), fp);
            fclose(fp);
         }
         if (gt_still_cb)
            gt_still_deliver(gt_still_image(0x6000u, 0));
         if (!gt_still_cb || th.anim || gfx_anim_preview_probe(path) != 1)
         {
            printf("[FAIL] still: WebP header verdict lost at upload\n");
            ok14 = 0;
         }
         gfx_thumbnail_reset(&th);
         remove(path);
      }
      gt_still_capture = 0;
      task_queue_deinit();
      remove(still);
      if (ok14)
         printf("[ok]   still: queued, replaced in flight, dropped by a "
                "reset, direct, and refused half floats\n");
      else
         bad = 1;
   }

   /* 15. parking: a still requested while parking is on lands with
    *     nothing uploaded and the thumbnail back at UNKNOWN; every
    *     request for the path while content is loaded uploads it from
    *     the parked image with no load pushed - the content's close
    *     reinit included - and the image goes at the first frame after
    *     the close; one parked under another upscale threshold is
    *     decoded again; a queued upload keeps the pixels it reads
    *     past the close until it completes. */
   {
      extern int gt_content_switching, gt_content_loaded;
      char still[256];
      unsigned crc;
      int ok15 = 1;
      snprintf(still, sizeof(still), "/tmp/gfx_thumb_park_%d.bin",
            (int)getpid());
      {
         FILE *f = fopen(still, "wb");
         if (f)
         {
            fwrite("still", 1, 5, f);
            fclose(f);
         }
      }
      task_queue_init(false, NULL);
      gt_still_capture     = 1;
      gt_async_mode        = 0;
      gt_uploads           = 0;
      gt_last_crc          = 0;
      gt_content_switching = 1;
      gt_content_loaded    = 1;
      memset(&th, 0, sizeof(th));

      /* parked: decoded, not uploaded */
      gfx_thumbnail_park_requests(true);
      /* Replacing a parked path must release its previous owner and
       * leave only the second image available for subsequent uploads. */
      if (!gt_still_request(still, &th, 0x5000u, 0)
            || !gt_still_request(still, &th, 0x6000u, 0))
         ok15 = 0;
      gfx_thumbnail_park_requests(false);
      if (     (int)th.status != GFX_THUMBNAIL_STATUS_UNKNOWN
            || th.texture || th.anim_surface || gt_uploads)
      {
         printf("[FAIL] park: landing left status=%d texture=%lu "
                "uploads=%d\n", (int)th.status,
                (unsigned long)th.texture, gt_uploads);
         ok15 = 0;
      }
      /* a frame while the content runs keeps it */
      gt_content_switching = 0;
      gfx_thumbnail_flush_requests();
      /* shown while the content runs: uploaded from the parked image,
       * no load */
      gt_still_cb = NULL;
      gfx_thumbnail_request_file(still, &th, 0);
      crc = gt_last_crc;
      if (     gt_still_cb || crc != 0x6000u
            || (int)th.status != GFX_THUMBNAIL_STATUS_AVAILABLE
            || !th.texture || gt_uploads != 1)
      {
         printf("[FAIL] park: take-back pushed=%d status=%d uploads=%d\n",
                gt_still_cb != NULL, (int)th.status, gt_uploads);
         ok15 = 0;
      }
      /* the close reinit: the texture is gone with the driver and the
       * request uploads the same pixels again, no load */
      gfx_thumbnail_reset(&th);
      gt_content_switching = 1;
      gt_content_loaded    = 0;
      gt_still_cb          = NULL;
      gt_last_crc          = 0;
      gfx_thumbnail_request_file(still, &th, 0);
      if (     gt_still_cb
            || (int)th.status != GFX_THUMBNAIL_STATUS_AVAILABLE
            || !th.texture || gt_uploads != 2 || gt_last_crc != crc)
      {
         printf("[FAIL] park: the close's request pushed=%d status=%d "
                "uploads=%d crc %08x (want %08x)\n", gt_still_cb != NULL,
                (int)th.status, gt_uploads, gt_last_crc, crc);
         ok15 = 0;
      }
      /* closed: the first frame frees what is parked, the next
       * request loads */
      gt_content_switching = 0;
      gfx_thumbnail_flush_requests();
      gfx_thumbnail_reset(&th);
      gt_still_cb = NULL;
      gfx_thumbnail_request_file(still, &th, 0);
      if (!gt_still_cb)
      {
         printf("[FAIL] park: a still outlived the content's close\n");
         ok15 = 0;
      }
      else
         gt_still_cb(NULL, NULL, gt_still_ud, NULL);
      /* parked under another threshold: dropped, decoded again */
      gfx_thumbnail_reset(&th);
      gt_content_switching = 1;
      gt_content_loaded    = 1;
      gfx_thumbnail_park_requests(true);
      if (!gt_still_request(still, &th, 0x7000u, 0))
         ok15 = 0;
      gfx_thumbnail_park_requests(false);
      gt_still_cb = NULL;
      gfx_thumbnail_request_file(still, &th, 1);
      if (!gt_still_cb)
      {
         printf("[FAIL] park: a still parked at threshold 0 was taken "
                "at 1\n");
         ok15 = 0;
      }
      else
         gt_still_cb(NULL, NULL, gt_still_ud, NULL);
      /* queued under threaded video: the request lands PENDING with
       * the upload reading the parked pixels; the close frees the
       * slot only once the upload has completed */
      gfx_thumbnail_reset(&th);
      gfx_thumbnail_park_requests(true);
      if (!gt_still_request(still, &th, 0x8000u, 0))
         ok15 = 0;
      gfx_thumbnail_park_requests(false);
      gt_async_mode    = 1;
      gt_async_posted  = 0;
      gt_still_cb      = NULL;
      gfx_thumbnail_request_file(still, &th, 0);
      if (     gt_still_cb || (int)th.status != GFX_THUMBNAIL_STATUS_PENDING
            || gt_async_posted != 1)
      {
         printf("[FAIL] park: queued take-back pushed=%d status=%d "
                "posted=%d\n", gt_still_cb != NULL, (int)th.status,
                gt_async_posted);
         ok15 = 0;
      }
      gt_content_switching = 0;
      gt_content_loaded    = 0;
      gfx_thumbnail_flush_requests();
      gt_last_crc          = 0;
      gt_async_flush();
      if (     (int)th.status != GFX_THUMBNAIL_STATUS_AVAILABLE
            || !th.texture || gt_async_pending || !gt_last_crc)
      {
         printf("[FAIL] park: queued upload after the close status=%d "
                "texture=%lu pending=%d\n", (int)th.status,
                (unsigned long)th.texture, gt_async_pending);
         ok15 = 0;
      }
      gt_async_mode = 0;
      gfx_thumbnail_reset(&th);
      gt_still_cb = NULL;
      gfx_thumbnail_request_file(still, &th, 0);
      if (!gt_still_cb)
      {
         printf("[FAIL] park: a still read by a queued upload outlived "
                "the close\n");
         ok15 = 0;
      }
      else
         gt_still_cb(NULL, NULL, gt_still_ud, NULL);
      /* parked and never shown: the menu's teardown frees it */
      gfx_thumbnail_reset(&th);
      gt_content_switching = 1;
      gt_content_loaded    = 1;
      gfx_thumbnail_park_requests(true);
      if (!gt_still_request(still, &th, 0x9000u, 0))
         ok15 = 0;
      gfx_thumbnail_park_requests(false);
      gfx_thumbnail_parked_free();
      gt_content_switching = 0;
      gt_content_loaded    = 0;

      gfx_thumbnail_reset(&th);
      gt_still_capture = 0;
      task_queue_deinit();
      remove(still);
      if (ok15)
         printf("[ok]   park: landed without upload, shown from the parked "
                "image while loaded and at the close with no load, dropped "
                "on another threshold, kept for a queued upload, freed "
                "at close\n");
      else
         bad = 1;
   }

   /* 16. already loaded: the file browser shows an image as the
    *     selected entry's thumbnail, and OK opens the viewer on that
    *     same file.  menu_media_open_selected_file reuses a thumbnail
    *     only when gfx_thumbnail_has_file says it holds the file, and
    *     that answered yes only for a live animation session - so
    *     every still (PNG, JPEG, BMP, TGA, single-frame GIF/WEBP), and
    *     every animation too large for the preview budget (it falls
    *     back to a still), was reset and decoded a second time on OK.
    *     A still requested from a path must be recognised as holding
    *     it once shown and while its load is in flight; not for
    *     another path, not after a reset, not when its load was
    *     superseded, and not when the load failed. */
   {
      char still[256], other[256];
      int ok16 = 1;
      snprintf(still, sizeof(still), "/tmp/gfx_thumb_has_%d.bin",
            (int)getpid());
      snprintf(other, sizeof(other), "/tmp/gfx_thumb_has_%d_b.bin",
            (int)getpid());
      {
         FILE *f = fopen(still, "wb");
         if (f)
         {
            fwrite("still", 1, 5, f);
            fclose(f);
         }
      }
      task_queue_init(false, NULL);
      gt_async_mode    = 0;
      memset(&th, 0, sizeof(th));

      /* A rejected task has no callback to release its request tag.
       * LeakSanitizer checks the allocation on this path. */
      gt_still_capture = 0;
      gfx_thumbnail_request_file(still, &th, 0);
      if (th.status != GFX_THUMBNAIL_STATUS_MISSING)
      {
         fprintf(stderr, "FAIL: rejected still left pending\n");
         ok16 = 0;
      }
      gt_still_capture = 1;

      /* Even a long archive member must outlive the caller's buffer. */
      {
         char member[PATH_MAX_LENGTH + 32];
         memset(member, 'x', sizeof(member));
         memcpy(member, "set.zip#", 8);
         memcpy(member + sizeof(member) - 5, ".png", 5);
         gt_still_cb = NULL;
         gfx_thumbnail_request_file(member, &th, 0);
         if (!gt_still_cb || gt_still_path == member
               || !gt_still_path || strcmp(gt_still_path, member))
         {
            fprintf(stderr, "FAIL: queued archive path ownership\n");
            ok16 = 0;
         }
         if (gt_still_cb)
            gt_still_cb(NULL, NULL, gt_still_ud, NULL);
         gfx_thumbnail_reset(&th);
      }

      /* in flight: OK pressed before the decode came back */
      gt_still_cb = NULL;
      gfx_thumbnail_request_file(still, &th, 0);
      if (!gt_still_cb || !gfx_thumbnail_has_file(&th, still))
      {
         printf("[FAIL] has_file: a still in flight not recognised\n");
         ok16 = 0;
      }
      if (gt_still_cb)
      {
         struct texture_image *img = gt_still_image(0xA000u, 0);
         if (img)
            gt_still_deliver(img);
      }
      /* shown: the viewer must take it as is */
      if (     (int)th.status != GFX_THUMBNAIL_STATUS_AVAILABLE
            || !gfx_thumbnail_has_file(&th, still))
      {
         printf("[FAIL] has_file: a shown still not recognised "
                "(status=%d)\n", (int)th.status);
         ok16 = 0;
      }
      if (     gfx_thumbnail_has_file(&th, other)
            || gfx_thumbnail_has_file(&th, NULL)
            || gfx_thumbnail_has_file(&th, ""))
      {
         printf("[FAIL] has_file: a still claimed another path\n");
         ok16 = 0;
      }
      gfx_thumbnail_reset(&th);
      if (gfx_thumbnail_has_file(&th, still))
      {
         printf("[FAIL] has_file: still recognised after a reset\n");
         ok16 = 0;
      }
      /* superseded: the request's list was cancelled, nothing will
       * ever deliver it */
      gt_still_cb = NULL;
      gfx_thumbnail_request_file(still, &th, 0);
      gfx_thumbnail_cancel_pending_requests();
      if (gfx_thumbnail_has_file(&th, still))
      {
         printf("[FAIL] has_file: a superseded load recognised\n");
         ok16 = 0;
      }
      if (gt_still_cb)
         gt_still_cb(NULL, NULL, gt_still_ud, NULL);
      gfx_thumbnail_reset(&th);
      /* failed: no image came back, the viewer must try again */
      gt_still_cb = NULL;
      gfx_thumbnail_request_file(still, &th, 0);
      if (gt_still_cb)
         gt_still_cb(NULL, NULL, gt_still_ud, "decode failed");
      if (gfx_thumbnail_has_file(&th, still))
      {
         printf("[FAIL] has_file: a failed load recognised "
                "(status=%d)\n", (int)th.status);
         ok16 = 0;
      }
      gfx_thumbnail_reset(&th);
      gt_still_capture = 0;
      task_queue_deinit();
      remove(still);
      if (ok16)
         printf("[ok]   has_file: a still is recognised in flight and "
                "shown, not for another path, after a reset, when "
                "superseded or when it failed\n");
      else
         bad = 1;
   }

   if (!test_live())
      bad = 1;

   if (test_spread_paths()) bad = 1;
   if (test_document_poster()) bad = 1;
   if (test_folder_poster()) bad = 1;
   if (test_poster_return(path)) bad = 1;
   if (test_canvas_close(path)) bad = 1;
   remove(path);
   printf("%s\n", bad ? "FAILED" : "PASS");
   return bad;
}
