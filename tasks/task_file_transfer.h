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

#ifndef TASKS_FILE_TRANSFER_H
#define TASKS_FILE_TRANSFER_H

#include <stdlib.h>
#include <string.h>
#include <retro_inline.h>
#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>

#include <queues/task_queue.h>

#include "../msg_hash.h"

RETRO_BEGIN_DECLS

enum nbio_status_enum
{
   NBIO_STATUS_INIT = 0,
   NBIO_STATUS_TRANSFER,
   NBIO_STATUS_TRANSFER_PARSE,
   NBIO_STATUS_TRANSFER_FINISHED
};

enum nbio_type
{
   NBIO_TYPE_NONE = 0,
   NBIO_TYPE_JPEG,
   NBIO_TYPE_PNG,
   NBIO_TYPE_TGA,
   NBIO_TYPE_BMP,
   NBIO_TYPE_WEBP,
   NBIO_TYPE_WEBM,
   NBIO_TYPE_MP4,
   NBIO_TYPE_OGG,
   NBIO_TYPE_FLAC,
   NBIO_TYPE_MP3,
   NBIO_TYPE_M4A,
   NBIO_TYPE_AC3,
   NBIO_TYPE_LPCM,
   NBIO_TYPE_OPUS,
   NBIO_TYPE_MOD,
   NBIO_TYPE_WAV,
   NBIO_TYPE_GIF,
   NBIO_TYPE_IMAGE_ART,
   NBIO_TYPE_DTS
};

enum nbio_status_flags
{
   NBIO_FLAG_NONE = 0,
   NBIO_FLAG_IMAGE_SUPPORTS_RGBA,
   /* Set by task_push_image_load: nbio->data is a
    * struct nbio_image_handle.  Other nbio users (the audio mixer
    * tasks) hang different structs off nbio->data, so accessors that
    * reach through it must check this first. */
   NBIO_FLAG_IMAGE_TASK,
   /* The artwork parser has resident work; refill only when it needs bytes. */
   NBIO_FLAG_IMAGE_SCAN_READY
};

typedef int (*transfer_cb_t)(void *data, size_t len);

struct data_transfer;

/* Historical name: the task-transfer state, once built around an
 * nbio handle.  Every load now travels a data_transfer prefix spine
 * (filestream/VFS routing, 64-bit lengths, physical pages only as
 * far as the read reaches, a hardware guard behind avail).  The nbio_
 * prefix on this type and its accessors is vestigial: nbio is no
 * longer part of the RetroArch build at all. */
typedef struct nbio_handle
{
   void *data;
   char *path;
   struct data_transfer *xfer;
   transfer_cb_t  cb;

   unsigned status;
   uint32_t status_flags;

   enum nbio_type type;
   bool is_finished;
} nbio_handle_t;

/* Open an image file or archive member for an individual or batched load. */
struct data_transfer *task_image_transfer_open(const char *path);

/* Folders over the transfer for the shared call sites: one contract,
 * whatever the load path underneath. */
const uint8_t *nbio_xfer_ptr(nbio_handle_t *nbio, size_t *len);
/* true while the fill has not yet reached a terminal */
bool nbio_xfer_progress(nbio_handle_t *nbio, size_t *done, size_t *total);
/* the read is over and delivered the whole file */
bool nbio_xfer_complete_ok(nbio_handle_t *nbio);
void nbio_xfer_close(nbio_handle_t *nbio);

typedef struct
{
   void *user_data;
   /* Both strings live in the tail. A NULL sink means the callback
    * receives the body in memory, including after a streaming fallback. */
   const char *path;
   const char *sink_path;
   enum msg_hash_enums enum_idx;
   bool keep_zip;
   uint32_t zip_source;
} file_transfer_t;

/* Both inputs come from bounded path buffers. Once queued the callback
 * owns the record and can release it with a single free(). */
static INLINE file_transfer_t *file_transfer_new(const char *path,
      const char *sink_path)
{
   size_t path_size = strlen(path) + 1;
   size_t sink_size = sink_path ? strlen(sink_path) + 1 : 0;
   file_transfer_t *transfer = (file_transfer_t*)malloc(
         sizeof(*transfer) + path_size + sink_size);
   char *tail;
   if (!transfer)
      return NULL;
   memset(transfer, 0, sizeof(*transfer));
   tail = (char*)(transfer + 1);
   transfer->path = tail;
   memcpy(tail, path, path_size);
   if (sink_size)
   {
      transfer->sink_path = tail + path_size;
      memcpy(tail + path_size, sink_path, sink_size);
   }
   return transfer;
}

/**
 * task_push_http_download_file:
 *
 * Download @url straight to @path, streaming the body to disk as it
 * arrives rather than accumulating it in RAM.  Peak memory is the
 * receive window, not the payload.
 *
 * The completion callback gets status and headers but data == NULL
 * and len == 0; the body is already on disk.  @path is replaced only
 * by a transfer that finished cleanly with a 2xx; otherwise it is left
 * as it was.  The output directory must already exist.
 **/
void *task_push_http_download_file(const char *url, const char *path,
      bool mute, const char *title,
      retro_task_callback_t cb, void *user_data);

/* The same with extra request @headers ("Name: value\r\n" lines), for a
 * server that wants authorization.  An HTTP error response hands its
 * callback the start of its body (up to 4 KB) in data->data, so the
 * server's message can be logged; a successful one hands none. */
void *task_push_http_download_file_with_headers(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      retro_task_callback_t cb, void *user_data);

/* The same for a caller that downloads to a staging file of its own and
 * puts it in place itself (cloud sync): written straight to @path, with
 * no temporary file beside it, and removed if the transfer fails.  A
 * process killed mid-download leaves a partial file there, which the
 * caller's staging has to allow for. */
typedef void (*task_http_tap_t)(void *tap_data, const void *data, size_t len);

/* With a @tap, what is written to the file is handed to it as well, for a
 * caller that would otherwise read the file back: each run of bytes in
 * order, and NULL when the file starts over from its first byte. Called
 * on the thread the task runs on, before the task's callback; what it
 * was handed is the file only if the download then succeeds. */
void *task_push_http_download_staged_file(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data);

/* The same, going on from what an earlier one left at @path, which one
 * that is cut off leaves there again. @etag: the version that is of, NULL
 * or empty when that is not known; another on the server comes whole. What
 * was there is not handed to @tap, unless the file starts over. The caller
 * has to tell by other means that the whole is what it should be. */
void *task_push_http_download_partial_file(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      const char *etag, task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data);

void* task_push_http_transfer_file(const char* url, bool mute, const char* type,
      retro_task_callback_t cb, file_transfer_t* transfer_data);

#ifndef __EMSCRIPTEN__
#ifdef HAVE_ZIP_ASSETS
void *task_push_http_zip_update(const char *url, bool mute, unsigned slot,
      const char *tag, retro_task_callback_t cb, file_transfer_t *transfer);
#endif
void *task_push_http_conditional_file(const char *url, bool mute,
      const char *headers, retro_task_callback_t cb, file_transfer_t *transfer_data);
#endif

RETRO_END_DECLS

#endif
