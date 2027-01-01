/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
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
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <boolean.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <file/file_path.h>
#include <compat/strl.h>
#include <streams/file_stream.h>
#include <encodings/base64.h>
#include <string/stdstring.h>
#include <streams/interface_stream.h>
#include <retro_atomic.h>
#include <gfx/scaler/pixconv.h>

#ifdef HAVE_RBMP
#include <formats/rbmp.h>
#endif

#ifdef HAVE_RPNG
#include <formats/rpng.h>
#define IMG_EXT "png"
#else
#define IMG_EXT "bmp"
#endif

#if defined(HAVE_GFX_WIDGETS)
#include "../gfx/gfx_widgets.h"
#endif

#include "../defaults.h"
#include "../command.h"
#include "../configuration.h"
#include "../content.h"
#include "../core.h"
#include "../gfx/video_driver.h"
#include "../paths.h"
#include "../msg_hash.h"
#include "../runloop.h"
#include "../verbosity.h"

#include "tasks_internal.h"

enum screenshot_task_flags
{
   SS_TASK_FLAG_BGR24               = (1 << 0),
   SS_TASK_FLAG_SILENCE             = (1 << 1),
   SS_TASK_FLAG_IS_IDLE             = (1 << 2),
   SS_TASK_FLAG_IS_PAUSED           = (1 << 3),
   SS_TASK_FLAG_HISTORY_LIST_ENABLE = (1 << 4),
   SS_TASK_FLAG_WIDGETS_READY       = (1 << 5),
   SS_TASK_FLAG_HDR                 = (1 << 6),
   SS_TASK_FLAG_WRITTEN             = (1 << 7),
   /* the written PNG is read back for the callback */
   SS_TASK_FLAG_WANT_IMAGE          = (1 << 8),
   /* encoded into memory for the callback; no file is written */
   SS_TASK_FLAG_MEMORY              = (1 << 9),
   /* holds screenshot_file_claim until the task finishes */
   SS_TASK_FLAG_CLAIM               = (1 << 10),
   /* a save state's thumbnail */
   SS_TASK_FLAG_SAVESTATE           = (1 << 11),
   /* The last picture went as this one did not fit, and left it room */
   SS_TASK_FLAG_RETRY               = (1 << 12)
};

/* One screenshot that writes a file at a time, among screenshots
 * only. As a blocking task it also turned away every state save and
 * load pushed while it encoded - a save's thumbnail, or a full-size
 * capture of a 4K output, held off Load State until it was through. */
static retro_atomic_int_t screenshot_file_claim =
   RETRO_ATOMIC_INT_INITIALIZER(0);

/* Frames being read back that the video driver cannot go without
 * (holds_driver). Up on the main thread, down on the task's. */
static retro_atomic_int_t screenshot_holds_driver =
   RETRO_ATOMIC_INT_INITIALIZER(0);

typedef struct screenshot_task_state screenshot_task_state_t;

struct screenshot_task_state
{
   const void *frame;
   void *userbuf;
   /* The frame while the GPU has it: @frame is NULL until it was waited
    * for, and lent by it from then on. No handle, no read back. */
   video_readback_t readback;

   int pitch;
   unsigned dims;
   unsigned out_dims;
   unsigned pixel_format_type;

   uint16_t flags;

   retro_task_callback_t cb;
   /* the PNG as written, base64 (SS_TASK_FLAG_WANT_IMAGE) */
   char *image_b64;
   int   image_b64_len;
   /* SS_TASK_FLAG_MEMORY: what the encoder writes into */
   uint8_t *png;
   char filename[PATH_MAX_LENGTH];
   char shotname[NAME_MAX_LENGTH];
   /* Colour-space metadata for an HDR screenshot (SS_TASK_FLAG_HDR). The
    * frame buffer then holds three uint16_t per pixel (48-bit RGB). */
   struct rpng_hdr_metadata hdr;
#if defined(HAVE_RPNG)
   /* The encode in progress, from the handler's first call */
   rpng_encoder_t *enc;
   intfstream_t   *enc_s;
#endif
};

/* The picture goes to "<filename>.tmp" and takes the place of the last
 * one once it is whole: a state's thumbnail is replaced at each save,
 * and may be read by a cloud sync at any time. */
static intfstream_t *screenshot_file_open(screenshot_task_state_t *state)
{
   intfstream_t *file;
   size_t len = strlen(state->filename);
   /* The name filestream_atomic_temp_name() makes, where the path is,
    * and cut back after */
   if (len + sizeof(".tmp") > sizeof(state->filename))
      return NULL;
   memcpy(state->filename + len, ".tmp", sizeof(".tmp"));
   file = intfstream_open_file(state->filename,
         RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   state->filename[len] = '\0';
   return file;
}

/* A full disk may say so only as the file is closed. The last picture
 * stays when this one failed, but not a state's: it is of an older one,
 * and has the room for another try. */
static bool screenshot_file_close(screenshot_task_state_t *state,
      intfstream_t *file, bool ok)
{
   if (intfstream_close(file) != 0)
      ok = false;
   free(file);
   if (!content_finish_tmp(state->filename, ok))
   {
      if (     (state->flags & SS_TASK_FLAG_SAVESTATE)
            && filestream_delete(state->filename) == 0)
         state->flags |= SS_TASK_FLAG_RETRY;
      return false;
   }
   return true;
}

#if defined(HAVE_RPNG)
/* Opens the file and begins the encode: the header is written, the
 * rows follow in steps. */
static bool screenshot_png_begin(screenshot_task_state_t *state,
      const uint8_t *data, unsigned dims, signed pitch,
      enum rpng_pixfmt fmt, const struct rpng_hdr_metadata *hdr)
{
   /* Stream the encode straight into the file.  The VFS gives every
    * file a 64 KiB stdio buffer, so the encoder's 16 KiB IDAT chunks
    * already coalesce into large writes; measured at 4K, buffering the
    * whole compressed image first and writing it in one call is
    * indistinguishable in wall time (deflate dominates by two orders
    * of magnitude) while costing a raw-frame-sized allocation that
    * no-overcommit platforms would have to commit up front.  Peak
    * scratch this way is a handful of rows plus the deflate window. */
   if (state->flags & SS_TASK_FLAG_MEMORY)
   {
      /* the rows, a filter byte each, with room for deflate's own
       * framing and the chunks: what a frame cannot compress still fits */
      size_t png_size = (size_t)VIDEO_SCALE_H(dims)
         * (VIDEO_SCALE_W(dims) * 3 + 1);
      png_size += png_size / 16 + 1024;
      if (     !(state->png = (uint8_t*)malloc(png_size))
            || !(state->enc_s = intfstream_open_memory(state->png,
                  RETRO_VFS_FILE_ACCESS_WRITE,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE, png_size)))
         return false;
   }
   else if (!(state->enc_s = screenshot_file_open(state)))
      return false;
   state->enc = rpng_encode_restart(NULL,
         data, state->enc_s,
         VIDEO_SCALE_W(hdr ? dims : state->dims),
         VIDEO_SCALE_H(hdr ? dims : state->dims),
         pitch, fmt, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), hdr);
   if (!state->enc)
   {
      if (state->flags & SS_TASK_FLAG_MEMORY)
      {
         intfstream_close(state->enc_s);
         free(state->enc_s);
      }
      else
         screenshot_file_close(state, state->enc_s, false);
      state->enc_s = NULL;
      return false;
   }
   return true;
}

/* The encoder is finished. Transfer only owned frame storage to the
 * callback, leaving mapped files and driver-owned pixels untouched. */
static void screenshot_png_base64(screenshot_task_state_t *state,
      const uint8_t *png, size_t len)
{
   if (state->userbuf && png != state->userbuf)
   {
      size_t capacity = (size_t)abs(state->pitch) * VIDEO_SCALE_H(state->dims);
      size_t encoded = base64_into((char*)state->userbuf, capacity, png, len);
      if (encoded != (size_t)-1)
      {
         state->image_b64 = (char*)state->userbuf;
         state->image_b64_len = (int)encoded;
         state->userbuf = NULL;
         return;
      }
   }
   state->image_b64 = base64(png, (int)len, &state->image_b64_len);
}

static void screenshot_png_callback_image(screenshot_task_state_t *state,
      int64_t len)
{
   RFILE *file;
   const uint8_t *png;
   int64_t mapped = 0;

   if (len > SCREENSHOT_IMAGE_MAX)
      return;
   file = filestream_open(state->filename, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
   if (!file)
      file = filestream_open(state->filename, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!file)
      return;

   if (len <= 0)
      len = filestream_get_size(file);
   if (len > 0 && len <= SCREENSHOT_IMAGE_MAX)
   {
      png = filestream_get_mapped_ptr(file, &mapped);
      if (!png || mapped != len)
      {
         size_t capacity = (size_t)abs(state->pitch) * VIDEO_SCALE_H(state->dims);
         void *dst = state->userbuf;
         size_t bytes = ((size_t)len + 2) / 3 * 4 + 1;
         if (dst && (size_t)len <= capacity && capacity < bytes)
            png = filestream_read(file, dst, len) == len
               ? (const uint8_t*)dst : NULL;
         else
         {
            /* Transfer the packed frame to the callback when it fits
             * both the file and its backwards Base64 expansion. */
            uint8_t *out = dst && capacity >= bytes
               ? (uint8_t*)dst : (uint8_t*)malloc(bytes);
            png = NULL;
            if (out && filestream_read(file, out, len) == len
                  && base64_inplace(out, (size_t)len, bytes) == bytes - 1)
            {
               if (out == dst)
                  state->userbuf = NULL;
               state->image_b64 = (char*)out;
               state->image_b64_len = (int)(bytes - 1);
            }
            else if (out != dst)
               free(out);
         }
      }
      if (png)
         screenshot_png_base64(state, png, (size_t)len);
   }
   filestream_close(file);
}

/* Release the encoder and remove incomplete files. Whether the picture
 * is there. */
static bool screenshot_png_end(screenshot_task_state_t *state, bool done)
{
   if (done)
      rpng_encode_recycle(state->enc);
   else
      rpng_encode_free(state->enc);
   state->enc = NULL;
   if (state->enc_s)
   {
      int64_t len = intfstream_tell(state->enc_s);
      size_t capacity = state->png ? (size_t)intfstream_get_size(state->enc_s) : 0;
      if (state->flags & SS_TASK_FLAG_MEMORY)
      {
         intfstream_close(state->enc_s);
         free(state->enc_s);
         if (done && len > 0 && len <= SCREENSHOT_IMAGE_MAX)
         {
            size_t encoded = base64_inplace(state->png, (size_t)len, capacity);
            if (encoded != (size_t)-1)
            {
               state->image_b64 = (char*)state->png;
               state->image_b64_len = (int)encoded;
               state->png = NULL;
            }
            else
               screenshot_png_base64(state, state->png, (size_t)len);
         }
      }
      else if ((done = screenshot_file_close(state, state->enc_s, done))
            && (state->flags & SS_TASK_FLAG_WANT_IMAGE)
            && string_is_equal_noncase(path_get_extension(state->filename), "png"))
         screenshot_png_callback_image(state, len);
      state->enc_s = NULL;
   }
   free(state->png);
   state->png = NULL;
   return done;
}
#elif defined(HAVE_RBMP)
static bool screenshot_save_bmp(screenshot_task_state_t *state,
      enum rbmp_source_type type)
{
   intfstream_t *intf_s = screenshot_file_open(state);

   /* BMP has no compression - the file is the raw pixel block - so
    * buffering the whole image first would only add a full-frame
    * allocation and an extra copy of every byte.  The stream encoder
    * writes the pixel block in a single call straight from the source
    * when the stride matches the padded row size (the common case),
    * and per-row through the VFS's 64 KiB stdio buffer otherwise. */
   if (!intf_s)
      return false;

   return screenshot_file_close(state, intf_s,
         rbmp_save_image_stream(intf_s, state->frame,
            VIDEO_SCALE_W(state->dims), VIDEO_SCALE_H(state->dims),
            state->pitch, type));
}
#endif

/* A core's own frame is kept as the core gave it, and the encoders have
 * neither 0RGB1555 nor 10 bits a channel. The copy is the screenshot's,
 * so it is made one of theirs where it lies, once. */
static bool screenshot_frame_convert(screenshot_task_state_t *state)
{
   int pitch = abs(state->pitch);
   if (state->flags & (SS_TASK_FLAG_BGR24 | SS_TASK_FLAG_HDR))
      return true;
   switch (state->pixel_format_type)
   {
      case RETRO_PIXEL_FORMAT_0RGB1555:
         if (!state->userbuf)
            return false;
         conv_0rgb1555_rgb565(state->userbuf, state->userbuf,
               (int)VIDEO_SCALE_W(state->dims),
               (int)VIDEO_SCALE_H(state->dims), pitch, pitch);
         state->pixel_format_type = RETRO_PIXEL_FORMAT_RGB565;
         break;
      case RETRO_PIXEL_FORMAT_XRGB2101010:
      case RETRO_PIXEL_FORMAT_HDR10_2101010:
         if (!state->userbuf)
            return false;
         video_driver_convert_xrgb2101010_into(state->userbuf,
               state->userbuf, state->dims, pitch, pitch);
         state->pixel_format_type = RETRO_PIXEL_FORMAT_XRGB8888;
         break;
      default:
         break;
   }
   return true;
}

#if defined(HAVE_RPNG)
/* Keep the original frame for the encoder, including thumbnails. */
static bool screenshot_encode_begin(screenshot_task_state_t *state)
{
   enum rpng_pixfmt fmt;
   const uint8_t *input;

   if (!state->frame || !screenshot_frame_convert(state))
      return false;
   input = (const uint8_t*)state->frame
      + (ptrdiff_t)(VIDEO_SCALE_H(state->dims) - 1) * state->pitch;

   if (state->flags & SS_TASK_FLAG_HDR)
      return screenshot_png_begin(state, input, state->out_dims,
            -state->pitch, RPNG_PIXFMT_RGB48, &state->hdr);

   if (state->flags & SS_TASK_FLAG_BGR24)
      fmt = RPNG_PIXFMT_BGR24;
   else if (state->pixel_format_type == RETRO_PIXEL_FORMAT_XRGB8888)
      fmt = RPNG_PIXFMT_XRGB8888;
   else
      fmt = RPNG_PIXFMT_RGB565;
   return screenshot_png_begin(state, input, state->out_dims,
         -state->pitch, fmt, NULL);
}
#endif

static void screenshot_readback_release(screenshot_task_state_t *state)
{
   if (!state->readback.handle)
      return;
   /* its rows were @frame */
   state->frame = NULL;
   state->readback.release(state->readback.handle);
   state->readback.handle = NULL;
   if (state->readback.holds_driver)
      retro_atomic_fetch_sub_int(&screenshot_holds_driver, 1);
}

/* On the task's thread: the frame the GPU was asked for, encoded right
 * out of the driver's memory. */
static void screenshot_readback_land(screenshot_task_state_t *state)
{
   ptrdiff_t pitch     = 0;
   const uint8_t *rows = NULL;
   if (state->frame || !state->readback.handle)
      return;
   if (state->readback.wait_hdr)
   {
      size_t height  = VIDEO_SCALE_H(state->dims);
      bool landed;
      pitch          = (ptrdiff_t)VIDEO_SCALE_W(state->dims) * 6;
      state->userbuf = malloc(pitch * height);
      landed         = state->userbuf
            && state->readback.wait_hdr(state->readback.handle,
               (uint16_t*)state->userbuf, &state->hdr);
      if (!state->readback.poll)
         screenshot_readback_release(state);
      if (landed)
      {
         state->flags |= SS_TASK_FLAG_HDR;
         state->frame  = (const uint8_t*)state->userbuf + (height - 1) * pitch;
         state->pitch  = -(int)pitch;
      }
      return;
   }
   if ((rows = (const uint8_t*)state->readback.wait(
               state->readback.handle, &pitch)))
   {
      /* From the bottom, as every frame here is held */
      state->frame = rows
         + (ptrdiff_t)(VIDEO_SCALE_H(state->dims) - 1) * pitch;
      state->pitch = -(int)pitch;
   }
}

/* Once a picture: there is no last one to go for the second try. */
static bool screenshot_retry(screenshot_task_state_t *state)
{
   bool retry    = (state->flags & SS_TASK_FLAG_RETRY) != 0;
   state->flags &= ~SS_TASK_FLAG_RETRY;
   return retry;
}

/* The whole screenshot at once, for a caller that asked for no task. */
static bool screenshot_dump_direct(screenshot_task_state_t *state)
{
   bool ret                      = false;

#if defined(HAVE_RPNG)
   if (screenshot_encode_begin(state))
      ret = (rpng_encode_step(state->enc, NULL, NULL) == 1);
   ret = screenshot_png_end(state, ret);
#elif defined(HAVE_RBMP)
   {
      enum rbmp_source_type bmp_type = RBMP_SOURCE_TYPE_RGB565;
      bool converted                 = screenshot_frame_convert(state);
      if (state->flags & SS_TASK_FLAG_BGR24)
         bmp_type = RBMP_SOURCE_TYPE_BGR24;
      else if (state->pixel_format_type == RETRO_PIXEL_FORMAT_XRGB8888)
         bmp_type = RBMP_SOURCE_TYPE_XRGB888;

      ret = converted && screenshot_save_bmp(state, bmp_type);
   }
#endif

   if (screenshot_retry(state))
      return screenshot_dump_direct(state);
   return ret;
}

/**
 * task_screenshot_handler:
 * @task : the task being worked on
 *
 * Saves a screenshot to disk.
 **/
#if defined(HAVE_RPNG)
static bool screenshot_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}
#endif

static void task_screenshot_handler(retro_task_t *task)
{
   uint8_t flg;
   screenshot_task_state_t *state = NULL;
   bool ret                       = false;

   if (!task)
      return;

   if (!(state = (screenshot_task_state_t*)task->state))
      goto task_finished;

   flg = task_get_flags(task);

   if ((flg & RETRO_TASK_FLG_CANCELLED) > 0)
      goto task_finished;
   if (task_get_progress(task) == 100)
      goto task_finished;

   screenshot_readback_land(state);

   /* Take screenshot */
#if defined(HAVE_RPNG)
   /* Encoded a bounded number of rows per check under the shared
    * per-frame I/O window, so a large screenshot does not hold the
    * frame thread for the whole deflate with Threaded Tasks off. */
   {
      nbio_budget_t b;
      int r = -1;
      if (!state->enc && !screenshot_encode_begin(state))
         r = -1;
      else
      {
         task_nbio_slice_open(&b);
         r = rpng_encode_step(state->enc, screenshot_within_budget, &b);
         task_nbio_slice_close(&b);
      }
      if (r == 0)
         return;
      ret = screenshot_png_end(state, r == 1);
      if (screenshot_retry(state))
         return;
   }
#else
   ret = screenshot_dump_direct(state);
#endif

   /* Push screenshot to image history playlist */
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   if (       ret
         && !(state->flags & SS_TASK_FLAG_SILENCE)
         &&  (state->flags & SS_TASK_FLAG_HISTORY_LIST_ENABLE)
         )
   {
      struct playlist_entry entry = {0};

      /* the push function reads our entry as const, so these casts are safe */
      entry.path                  = state->filename;
      entry.core_path             = (char*)"builtin";
      entry.core_name             = (char*)"imageviewer";

      command_playlist_push_write(g_defaults.image_history, &entry);
   }
#endif

   task_set_progress(task, 100);

   if (ret)
      state->flags |= SS_TASK_FLAG_WRITTEN;

   /* Report any errors; the frame's are its caller's to report */
   if (!ret && !(state->flags & SS_TASK_FLAG_MEMORY))
   {
      const char *_msg = msg_hash_to_str(MSG_FAILED_TO_TAKE_SCREENSHOT);
      runloop_msg_queue_push(_msg, strlen(_msg), 1,
            (state->flags & SS_TASK_FLAG_IS_PAUSED) ? 1 : 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);

#if defined(HAVE_GFX_WIDGETS)
      /* Do not show empty widget success on error */
      if (state)
         state->flags |= SS_TASK_FLAG_SILENCE;
#endif
   }

   if (task->title)
      task_free_title(task);

   return;

task_finished:
   if (task)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);

   if (state && (state->flags & SS_TASK_FLAG_CLAIM))
   {
      state->flags &= ~SS_TASK_FLAG_CLAIM;
      retro_atomic_store_release_int(&screenshot_file_claim, 0);
   }

#if defined(HAVE_RPNG)
   /* Cancelled mid-encode: the partial file goes */
   if (state && state->enc)
      screenshot_png_end(state, false);
#endif

   if (task->title)
      task_free_title(task);

   if (state && state->userbuf)
      free(state->userbuf);

   /* With a poll() it goes on the main thread, in the callback */
   if (state && !state->readback.poll)
      screenshot_readback_release(state);

   if (state && !task->callback)
      task->state = NULL;
}

/* Screenshots taken while one is encoding: held, in order, and pushed
 * as each one ahead of them finishes. Turned away, the Screenshot
 * hotkey did nothing while a save's thumbnail or an achievement's
 * capture encoded, and a thumbnail was skipped behind a screenshot.
 * Each holds its own copy of the frame, taken when it was asked for.
 * Frame thread only: take_screenshot() and the task's callback run
 * there. Bounded: past it a screenshot is refused, as all were. */
#define SCREENSHOTS_HELD_MAX 4
static retro_task_t *screenshots_held[SCREENSHOTS_HELD_MAX];
static unsigned      screenshots_held_count = 0;

static void task_screenshot_callback(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error);

/* The driver is on its way out: what it reads back is waited for */
static bool screenshot_poll_block = false;

/* Asks the driver, once a check, whether the frame is there. On the main
 * thread, the only one that a read with a poll() can be asked on. */
static void task_screenshot_poll_handler(retro_task_t *task)
{
   retro_task_t *shot             = (retro_task_t*)task->state;
   screenshot_task_state_t *state = (screenshot_task_state_t*)shot->state;
   if (     (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
         || state->readback.poll(state->readback.handle,
            screenshot_poll_block))
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* It is: the screenshot's own task encodes it */
static void task_screenshot_poll_callback(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error)
{
   retro_task_t *shot = (retro_task_t*)task->state;
   task->state        = NULL;
   if (     !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
         && task_queue_push(shot))
      return;
   /* Never queued, so it ends here */
   task_set_flags(shot, RETRO_TASK_FLG_CANCELLED, true);
   task_screenshot_handler(shot);
   task_screenshot_callback(shot, NULL, shot->user_data, NULL);
   free(shot);
}

static bool screenshot_push(retro_task_t *task)
{
   screenshot_task_state_t *state = (screenshot_task_state_t*)task->state;
   if (state->readback.poll)
   {
      retro_task_t *poll = task_init();
      if (!poll)
         return false;
      poll->handler  = task_screenshot_poll_handler;
      poll->callback = task_screenshot_poll_callback;
      poll->state    = task;
      task_set_flags(poll, RETRO_TASK_FLG_MAIN_THREAD
            | RETRO_TASK_FLG_MUTE, true);
      if (task_queue_push(poll))
         return true;
      free(poll);
      return false;
   }
   return task_queue_push(task);
}

/* From a screenshot's callback: the next held one takes the claim. */
static void screenshots_release_held(void)
{
   unsigned i;
   retro_task_t *task;
   if (     !screenshots_held_count
         || !retro_atomic_cas_int(&screenshot_file_claim, 0, 1))
      return;
   task = screenshots_held[0];
   for (i = 1; i < screenshots_held_count; i++)
      screenshots_held[i - 1] = screenshots_held[i];
   screenshots_held[--screenshots_held_count] = NULL;
   ((screenshot_task_state_t*)task->state)->flags |= SS_TASK_FLAG_CLAIM;
   if (!screenshot_push(task))
      task_queue_push(task);
}

static bool screenshot_task_finder(retro_task_t *task, void *user_data)
{
   (void)user_data;
   return task->handler == task_screenshot_handler
      ||  task->handler == task_screenshot_poll_handler;
}

/* One of them is on its way: not once the queue was emptied under it */
static bool screenshot_driver_held(void *data)
{
   task_finder_data_t find;
   (void)data;
   if (!retro_atomic_load_acquire_int(&screenshot_holds_driver))
      return false;
   find.func     = screenshot_task_finder;
   find.userdata = NULL;
   return task_queue_find(&find);
}

void task_screenshot_let_go_of_driver(void)
{
   if (!retro_atomic_load_acquire_int(&screenshot_holds_driver))
      return;
   screenshot_poll_block = true;
   task_queue_wait(screenshot_driver_held, NULL);
   screenshot_poll_block = false;
}

static void task_screenshot_callback(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error)
{
   screenshot_task_state_t *state = NULL;

   /* this one's claim went as it finished */
   screenshots_release_held();

   if (!task)
      return;

   if (!(state = (screenshot_task_state_t*)task->state))
      return;

   screenshot_readback_release(state);

#if defined(HAVE_GFX_WIDGETS)
   if (    !(state->flags & SS_TASK_FLAG_SILENCE)
         && (state->flags & SS_TASK_FLAG_WIDGETS_READY))
      gfx_widget_screenshot_taken(dispwidget_get_ptr(),
            state->shotname, state->filename);
#endif

   /* A state's new thumbnail is on disk: what the last walk of the
    * state folder knew of its slots is out of date, as after the state
    * itself was written (its thumbnail is written after it) */
   if (     (state->flags & SS_TASK_FLAG_SAVESTATE)
         && (state->flags & SS_TASK_FLAG_WRITTEN))
      runloop_savestate_files_changed();

#ifdef HAVE_MENU
   /* Reload it under the menu, which a save from the menu does not
    * leave. Other screenshots leave the menu alone. */
   if (     (state->flags & SS_TASK_FLAG_SAVESTATE)
         && (state->flags & SS_TASK_FLAG_WRITTEN))
      command_event_refresh_savestate_thumbnail();
#endif

   if (state->cb)
   {
      struct screenshot_result r;
      r.path           = state->filename;
      r.png_base64     = state->image_b64;
      r.png_base64_len = state->image_b64 ? (size_t)state->image_b64_len : 0;
      r.width          = VIDEO_SCALE_W(state->out_dims);
      r.height         = VIDEO_SCALE_H(state->out_dims);
      state->cb(task, &r, user_data,
            (state->flags & SS_TASK_FLAG_WRITTEN)
            ? NULL : msg_hash_to_str(MSG_FAILED_TO_TAKE_SCREENSHOT));
   }

   free(state->image_b64);
   task->state = NULL;
}

/**
 * screenshot_rotate:
 *
 * Copies rotated @source image to @target
 * according to @rotate_type 'enum video_rotation_type'.
 **/
static INLINE void screenshot_copy_pixel(void *dst, const void *src, unsigned bpp)
{
   if (bpp == sizeof(uint32_t))
      memcpy(dst, src, sizeof(uint32_t));
   else
      memcpy(dst, src, sizeof(uint16_t));
}

static void screenshot_rotate(
      void *target,
      const void *source,
      unsigned *dims,
      size_t *pitch,
      unsigned bpp,
      uint8_t rotate_type)
{
   unsigned x, y, bx, by;
   size_t source_pitch = *pitch;
   unsigned source_width  = VIDEO_SCALE_W(*dims);
   unsigned source_height = VIDEO_SCALE_H(*dims);
   unsigned target_width  = source_width;
   unsigned target_height = source_height;
   size_t target_pitch;
   uint8_t *target_px  = (uint8_t*)target;
   const uint8_t *source_px = (const uint8_t*)source;

   if (     rotate_type == VIDEO_ROTATION_90_DEG
         || rotate_type == VIDEO_ROTATION_270_DEG)
   {
      target_width     = source_height;
      target_height    = source_width;
   }
   target_pitch = (size_t)target_width * bpp;

   if (     rotate_type != VIDEO_ROTATION_90_DEG
         && rotate_type != VIDEO_ROTATION_180_DEG
         && rotate_type != VIDEO_ROTATION_270_DEG)
   {
      if (source_pitch == target_pitch)
         memcpy(target, source, target_pitch * target_height);
      else
         for (y = 0; y < target_height; y++)
            memcpy(target_px + (size_t)y * target_pitch,
                  source_px + (size_t)y * source_pitch, target_pitch);
      *pitch = target_pitch;
      return;
   }

   if (rotate_type == VIDEO_ROTATION_180_DEG)
      for (y = 0; y < target_height; y++)
      {
         const uint8_t *src_row = source_px
            + (size_t)(source_height - 1 - y) * source_pitch;
         uint8_t *dst_row = target_px + (size_t)y * target_pitch;
         for (x = 0; x < target_width; x++)
            screenshot_copy_pixel(dst_row + x * bpp,
                  src_row + (source_width - 1 - x) * bpp, bpp);
      }
   else
      /* Keep source columns and destination rows in cache together. */
      for (by = 0; by < target_height; by += 32)
         for (bx = 0; bx < target_width; bx += 32)
         {
            unsigned y_end = by + 32 < target_height ? by + 32 : target_height;
            unsigned x_end = bx + 32 < target_width ? bx + 32 : target_width;
            for (y = by; y < y_end; y++)
            {
               unsigned sx = rotate_type == VIDEO_ROTATION_90_DEG
                  ? source_width - 1 - y : y;
               const uint8_t *src_col = source_px + sx * bpp;
               uint8_t *dst_row = target_px + (size_t)y * target_pitch;
               if (rotate_type == VIDEO_ROTATION_90_DEG)
                  for (x = bx; x < x_end; x++)
                     screenshot_copy_pixel(dst_row + x * bpp,
                           src_col + (size_t)x * source_pitch, bpp);
               else
                  for (x = bx; x < x_end; x++)
                     screenshot_copy_pixel(dst_row + x * bpp,
                           src_col + (size_t)(source_height - 1 - x) * source_pitch, bpp);
            }
         }

   /* Replace source values with target values */
   *dims   = VIDEO_SCALE_PACK(target_width, target_height);
   *pitch  = target_pitch;
}

/* Take frame bottom-up. */
/* Or @readback, for one the GPU has yet to hand over: only a task can wait
 * for it. */
static bool screenshot_dump(
      const char *screenshot_dir,
      const char *name_base,
      const void *frame,
      unsigned dims,
      int pitch,
      bool bgr24,
      void *userbuf,
      const video_readback_t *readback,
      bool savestate,
      uint32_t runloop_flags,
      bool fullpath,
      bool use_thread,
      unsigned pixel_format_type,
      const struct rpng_hdr_metadata *hdr,
      unsigned frame_max,
      bool want_image, retro_task_callback_t cb, void *user_data)
{
   settings_t *settings           = config_get_ptr();
   bool history_list_enable       = settings->bools.history_list_enable
      && !frame_max;
   retro_task_t *task = NULL;
   screenshot_task_state_t *state;
   void *allocation;

   if (use_thread)
   {
      if (!(task = task_init_with_state(sizeof(*state))))
         return false;
      allocation = task;
      state = (screenshot_task_state_t*)task->state;
      memset(state, 0, sizeof(*state));
   }
   else
   {
      if (!(state = (screenshot_task_state_t*)calloc(1, sizeof(*state))))
         return false;
      allocation = state;
   }

   /* If fullpath is true, name_base already contains a
    * static path + filename to save the screenshot to. */
   if (fullpath)
      strlcpy(state->filename, name_base, sizeof(state->filename));

   if (runloop_flags & RUNLOOP_FLAG_IDLE)
      state->flags              |= SS_TASK_FLAG_IS_IDLE;
   if (runloop_flags & RUNLOOP_FLAG_PAUSED)
      state->flags              |= SS_TASK_FLAG_IS_PAUSED;
   if (bgr24)
      state->flags              |= SS_TASK_FLAG_BGR24;
   if (hdr)
   {
      state->flags              |= SS_TASK_FLAG_HDR;
      state->hdr                 = *hdr;
   }
   state->dims                   = dims;
   state->out_dims               = dims;
   state->pitch                  = pitch;
   state->frame                  = frame;
   state->userbuf                = userbuf;
   if (readback)
      state->readback            = *readback;
   state->cb                     = cb;
   if (want_image && cb && use_thread)
      state->flags              |= SS_TASK_FLAG_WANT_IMAGE;
#if defined(HAVE_GFX_WIDGETS)
   if (gfx_widgets_ready())
      state->flags              |= SS_TASK_FLAG_WIDGETS_READY;
#endif
   if (savestate)
   {
      /* Use native core output dimensions */
      unsigned cache_dims = 0;
      video_driver_state_t *video_st = video_state_get_ptr();
      video_driver_cached_frame_info(&cache_dims, NULL, NULL);
      if (video_st)
      {
         state->out_dims         = VIDEO_SCALE_PACK(
               (VIDEO_SCALE_W(cache_dims) <= 4)
               ? video_st->av_info.geometry.base_width
               : VIDEO_SCALE_W(cache_dims),
               (VIDEO_SCALE_H(cache_dims) <= 4)
               ? video_st->av_info.geometry.base_height
               : VIDEO_SCALE_H(cache_dims));
      }

      /* Fallback to display size if smaller than core output */
      if (     VIDEO_SCALE_W(state->out_dims) > VIDEO_SCALE_W(dims)
            || VIDEO_SCALE_H(state->out_dims) > VIDEO_SCALE_H(dims))
         state->out_dims         = dims;

      state->flags              |= SS_TASK_FLAG_SILENCE
                                 | SS_TASK_FLAG_SAVESTATE;
   }
   /* The frame, scaled to fit @frame_max and never up, for the callback
    * alone: no file, no notification */
   else if (frame_max)
   {
      unsigned w = VIDEO_SCALE_W(dims);
      unsigned h = VIDEO_SCALE_H(dims);
      if (w > VIDEO_SCALE_W(frame_max))
      {
         h = h * VIDEO_SCALE_W(frame_max) / w;
         w = VIDEO_SCALE_W(frame_max);
      }
      if (h > VIDEO_SCALE_H(frame_max))
      {
         w = w * VIDEO_SCALE_H(frame_max) / h;
         h = VIDEO_SCALE_H(frame_max);
      }
      state->out_dims            = VIDEO_SCALE_PACK(w ? w : 1, h ? h : 1);
      state->flags              |= SS_TASK_FLAG_MEMORY
                                 | SS_TASK_FLAG_SILENCE;
   }

   if (history_list_enable)
      state->flags              |= SS_TASK_FLAG_HISTORY_LIST_ENABLE;
   state->pixel_format_type      = pixel_format_type;

   if (!fullpath && !frame_max)
   {
      if (savestate)
      {
         size_t _len             = strlcpy(state->filename,
               name_base, sizeof(state->filename));
         strlcpy_lit(state->filename       + _len,
               ".png",
               sizeof(state->filename) - _len);
      }
      else
      {
         char new_screenshot_dir[DIR_MAX_LENGTH];
         bool in_content_dir   = false;

         /* Read below whether or not screenshot_dir was set. */
         new_screenshot_dir[0] = '\0';

         /* One that is gone may be on a drive that is, and is not made
          * again in its place: the default one is used meanwhile */
         if (     screenshot_dir && *screenshot_dir
               && !settings->bools.screenshots_in_content_dir
               && !path_is_directory(screenshot_dir))
         {
            const char *def = g_defaults.dirs[DEFAULT_DIR_SCREENSHOT];
            if (!string_is_equal(screenshot_dir, def))
            {
               RARCH_WARN("[Screenshot] \"%s\" is not there, using \"%s\".\n",
                     screenshot_dir, *def ? def : "the content's folder");
               screenshot_dir = def;
            }
         }

         if (screenshot_dir && *screenshot_dir)
         {
            const char *content_dir = path_get(RARCH_PATH_BASENAME);

            /* Append content directory name to screenshot
             * path, if required */
            if (    settings->bools.sort_screenshots_by_content_enable
                && content_dir && *content_dir)
            {
               char content_dir_name[DIR_MAX_LENGTH];
               fill_pathname_parent_dir_name(content_dir_name,
                     content_dir, sizeof(content_dir_name));
               fill_pathname_join_special(
                     new_screenshot_dir,
                     screenshot_dir,
                     content_dir_name,
                     sizeof(new_screenshot_dir));
            }
            else
               strlcpy(new_screenshot_dir, screenshot_dir,
                     sizeof(new_screenshot_dir));
         }

         if (settings->bools.auto_screenshot_filename)
         {
            const char *screenshot_name = NULL;

            if (path_is_empty(RARCH_PATH_CONTENT))
            {
               struct retro_system_info sysinfo;
               if (!core_get_system_info(&sysinfo))
               {
                  free(allocation);
                  return false;
               }

               if (!sysinfo.library_name || !*sysinfo.library_name)
                  screenshot_name = "RetroArch";
               else
                  screenshot_name = sysinfo.library_name;
            }
            else
               screenshot_name = path_basename_nocompression(name_base);

            fill_str_dated_filename(state->shotname, screenshot_name,
                  IMG_EXT, sizeof(state->shotname));
         }
         else
         {
            size_t _len = strlcpy(state->shotname,
                path_basename_nocompression(name_base),
                 sizeof(state->shotname));
            strlcpy_lit(state->shotname       + _len,
                  ".png",
                  sizeof(state->shotname) - _len);
         }

         if (     !*new_screenshot_dir
               || settings->bools.screenshots_in_content_dir)
         {
            fill_pathname_basedir(new_screenshot_dir, name_base,
                  sizeof(new_screenshot_dir));
            in_content_dir = true;
         }

         fill_pathname_join_special(state->filename, new_screenshot_dir,
               state->shotname, sizeof(state->filename));

         /* Create screenshot directory, if required */
         if (!path_is_directory(new_screenshot_dir))
            if (in_content_dir || !path_mkdir(new_screenshot_dir))
            {
               free(allocation);
               return false;
            }
      }
   }


   if (task)
   {
      task->handler      = task_screenshot_handler;
      if (savestate || frame_max)
         task->flags    |=  RETRO_TASK_FLG_MUTE;
      else
         task->flags    &= ~RETRO_TASK_FLG_MUTE;
      task->user_data    = user_data;
      if (     state->cb || state->readback.poll
#if defined(HAVE_GFX_WIDGETS)
            || (state->flags & SS_TASK_FLAG_WIDGETS_READY)
#endif
         )
         task->callback  = task_screenshot_callback;

#if defined(HAVE_GFX_WIDGETS)
      if ((state->flags & SS_TASK_FLAG_WIDGETS_READY) && !savestate)
         task_free_title(task);
      else
#endif
      {
         if (     !savestate && !frame_max
               && settings->bools.notification_show_screenshot)
            task->title = strdup(msg_hash_to_str(MSG_TAKING_SCREENSHOT));
      }

      /* A frame writes no file, so it waits on no screenshot. One that
       * does goes in with the claim, or is held behind the screenshot
       * that has it; its callback hands the claim on. */
      if (!frame_max)
      {
         task->callback  = task_screenshot_callback;
         if (     screenshots_held_count
               || !retro_atomic_cas_int(&screenshot_file_claim, 0, 1))
         {
            if (screenshots_held_count < SCREENSHOTS_HELD_MAX)
            {
               screenshots_held[screenshots_held_count++] = task;
               return true;
            }
         }
         else
            state->flags |= SS_TASK_FLAG_CLAIM;
      }

      if (     (frame_max || (state->flags & SS_TASK_FLAG_CLAIM))
            && screenshot_push(task))
         return true;

      if (state->flags & SS_TASK_FLAG_CLAIM)
         retro_atomic_store_release_int(&screenshot_file_claim, 0);
      if (task->title)
         task_free_title(task);

      free(task);

      return false;
   }

   {
      /* Same ownership as the task path: the caller's buffer is ours
       * once the screenshot is written, and stays the caller's to
       * free if it is not. */
      bool ret = screenshot_dump_direct(state);
      if (ret && state->userbuf)
         free(state->userbuf);
      if (ret && state->cb)
      {
         struct screenshot_result r;
         r.path           = state->filename;
         r.png_base64     = NULL;
         r.png_base64_len = 0;
         r.width          = VIDEO_SCALE_W(state->out_dims);
         r.height         = VIDEO_SCALE_H(state->out_dims);
         state->cb(NULL, &r, user_data, NULL);
      }
      free(state);
      return ret;
   }
}

static bool take_screenshot_viewport(
      const char *screenshot_dir,
      const char *name_base,
      bool savestate,
      uint32_t runloop_flags,
      bool fullpath,
      bool use_thread,
      unsigned pixel_format_type,
      unsigned frame_max,
      bool want_image, retro_task_callback_t cb, void *user_data)
{
   struct video_viewport vp;
   unsigned output_size;
   video_driver_state_t *video_st = video_state_get_ptr();
   uint8_t *buffer                = NULL;
#if defined(HAVE_RPNG)
   /* A thumbnail is scaled, which HDR rows are not */
   bool native_hdr                = !frame_max && !savestate;
#else
   bool native_hdr                = false;
#endif

   vp.pos                         = VIDEO_POS_PACK(0, 0);
   vp.dims                        = 0;
   vp.full_dims                   = 0;

   video_driver_get_viewport_info(&vp);

   if (!VIDEO_SCALE_W(vp.dims) || !VIDEO_SCALE_H(vp.dims))
      return false;

   /* The task waits for the GPU and not this thread, where the driver can */
   if (     use_thread
         && video_st->poke && video_st->poke->read_viewport_begin)
   {
      video_readback_t readback;
      memset(&readback, 0, sizeof(readback));
      if (video_st->poke->read_viewport_begin(video_st->data, &readback,
               native_hdr))
      {
         if (readback.holds_driver)
            retro_atomic_fetch_add_int(&screenshot_holds_driver, 1);
         if (screenshot_dump(screenshot_dir,
                  name_base,
                  NULL, readback.dims, 0, false, NULL, &readback,
                  savestate, runloop_flags, fullpath, use_thread,
                  RETRO_PIXEL_FORMAT_XRGB8888, NULL, frame_max,
                  want_image, cb, user_data))
            return true;
         readback.release(readback.handle);
         if (readback.holds_driver)
            retro_atomic_fetch_sub_int(&screenshot_holds_driver, 1);
         return false;
      }
   }

   /* Prefer a native HDR read-back when the driver offers one. This path is
    * entirely additive: if read_viewport_hdr is absent or returns false
    * (e.g. not in HDR mode, or the driver has no HDR read-back), we fall
    * straight through to the ordinary 8-bit SDR read_viewport below, so
    * normal screenshots are unaffected. */
   if (native_hdr && video_st->current_video->read_viewport_hdr
         && video_st->current_video->read_viewport_hdr(video_st->data,
               NULL, runloop_flags & RUNLOOP_FLAG_IDLE, NULL))
   {
      struct rpng_hdr_metadata hdr;
      uint16_t *hdr_buffer = (uint16_t*)malloc(VIDEO_SCALE_AREA(vp.dims) * 6);

      memset(&hdr, 0, sizeof(hdr));
      if (hdr_buffer)
      {
         if (video_st->current_video->read_viewport_hdr(
                  video_st->data, hdr_buffer,
                  runloop_flags & RUNLOOP_FLAG_IDLE, &hdr))
         {
            output_size = VIDEO_DRIVER_OUTPUT_DIMS(video_st);
            if (VIDEO_SCALE_W(vp.dims) > VIDEO_SCALE_W(output_size))
               VIDEO_SCALE_PUT_W(vp.dims, VIDEO_SCALE_W(output_size));
            if (VIDEO_SCALE_H(vp.dims) > VIDEO_SCALE_H(output_size))
               VIDEO_SCALE_PUT_H(vp.dims, VIDEO_SCALE_H(output_size));

            /* 48-bit RGB, bottom-up (pitch = width*6, negated top-down
             * inside screenshot_dump_direct like the BGR24 path). */
            if (screenshot_dump(screenshot_dir,
                     name_base,
                     hdr_buffer, vp.dims,
                     VIDEO_SCALE_W(vp.dims) * 6, false, hdr_buffer, NULL,
                     savestate, runloop_flags, fullpath, use_thread,
                     pixel_format_type, &hdr, 0, want_image, cb, user_data))
               return true;
         }
         free(hdr_buffer);
      }

      /* A failed HDR render may have changed the viewport. */
      video_driver_get_viewport_info(&vp);
      if (!VIDEO_SCALE_W(vp.dims) || !VIDEO_SCALE_H(vp.dims))
         return false;
   }

   if (!(buffer = (uint8_t*)malloc(VIDEO_SCALE_AREA(vp.dims) * 3)))
      return false;

   if ((   video_st->current_video->read_viewport
         && video_st->current_video->read_viewport(
            video_st->data, buffer, runloop_flags & RUNLOOP_FLAG_IDLE)))
   {
      /* Limit image to screen size */
      output_size = VIDEO_DRIVER_OUTPUT_DIMS(video_st);
      if (VIDEO_SCALE_W(vp.dims) > VIDEO_SCALE_W(output_size))
         VIDEO_SCALE_PUT_W(vp.dims, VIDEO_SCALE_W(output_size));
      if (VIDEO_SCALE_H(vp.dims) > VIDEO_SCALE_H(output_size))
         VIDEO_SCALE_PUT_H(vp.dims, VIDEO_SCALE_H(output_size));

      /* Data read from viewport is in bottom-up order, suitable for BMP. */
      if (screenshot_dump(screenshot_dir,
               name_base,
               buffer, vp.dims,
               VIDEO_SCALE_W(vp.dims) * 3, true, buffer, NULL,
               savestate, runloop_flags, fullpath, use_thread,
               pixel_format_type, NULL, frame_max, want_image, cb, user_data))
         return true;
   }

   free(buffer);
   return false;
}

/* Read-side callback for take_screenshot_raw: allocate a copy of
 * the cached frame and stash it in this small POD so the caller
 * gets a stable pointer it owns.  The copy is necessary because
 * the screenshot task may run on a worker thread and the
 * cached_frame's lifetime can end (core close, driver reinit) at
 * any point after the callback returns.
 */
struct ss_raw_copy
{
   void    *buffer;
   unsigned dims;
   size_t   pitch;
   unsigned bpp;
   uint8_t  rotation;
};

static void ss_raw_copy_cb(void *userdata,
      const void *data,
      unsigned dims, size_t pitch)
{
   struct ss_raw_copy *out = (struct ss_raw_copy*)userdata;
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   size_t row_bytes, size;

   if (!data || !width || !height || !pitch
         || (out->bpp != 2 && out->bpp != 4))
      return;

   row_bytes = (size_t)width * out->bpp;
   if (     pitch < row_bytes
         || height > (size_t)-1 / row_bytes
         || (height > 1 && pitch > ((size_t)-1 - row_bytes) / (height - 1)))
      return;
   size = (size_t)height * row_bytes;
   if (!(out->buffer = malloc(size)))
      return;

   out->dims   = dims;
   out->pitch  = pitch;
   screenshot_rotate(out->buffer, data, &out->dims, &out->pitch,
         out->bpp, out->rotation);
}

static bool take_screenshot_raw(
      video_driver_state_t *video_st,
      const char *screenshot_dir,
      const char *name_base,
      bool savestate, uint32_t runloop_flags,
      bool fullpath, bool use_thread,
      unsigned pixel_format_type,
      unsigned frame_max,
      bool want_image, retro_task_callback_t cb, void *user_data)
{
   /* Pull a heap-owned copy of the cached frame's pixels via the
    * lifetime-safe callback API.  The screenshot task is deferred
    * onto a worker thread; without copying we'd risk a UAF if the
    * core closes or the driver reinit's between this enqueue and the
    * worker dequeuing it. */
   struct ss_raw_copy copy = { NULL, 0, 0, 0, 0 };
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   switch (pixel_format_type)
   {
      case RETRO_PIXEL_FORMAT_0RGB1555:
      case RETRO_PIXEL_FORMAT_RGB565:
         copy.bpp = 2;
         break;
      case RETRO_PIXEL_FORMAT_XRGB8888:
      case RETRO_PIXEL_FORMAT_XRGB2101010:
      case RETRO_PIXEL_FORMAT_HDR10_2101010:
         copy.bpp = 4;
         break;
      default:
         return false;
   }
   copy.rotation = (uint8_t)runloop_st->system.rotation;
   video_driver_cached_frame_read(&copy, ss_raw_copy_cb);

   if (     !copy.buffer || !VIDEO_SCALE_W(copy.dims)
         || !VIDEO_SCALE_H(copy.dims) || !copy.pitch)
   {
      free(copy.buffer);
      return false;
   }

   /* Negative pitch is needed as screenshot takes bottom-up, but
    * we use top-down. */
   if (screenshot_dump(screenshot_dir,
            name_base,
            (const uint8_t*)copy.buffer
            + (VIDEO_SCALE_H(copy.dims) - 1) * copy.pitch,
            copy.dims,
            (int)(-copy.pitch),
            false,
            copy.buffer, /* the task frees it once written */
            NULL,
            savestate,
            runloop_flags,
            fullpath,
            use_thread,
            pixel_format_type,
            NULL,
            frame_max,
            want_image, cb, user_data))
      return true;

   /* screenshot_dump only takes ownership on success; on failure
    * the copy is still ours to free. */
   free(copy.buffer);
   return false;
}

static bool take_screenshot_choice(
      video_driver_state_t *video_st,
      const char *screenshot_dir,
      const char *name_base,
      bool savestate,
      uint32_t runloop_flags,
      bool has_valid_framebuffer,
      bool fullpath,
      bool use_thread,
      bool supports_vp_read,
      unsigned pixel_format_type,
      unsigned frame_max,
      bool want_image, retro_task_callback_t cb, void *user_data
      )
{
   if (supports_vp_read)
   {
      /* Avoid taking screenshot of GUI overlays. */
      if (video_st->poke && video_st->poke->set_texture_enable)
         video_st->poke->set_texture_enable(video_st->data,
               false, false);
      /* Unless reading draws it, on this thread; with threaded video this
       * is the frame that takes the menu's switch along */
      if (     !(runloop_flags & RUNLOOP_FLAG_IDLE)
            && (  !video_st->poke
               || !video_st->poke->read_viewport_begin
               || VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st)))
         video_driver_cached_frame();
      return take_screenshot_viewport(screenshot_dir,
            name_base, savestate, runloop_flags, fullpath, use_thread,
            pixel_format_type, frame_max, want_image, cb, user_data);
   }

   if (!has_valid_framebuffer)
      return take_screenshot_raw(video_st, screenshot_dir,
            name_base, savestate, runloop_flags, fullpath, use_thread,
            pixel_format_type, frame_max, want_image, cb, user_data);

   return false;
}

bool take_screenshot(
      const char *screenshot_dir,
      const char *name_base,
      bool savestate, bool has_valid_framebuffer,
      bool fullpath, bool use_thread)
{
   return take_screenshot_notify(screenshot_dir, name_base, savestate,
         has_valid_framebuffer, fullpath, use_thread, false, NULL, NULL);
}

static bool take_screenshot_or_frame(
      const char *screenshot_dir,
      const char *name_base,
      bool savestate, bool has_valid_framebuffer,
      bool fullpath, bool use_thread, unsigned frame_max,
      bool want_image, retro_task_callback_t cb, void *user_data)
{
   bool ret                       = false;
   uint32_t runloop_flags         = runloop_get_flags();
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   bool video_gpu_screenshot      = settings->bools.video_gpu_screenshot;
   bool supports_vp_read          = video_st->current_video->read_viewport
         && (video_st->current_video->viewport_info);
   bool prefer_vp_read            = false;
   if (video_st->pix_fmt == RETRO_PIXEL_FORMAT_SCRGB_RGBA16F)
   {
      if (!supports_vp_read)
         return false;
      prefer_vp_read = true;
   }
   if (supports_vp_read)
   {
      /* Use VP read screenshots if it's a HW context core */
      if (video_driver_is_hw_context()
            || video_driver_cached_frame_is_hw_render())
         prefer_vp_read           = true;
      /* or if the driver took back the memory it lent the core: the
       * picture is with the GPU alone */
      else
      {
         bool has_cpu_pixels      = false;
         if (     video_driver_cached_frame_info(NULL, NULL, &has_cpu_pixels)
               && !has_cpu_pixels)
            prefer_vp_read        = true;
      }
      /* nor does a copy of the core's say how bright PQ was meant */
      if (video_st->pix_fmt == RETRO_PIXEL_FORMAT_HDR10_2101010)
         prefer_vp_read           = true;
      /* Avoid GPU screenshots with savestates */
      /* nor with a frame: a software core's own frame needs no read
       * back from the GPU, nor the present a read back asks for */
      if (video_gpu_screenshot && !savestate && !frame_max)
         prefer_vp_read           = true;
   }
   /* No way to infer screenshot directory. */
   if (     !frame_max
         && (!screenshot_dir || !*screenshot_dir)
         && (!name_base || !*name_base))
      return false;
   ret       = take_screenshot_choice(
         video_st,
         screenshot_dir,
         name_base,
         savestate,
         runloop_flags,
         has_valid_framebuffer,
         fullpath,
         use_thread,
         prefer_vp_read,
         video_st->pix_fmt,
         frame_max,
         want_image,
         cb,
         user_data
         );
   if (       (runloop_flags & RUNLOOP_FLAG_PAUSED)
         && (!(runloop_flags & RUNLOOP_FLAG_IDLE)))
         video_driver_cached_frame();
   return ret;
}

bool take_screenshot_notify(
      const char *screenshot_dir,
      const char *name_base,
      bool savestate, bool has_valid_framebuffer,
      bool fullpath, bool use_thread,
      bool want_image, retro_task_callback_t cb, void *user_data)
{
   return take_screenshot_or_frame(screenshot_dir, name_base, savestate,
         has_valid_framebuffer, fullpath, use_thread, 0, want_image, cb, user_data);
}

bool take_frame_notify(unsigned max_width, unsigned max_height,
      retro_task_callback_t cb, void *user_data)
{
#if !defined(HAVE_RPNG)
   /* only the PNG encoder writes into memory */
   (void)max_width;
   (void)max_height;
   (void)cb;
   (void)user_data;
   return false;
#else
   if (!max_width || !max_height || !cb)
      return false;
   return take_screenshot_or_frame(NULL, NULL, false,
         video_driver_cached_frame_is_hw_render(), false, true,
         VIDEO_SCALE_PACK(max_width, max_height), true, cb, user_data);
#endif
}
