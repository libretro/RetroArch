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

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <net/net_http.h>
#include <string/stdstring.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <file/archive_mount.h>
#include <net/net_compat.h>
#include <streams/file_stream.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "task_file_transfer.h"
#include "task_http_thumbnail.h"
#include "tasks_internal.h"

/* How long a threaded transfer will wait on its socket before coming
 * back to check whether the task was cancelled. The task queue runs
 * handlers one at a time, so this is also how long every other queued
 * task can be held up behind a transfer with nothing to do - which is
 * why it stays at the millisecond the old fixed sleep cost, rather
 * than being raised to save wakeups. */
#define HTTP_TRANSFER_WAIT_MS 1

enum task_http_output
{
   TASK_HTTP_ATOMIC,
   TASK_HTTP_STAGED,
   TASK_HTTP_THUMBNAIL
};

enum http_status_enum
{
   HTTP_STATUS_CONNECTION_TRANSFER = 0,
   HTTP_STATUS_CONNECTION_TRANSFER_PARSE,
   HTTP_STATUS_TRANSFER
};

struct http_handle
{
   struct http_t *handle;
   struct
   {
      struct http_connection_t *handle;
      transfer_cb_t  cb;
   } connection;
   /* Streaming sink, used by task_push_http_download_file(): the
    * body is written straight to disk as it arrives instead of being
    * accumulated and then written in one go.  NULL for every other
    * entry point.  sink_temp is the file written, renamed over
    * sink_path at the end; NULL when sink_path is written itself.
    * Only thumbnail requests borrow the final name from the parent. */
   RFILE *sink_file;
   const char *sink_path;
   char  *sink_temp;
   /* What is written to the file goes here too, for a caller that asked;
    * see task_http_tap_t. */
   task_http_tap_t tap;
   void  *tap_data;
   /* The caller's request headers for a resume, NULL without any; in
    * the tail storage too. */
   char  *sink_headers;
   /* The start of an error response's body, for the callback: kept
    * from the sink's spans, never written to the file. */
   char  *error_body;
   size_t error_body_len;
   /* Resume of an interrupted sink download (see task_http_resume()).
    * validator is the first response's strong ETag or Last-Modified,
    * borrowed until the first retry. sink_written is the file length
    * so far; attempt_base is where this attempt started writing. */
   union
   {
      const char *borrowed;
      char *owned;
   } validator;
   uint64_t sink_written;
   uint64_t attempt_base;
   uint64_t expected_total;    /* 0: unknown */
   unsigned resumes;
   unsigned fruitless;         /* of those, in a row, with little to show */
   enum http_status_enum status;
   bool error;
   bool headers_accept_err;
   bool allow_not_modified;
   bool sink_failed;
   bool writing_file;          /* response accepted for this attempt */
   bool thumbnail;
   bool error_response;        /* this response is an error, not the file */
   bool watched;               /* task_http_watch() */
   bool keep_partial;          /* a download cut off leaves what it got */
   bool pieced;                /* http_transfer_data_t's */
   bool no_ranges;             /* it was asked for the rest, and sent all */
   /* Full URL in the handle's tail storage. The duplicate finder needs
    * the untruncated key until the task retires, even after sink close. */
   char *connection_url;
   /* The queue keeps the handle alive through the callback. */
   http_transfer_data_t response;
};

typedef struct http_handle http_handle_t;

/* "Download failed." plus, when the transport never got as far as a
 * status, the stage that failed and the library's code for it, so a
 * log line reads "ssl_connect_failed (-0x7780)" instead of "HTTP -1". */
static char *task_http_failure_string(struct http_t *handle)
{
   char buf[128];
   int code                 = 0;
   const char *stage        = handle ? net_http_failure(handle, &code) : NULL;
   size_t _len              = strlcpy_lit(buf, "Download failed", sizeof(buf));

   if (stage)
   {
      _len += strlcpy_lit(buf + _len, ": ", sizeof(buf) - _len);
      _len += strlcpy(buf + _len, stage, sizeof(buf) - _len);
      if (code < 0)
         _len += snprintf(buf + _len, sizeof(buf) - _len, " (-0x%04x)", -code);
      else if (code > 0)
         _len += snprintf(buf + _len, sizeof(buf) - _len, " (%d)", code);
   }
   else if (handle && net_http_status(handle) >= 300)
      _len += snprintf(buf + _len, sizeof(buf) - _len, ": HTTP %d",
            net_http_status(handle));
   strlcpy_lit(buf + _len, ".", sizeof(buf) - _len);
   return strdup(buf);
}

/* Decimal digits at *@v as a uint64_t, *@v left after them; false on
 * none or overflow.  By hand rather than strtoull(), which older MSVC
 * runtimes lack. */
static bool task_http_parse_u64(const char **v, uint64_t *out)
{
   const char *p = *v;
   uint64_t    n = 0;
   if (*p < '0' || *p > '9')
      return false;
   for (; *p >= '0' && *p <= '9'; p++)
   {
      if (n > (UINT64_MAX - 9) / 10)
         return false;
      n = n * 10 + (uint64_t)(*p - '0');
   }
   *v   = p;
   *out = n;
   return true;
}

/* Does "bytes START-END/TOTAL" start at @start? */
static bool task_http_range_starts_at(const char *v, uint64_t start)
{
   uint64_t n;
   if (!v || strncmp(v, "bytes ", 6))
      return false;
   v += 6;
   return task_http_parse_u64(&v, &n) && *v == '-' && n == start;
}

/* What a download to a file keeps of an error response for its
 * callback: the start of the body, enough for a server's error message.
 * Copied out of the receive buffer as it arrives, once, and handed to
 * the callback as is; the rest is drained, so the connection can be
 * reused.  A successful download hands its callback no body at all. */
#define TASK_HTTP_ERROR_BODY_MAX 4096

/* Keep response setup and error-body allocation out of the callback
 * that runs for every buffer of a successful download. */
#if defined(__GNUC__) && (__GNUC__ >= 4)
#define TASK_HTTP_NOINLINE __attribute__((noinline))
#define TASK_HTTP_UNLIKELY(cond) __builtin_expect(!!(cond), 0)
#else
#define TASK_HTTP_NOINLINE
#define TASK_HTTP_UNLIKELY(cond) (cond)
#endif

static TASK_HTTP_NOINLINE void task_http_error_body_append(http_handle_t *http,
      const struct net_http_span *spans, size_t count)
{
   size_t i;
   if (!http->error_body)
   {
      if (!(http->error_body = (char*)malloc(TASK_HTTP_ERROR_BODY_MAX + 1)))
         return;
      http->error_body_len = 0;
   }
   for (i = 0; i < count
         && http->error_body_len < TASK_HTTP_ERROR_BODY_MAX; i++)
   {
      size_t n = spans[i].len;
      if (n > TASK_HTTP_ERROR_BODY_MAX - http->error_body_len)
         n = TASK_HTTP_ERROR_BODY_MAX - http->error_body_len;
      memcpy(http->error_body + http->error_body_len, spans[i].data, n);
      http->error_body_len += n;
   }
   http->error_body[http->error_body_len] = '\0';
}

/* The file is written from its first byte again */
static bool task_http_start_over(http_handle_t *http)
{
   if (     filestream_seek(http->sink_file, 0, RETRO_VFS_SEEK_POSITION_START) != 0
         || filestream_truncate(http->sink_file, 0) != 0)
      return false;
   http->sink_written = http->attempt_base = 0;
   if (http->tap)
      http->tap(http->tap_data, NULL, 0);
   return true;
}

/* The first body bytes of an attempt: decide what the response means for
 * the file.  On the first attempt, note whether a resume will be possible
 * later.  On a resume, a 206 must continue exactly where the file ends;
 * a 200 means the server sent the whole resource again (it ignored the
 * range, or If-Range found it changed), so the file starts over. */
static TASK_HTTP_NOINLINE bool task_http_attempt_begin(http_handle_t *http)
{
   int status = net_http_status(http->handle);

   if (!http->resumes && (status < 200 || status > 299))
   {
      http->error_response = true;
      return true;
   }
   if (!http->resumes)
   {
      /* Of a file that an earlier download left here */
      bool part          = http->attempt_base && status == 206;
      const char *ranges = net_http_header(http->handle, "Accept-Ranges");
      const char *etag   = net_http_header(http->handle, "ETag");
      const char *lm     = net_http_header(http->handle, "Last-Modified");
      const char *len    = net_http_header(http->handle, "Content-Length");
      /* A weak ETag cannot validate a byte range (RFC 9110 13.1.5). */
      const char *v      = (etag && strncmp(etag, "W/", 2)) ? etag : lm;
      /* Nor may a server take a recent date for one (13.1.5 again): not
       * needed where the caller sees to it that the whole is right. */
      if (http->keep_partial && v == lm)
         v = NULL;
      if (part)
      {
         if (!task_http_range_starts_at(
                  net_http_header(http->handle, "Content-Range"),
                  http->attempt_base))
            return false;
      }
      else if (http->attempt_base && !task_http_start_over(http))
         return false;
      if (     (part || (status == 200 && ranges && !strncmp(ranges, "bytes", 5)))
            && v && *v && !strpbrk(v, "\r\n"))
         http->validator.borrowed = v;
      if (len && !task_http_parse_u64(&len, &http->expected_total))
         http->expected_total = 0;
      if (part && http->expected_total)
         http->expected_total += http->attempt_base;
      return true;
   }
   if (status == 206)
      return task_http_range_starts_at(
            net_http_header(http->handle, "Content-Range"),
            http->attempt_base);
   if (status == 200)
   {
      const char *len  = net_http_header(http->handle, "Content-Length");
      const char *etag = net_http_header(http->handle, "ETag");
      char       *own  = http->validator.owned;
      if (!task_http_start_over(http))
         return false;
      http->pieced     = false;
      /* The file is another one now, which any more of it has to be of;
       * or the server does not send the rest of one */
      if (     own && *own == '"' && etag && *etag == '"'
            && !string_is_equal(own, etag) && !strpbrk(etag, "\r\n"))
      {
         if (!(own = strdup(etag)))
            return false;
         free(http->validator.owned);
         http->validator.owned = own;
      }
      else if (own && (!*own || *own == '"'))
         http->no_ranges = true;
      if (!len || !task_http_parse_u64(&len, &http->expected_total))
         http->expected_total = 0;
      return true;
   }
   /* Anything else (416, an error page) is not the rest of this file. */
   return false;
}

/* A missing thumbnail should not create a temporary file. Open it
 * only when a successful response has data, or on an empty success.
 * A resumed request keeps its original file. */
static bool task_http_open_output(http_handle_t *http)
{
   if (http->sink_temp)
   {
      http->sink_file = filestream_open(http->sink_temp,
            RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
      /* Most artwork directories already exist. Only try to create
       * one after an open fails, using the writable temporary name. */
      if (!http->sink_file && http->thumbnail)
      {
         char *slash = find_last_slash(http->sink_temp);
         if (slash && slash > http->sink_temp)
         {
            char sep = *slash;
            bool ok;
            *slash = '\0';
            ok = path_mkdir(http->sink_temp);
            *slash = sep;
            if (!ok)
               return false;
            http->sink_file = filestream_open(http->sink_temp,
                  RETRO_VFS_FILE_ACCESS_WRITE,
                  RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
         }
      }
      if (http->sink_file)
         return true;
      /* A direct write is safe only when there is no file to replace. */
      if (path_presence(http->sink_path) != 0)
         return false;
      http->sink_temp = NULL;
   }

   http->sink_file = filestream_open(http->sink_path,
         RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
   return http->sink_file != NULL;
}

/* Sink callback: append the runs of decoded body bytes to the output
 * file, as net_http received them, with one gathered write: a chunked
 * body's chunks go to the kernel from where they were received,
 * without being slid together first.  Returning false aborts the
 * transfer, which is how a full disk surfaces as a failed download
 * rather than a truncated core. */
static bool task_http_file_sink_spans(void *userdata,
      const struct net_http_span *spans, size_t count, size_t total)
{
   http_handle_t *http = (http_handle_t*)userdata;
   int64_t written;
   if (!http->sink_path || count > NET_HTTP_SINK_SPANS_MAX)
      return false;
   if (!http->writing_file)
   {
      if (!http->error_response && !task_http_attempt_begin(http))
         goto fail;
      if (http->error_response)
      {
         if (!http->thumbnail)
            task_http_error_body_append(http, spans, count);
         return true;
      }
      if (!http->sink_file && !task_http_open_output(http))
         goto fail;
      http->writing_file = true;
   }
   /* The decoder supplies the exact total before releasing its spans. */
   if (TASK_HTTP_UNLIKELY(count != 1))
      written = filestream_writev(http->sink_file, spans, count);
   else
      written = filestream_write(http->sink_file, spans[0].data, (int64_t)total);
   if (TASK_HTTP_UNLIKELY(written != (int64_t)total))
      goto fail;
   http->sink_written += total;
   if (TASK_HTTP_UNLIKELY(http->tap != NULL))
   {
      size_t i;
      for (i = 0; i < count; i++)
         http->tap(http->tap_data, spans[i].data, spans[i].len);
   }
   return true;

fail:
   http->sink_failed = true;
   return false;
}

/* The resumed request's headers, composed once: the range, with a
 * @validator on condition that the file is still that, then the caller's
 * own, which may hold the authorization the server wants. */
static char *task_http_resume_headers(http_handle_t *http,
      const char *validator)
{
   static const char range[]    = "Range: bytes=";
   static const char if_range[] = "\r\nIf-Range: ";
   char   offset[20];
   size_t pos = sizeof(offset);
   uint64_t value = http->sink_written;
   char  *h;
   size_t n;
   size_t v_len = validator ? strlen(validator) : 0;
   size_t h_len = http->sink_headers ? strlen(http->sink_headers) : 0;

   /* Write backwards once so we can size the request exactly. */
   do
   {
      offset[--pos] = (char)('0' + (int)(value % 10));
      value        /= 10;
   } while (value);

   n = sizeof(range) - 1 + (sizeof(offset) - pos) + 1 + sizeof(if_range) - 1
         + v_len + 2 + h_len + 1;
   if (!(h = (char*)malloc(n)))
      return NULL;
   memcpy(h, range, sizeof(range) - 1);
   n = sizeof(range) - 1;
   memcpy(h + n, offset + pos, sizeof(offset) - pos);
   n += sizeof(offset) - pos;
   h[n++] = '-';
   if (v_len)
   {
      memcpy(h + n, if_range, sizeof(if_range) - 1);
      n += sizeof(if_range) - 1;
      memcpy(h + n, validator, v_len);
      n += v_len;
   }
   h[n++] = '\r';
   h[n++] = '\n';
   if (h_len)
      memcpy(h + n, http->sink_headers, h_len);
   h[n + h_len] = '\0';
   return h;
}

/* An interrupted download to a file picks up where it stopped: a new
 * request for the rest, "Range: bytes=N-" with the first response's
 * validator in If-Range, so a resource that changed in between comes
 * back whole (200) instead of being spliced.  Only for a transport
 * failure mid-body - an HTTP error, a full disk or a cancel is final -
 * on a first response that advertised byte ranges and a strong
 * validator; only after progress, and at most three times in a row
 * after little.  Without those, or before any of the body, the whole
 * file is asked for again, once; or the rest, where the caller sees to it
 * that the whole is what it should be, until all of it comes for that. */
#define TASK_HTTP_MAX_RESUMES 3
#define TASK_HTTP_LITTLE      (256 * 1024)

static bool task_http_resume(http_handle_t *http, uint8_t flg)
{
   struct http_connection_t *conn;
   const char *validator;
   char *headers;

   if (     !http->sink_file || http->sink_failed || http->error
         || (flg & RETRO_TASK_FLG_CANCELLED)
         || !http->handle || net_http_status(http->handle) >= 0
         || http->error_response || !http->connection_url)
      return false;

   validator = http->resumes ? http->validator.owned : http->validator.borrowed;
   /* The rest without a condition: "" */
   if (!validator && http->keep_partial && !http->no_ranges && http->sink_written)
      validator = "";
   if (     validator && !http->no_ranges
         && http->sink_written - http->attempt_base >= TASK_HTTP_LITTLE)
      http->fruitless = 0;
   if (http->fruitless++ >= TASK_HTTP_MAX_RESUMES)
      return false;
   if (validator && http->sink_written)
   {
      if (     http->sink_written <= http->attempt_base
            || (http->expected_total && http->sink_written >= http->expected_total))
         return false;
   }
   else
   {
      /* Lost in the body: net_http sees to what is lost before it, and a
       * server that was never there is not asked again */
      const char *stage = net_http_failure(http->handle, NULL);
      if (     http->resumes || !stage
            || (   !string_is_equal(stage, "receive_body_failed")
                && !string_is_equal(stage, "receive_body_stalled")))
         return false;
      validator = NULL;
   }

   if (!(conn = net_http_connection_new(http->connection_url, "GET", NULL)))
      return false;
   if (validator)
      headers = task_http_resume_headers(http, validator);
   else
      headers = strdup(http->sink_headers ? http->sink_headers : "");
   if (!headers)
   {
      net_http_connection_free(conn);
      return false;
   }
   /* Preserve the original If-Range across deletion of the first
    * response. Later partial responses need not repeat it. */
   if (!http->resumes)
   {
      char *copy = validator ? strdup(validator) : NULL;
      if (validator && !copy)
      {
         free(headers);
         net_http_connection_free(conn);
         return false;
      }
      http->validator.owned = copy;
   }
   net_http_connection_take_headers(conn, headers);
   net_http_connection_set_sink_spans_sized(conn, task_http_file_sink_spans, http);
   if (validator && !*validator)
      http->pieced         = true;

   /* A borrowed validator goes with it */
   net_http_delete(http->handle);
   http->handle            = NULL;
   http->connection.handle = conn;
   http->status            = HTTP_STATUS_CONNECTION_TRANSFER;
   http->attempt_base      = http->sink_written;
   http->writing_file      = false;
   http->resumes++;
   return true;
}

/* Close the output file and put it in place if @keep, otherwise
 * remove it, leaving a file already at the path alone.  A partial file
 * left behind would otherwise be indistinguishable from a good one on
 * the next run.  Returns true when the download is in place. */
static bool task_http_sink_close(http_handle_t *http, bool keep)
{
   /* A failed open gives us no file to remove. In particular the
    * caller's staging path may already name a file we could not open. */
   if (!http->sink_file)
      return keep;
   if (filestream_close(http->sink_file) != 0)
      keep = false;
   else if (!keep && http->keep_partial && !http->sink_failed && http->sink_written)
   {
      /* What there is of it goes on another time, unless the server says
       * that there is no such file, or not that much of it */
      int status = http->handle ? net_http_status(http->handle) : -1;
      if (status != 404 && status != 410 && status != 416)
      {
         http->sink_file = NULL;
         http->sink_path = NULL;
         return false;
      }
   }
   http->sink_file = NULL;
   if (http->sink_temp)
   {
      int ret = filestream_finish_atomic_temp(http->sink_path,
            http->sink_temp, keep);
      /* A VFS that cannot rename over a file (Android SAF): the
       * temporary file holds the whole body, so it is copied over. */
      if (ret == 1)
      {
         ret = filestream_copy(http->sink_temp, http->sink_path);
         /* A copy that failed took the old file with it, and then the
          * temporary one may well have its name */
         if (ret && !path_is_valid(http->sink_path))
            ret = filestream_rename(http->sink_temp, http->sink_path);
         filestream_delete(http->sink_temp);
      }
      keep = (ret == 0);
      http->sink_temp = NULL;
   }
   else if (http->sink_path && !keep)
      filestream_delete(http->sink_path);
   http->sink_path = NULL;
   return keep;
}

static int task_http_con_iterate_transfer(http_handle_t *http)
{
   if (!net_http_connection_iterate(http->connection.handle))
      return -1;
   return 0;
}

static int task_http_conn_iterate_transfer_parse(
      http_handle_t *http)
{
   if (net_http_connection_done(http->connection.handle))
   {
      if (http->connection.handle && http->connection.cb)
         http->connection.cb(http, 0);
   }

   net_http_connection_free(http->connection.handle);

   http->connection.handle = NULL;

   return 0;
}

static int cb_http_conn_default(void *data_, size_t len)
{
   http_handle_t *http = (http_handle_t*)data_;

   if (!http)
      return -1;

   /* Set http->error on this path too.  It used to just return -1,
    * and the caller (task_http_conn_iterate_transfer_parse) discards
    * the return value -- so the task advanced to HTTP_STATUS_TRANSFER
    * with a NULL handle, net_http_update(NULL, ...) returned true
    * immediately, and the task finished with neither data nor an
    * error.  Callers saw a clean success with task_data == NULL. */
   if (!network_init())
   {
      http->error = true;
      return -1;
   }

   if (!(http->handle = net_http_new(http->connection.handle)))
   {
      http->error = true;
      return -1;
   }

   return 0;
}

/**
 * task_http_iterate_transfer:
 *
 * Resumes HTTP transfer update.
 *
 * Returns: 0 when finished, -1 when we should continue
 * with the transfer on the next frame.
 **/
static int task_http_iterate_transfer(retro_task_t *task)
{
   http_handle_t *http  = (http_handle_t*)task->state;
   size_t pos  = 0, tot = 0;
   bool update_done     = false;

   /* Driven from a task thread there is nothing to pace this loop, so
    * it used to sleep a millisecond a pass whether or not the peer had
    * answered - paid in full even when the bytes were already there.
    * Waiting on the socket instead costs the same millisecond when
    * nothing arrives and returns the moment something does. The
    * unthreaded queue is paced by the frame and waits for nothing. */
   if (task_queue_is_threaded())
      net_http_wait(http->handle, HTTP_TRANSFER_WAIT_MS);

   /* The socket is drained a read per work item of the shared I/O
    * window, so a transfer moves as much a frame as its share of the
    * window allows, on any link and any cipher speed */
   {
      bool done;
      nbio_budget_t budget;

      task_nbio_slice_open(&budget);
      done = net_http_update_budget(http->handle, &pos, &tot,
            task_nbio_slice_within_budget, &budget);
      task_nbio_slice_close(&budget);
      update_done = done;
   }

   if (!update_done)
   {
      /* A resumed attempt reports its own slice; show the whole file. */
      if (http->attempt_base && http->expected_total)
      {
         pos += (size_t)http->attempt_base;
         tot  = (size_t)http->expected_total;
      }
      if (tot == 0)
         task_set_progress(task, -1);
      else if (pos < (((size_t)-1) / 100))
         /* prefer multiply then divide for more accurate results */
         task_set_progress(task, (signed)(pos * 100 / tot));
      else
         /* but invert the logic if it would cause an overflow */
         task_set_progress(task, MIN((signed)pos / (tot / 100), 100));
      return -1;
   }

   return 0;
}

/* How long a server leaves the user without a word */
#ifndef TASK_HTTP_QUIET_MS
#define TASK_HTTP_QUIET_MS 10000
#endif

/* Set on the thread that drives the transfers */
static retro_atomic_int_t task_http_watch_quiet;

static void task_http_transfer_handler(retro_task_t *task)
{
   http_transfer_data_t *data = NULL;
   http_handle_t        *http = (http_handle_t*)task->state;
   uint8_t flg                = task_get_flags(task);
   bool more;

   if ((flg & RETRO_TASK_FLG_CANCELLED) > 0 || http->error)
      goto task_finished;

   /* Nothing in taking the URL apart waits, so it does not take a run -
    * a frame, without threads - of its own */
   switch (http->status)
   {
      case HTTP_STATUS_CONNECTION_TRANSFER:
         if (task_http_con_iterate_transfer(http))
            break;
         http->status = HTTP_STATUS_CONNECTION_TRANSFER_PARSE;
         /* fall-through */
      case HTTP_STATUS_CONNECTION_TRANSFER_PARSE:
         task_http_conn_iterate_transfer_parse(http);
         http->status = HTTP_STATUS_TRANSFER;
         if (http->error)
            break;
         /* fall-through */
      case HTTP_STATUS_TRANSFER:
         more = task_http_iterate_transfer(task);
         if (http->watched)
            retro_atomic_store_release_int(&task_http_watch_quiet,
                  net_http_quiet(http->handle, TASK_HTTP_QUIET_MS));
         if (!more)
         {
            if (task_http_resume(http, flg))
               break;
            goto task_finished;
         }
         break;
      default:
         break;
   }

   if (http->error)
      goto task_finished;

   return;
task_finished:
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);

   if (http->sink_path)
   {
      /* Keep the file only on a clean, non-cancelled 2xx. */
      bool ok = http->handle
             && !http->error
             && !http->sink_failed
             && !net_http_error(http->handle)
             && ((flg & RETRO_TASK_FLG_CANCELLED) == 0);
      if (ok && !http->sink_file && !task_http_open_output(http))
      {
         http->sink_failed = true;
         ok = false;
      }
      if (!task_http_sink_close(http, ok) && !task_get_error(task))
      {
         if ((flg & RETRO_TASK_FLG_CANCELLED) > 0)
            task_set_error(task,
                  strldup("Task cancelled.", sizeof("Task cancelled.")));
         else if (http->sink_failed && http->sink_temp && !http->writing_file)
            task_set_error(task, strldup(TASK_HTTP_ERR_TEMP,
                     sizeof(TASK_HTTP_ERR_TEMP)));
         else if (ok || http->sink_failed)
            task_set_error(task, strldup(TASK_HTTP_ERR_WRITE,
                     sizeof(TASK_HTTP_ERR_WRITE)));
         else
            task_set_error(task, task_http_failure_string(http->handle));
      }
   }

   if (http->handle)
   {
      size_t _len = 0;
      char   *tmp = NULL;

      /* The thumbnail callback only reads the status. Leave any body
       * and headers with the transport for release before retirement. */
      if (!http->thumbnail)
      {
         tmp = (char*)net_http_data(http->handle, &_len, false);
         if (!tmp)
            tmp = (char*)net_http_data(http->handle, &_len, true);
      }
      /* An HTTP error response to a download: its start, for the
       * callback to log, handed over as kept */
      if (!tmp && http->error_body && http->error_body_len)
      {
         tmp              = http->error_body;
         _len             = http->error_body_len;
         http->error_body = NULL;
      }

      if ((flg & RETRO_TASK_FLG_CANCELLED) > 0)
      {
         if (tmp)
            free(tmp);

         if (!task_get_error(task))
            task_set_error(task,
                  strldup("Task cancelled.", sizeof("Task cancelled.")));
      }
      else
      {
         data          = &http->response;
         data->data    = tmp;
         data->len     = _len;
         data->headers = http->thumbnail ? NULL
               : net_http_headers_take(http->handle, http->headers_accept_err);
         data->status  = net_http_status(http->handle);
         data->lost    = data->status < 0 && net_http_lost(http->handle);
         data->silent  = data->status < 0 && net_http_silent(http->handle);
         data->pieced  = http->pieced;
         /* A resumed download that completed delivered the whole
          * file; callers expect the status of a whole response. */
         if ((http->resumes || http->attempt_base) && data->status == 206)
            data->status = 200;

         task_set_data(task, data);

         /* RETRO_TASK_FLG_MUTE must not gate this.  MUTE suppresses
          * the on-screen notification only, in
          * task_queue_push_progress(); task->error is a separate
          * channel handed to the callback unconditionally.  Gating
          * it here quietened nothing and deleted the only failure
          * signal muted transfers had -- and muted is the common
          * case for internal traffic.  task_core_updater.c's list
          * callback computes `data && (!err || !*err)`, which a
          * failed DNS lookup satisfied, so an unreachable host
          * looked like a successfully downloaded empty core list. */
         /* A failed download to a file already set the error when
          * its sink was closed; setting it again leaked that one. */
         if (net_http_error(http->handle) && !task_get_error(task)
               && !(http->allow_not_modified && data->status == 304))
            task_set_error(task, task_http_failure_string(http->handle));
      }
      net_http_delete(http->handle);
   }
   else if (http->error && !task_get_error(task))
      task_set_error(task, strldup("Internal error.",
               sizeof("Internal error.")));
   free(http->error_body);
   http->error_body = NULL;

   /* Deliberately NOT freeing `http` here.
    *
    * task->state stays live until the task queue retires the task,
    * because a task remains *findable* long after its handler has
    * finished: retro_task_threaded_find() scans the running, finished
    * AND retiring lists, and task_http_finder() dereferences
    * task->state on every candidate it is handed.  Freeing the handle
    * at FINISHED time left task->state dangling for the whole window
    * between the last handler tick and full retirement -- many frames
    * -- so any concurrent push racing a finishing download read freed
    * memory.
    *
    * It went unnoticed while connection_url was an inline array,
    * since reading a freed-but-still-mapped char[] usually yields
    * stale bytes and strcmp() survives.  Once connection_url became a
    * pointer, the same read picked up the freed chunk's tombstone and
    * strcmp() dereferenced it: a hard SIGSEGV inside task_http_finder.
    *
    * The teardown now happens in task_http_transfer_cleanup(), which
    * the queue calls during retirement. */
   http->handle = NULL;
}

static void task_http_transfer_cleanup(retro_task_t *task)
{
   http_transfer_data_t* data = (http_transfer_data_t*)task_get_data(task);
   http_handle_t        *http = (http_handle_t*)task->state;

   if (data)
   {
      free(data->headers);
      if (data->data)
         free(data->data);
   }

   /* Release the handle here rather than in the handler; see the note
    * at the end of task_http_transfer_handler().  task->state is
    * cleared first so that a finder which somehow still reaches this
    * task sees no state rather than a stale pointer. */
   if (http)
   {
      task->state = NULL;
      /* Normally a no-op: the handler already closed the sink with
       * the correct keep/discard decision and NULLed both fields.
       * `false` covers the path where the handler never ran, where
       * a partial file must not be left behind. */
      task_http_sink_close(http, false);
      /* Cancelled before the connection was turned into a transfer -
       * including a resume's fresh connection. */
      if (http->connection.handle)
         net_http_connection_free(http->connection.handle);
      if (http->resumes)
         free(http->validator.owned);
      free(http->error_body);
   }
}

/* A finished transfer is no longer in flight, though it stays in the
 * queue until its callback has run: a GET retried from that callback
 * (the achievement badge downloader's, after a network error) was
 * refused as its own duplicate, and the retry never happened. */
static bool task_http_finder(retro_task_t *task, void *user_data)
{
   http_handle_t *http = NULL;
   if (     task && (task->handler == task_http_transfer_handler) && user_data
         && !(task_get_flags(task) & RETRO_TASK_FLG_FINISHED))
      if ((http = (http_handle_t*)task->state))
         return http->connection_url
             && string_is_equal(http->connection_url, (const char*)user_data);
   return false;
}

/* Store the request and its strings directly after the task.
 * The queue owns the title separately. */
static retro_task_t *task_http_alloc(const char *url,
      const char *path, const char *headers, enum task_http_output output)
{
   retro_task_t *task;
   http_handle_t *http;
   size_t url_size = strlen(url) + 1;
   size_t path_size = path ? strlen(path) + 1 : 0;
   size_t copy_size = output == TASK_HTTP_THUMBNAIL ? 0 : path_size;
   size_t headers_size = headers ? strlen(headers) + 1 : 0;
   size_t size = sizeof(*http);
   size_t temp_size = 0;

   if (url_size > SIZE_MAX - size)
      return NULL;
   size += url_size;
   if (copy_size > SIZE_MAX - size)
      return NULL;
   size += copy_size;
   if (headers_size > SIZE_MAX - size)
      return NULL;
   size += headers_size;
   if (path && output != TASK_HTTP_STAGED)
   {
      if (size > SIZE_MAX - (sizeof(".tmp") - 1)
            || path_size > SIZE_MAX - size - (sizeof(".tmp") - 1))
         return NULL;
      temp_size = path_size + sizeof(".tmp") - 1;
   }
   if (!(task = task_init_with_state(size + temp_size)))
      return NULL;
   http = (http_handle_t*)task->state;
   memset(http, 0, sizeof(*http));
   http->connection_url = (char*)(http + 1);
   memcpy(http->connection_url, url, url_size);
   if (headers)
   {
      http->sink_headers = (char*)task->state + size - headers_size;
      memcpy(http->sink_headers, headers, headers_size);
   }
   if (path)
   {
      http->thumbnail = output == TASK_HTTP_THUMBNAIL;
      if (copy_size)
      {
         char *copy = http->connection_url + url_size;
         memcpy(copy, path, copy_size);
         path = copy;
      }
      http->sink_path = path;
      if (temp_size && filestream_atomic_temp_name(
               (char*)task->state + size, temp_size, path))
         http->sink_temp = (char*)task->state + size;
   }
   return task;
}

/* What an earlier download left at the sink's path is gone on with, less
 * its last few KiB, which may never have been written: the request on
 * @conn is for the rest. False when there is nothing of use, and the
 * file is to be opened as any. */
#define TASK_HTTP_PARTIAL_LESS 4096
static bool task_http_open_partial(http_handle_t *http,
      struct http_connection_t *conn, const char *validator)
{
   char    *headers;
   int64_t  len;

   http->keep_partial = true;
   if (     !path_is_valid(http->sink_path)
         || !(http->sink_file = filestream_open(http->sink_path,
                  RETRO_VFS_FILE_ACCESS_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;
   len = filestream_get_size(http->sink_file) - TASK_HTTP_PARTIAL_LESS;
   if (     len > 0
         && filestream_truncate(http->sink_file, len) == 0
         && filestream_seek(http->sink_file, len, RETRO_VFS_SEEK_POSITION_START) == 0)
   {
      http->sink_written = http->attempt_base = (uint64_t)len;
      if ((headers = task_http_resume_headers(http, validator)))
      {
         net_http_connection_take_headers(conn, headers);
         return true;
      }
      http->sink_written = http->attempt_base = 0;
   }
   filestream_close(http->sink_file);
   http->sink_file = NULL;
   return false;
}

/* Keep the shared setup out of the individual GET and POST wrappers. */
static char               task_http_watch_host[256];

/* The name in @url, of *@len; without a user's, and with a port */
static const char *task_http_host(const char *url, size_t *len)
{
   const char *at;
   const char *s = strstr(url, "://");
   s             = s ? s + 3 : url;
   *len          = strcspn(s, "/?#");
   while ((at = (const char*)memchr(s, '@', *len)))
   {
      *len      -= at + 1 - s;
      s          = at + 1;
   }
   return s;
}

void task_http_watch(const char *url)
{
   size_t      len = 0;
   const char *s   = url ? task_http_host(url, &len) : NULL;
   if (len >= sizeof(task_http_watch_host))
      len = 0;
   if (len)
      memcpy(task_http_watch_host, s, len);
   task_http_watch_host[len] = '\0';
   retro_atomic_store_release_int(&task_http_watch_quiet, 0);
}

bool task_http_quiet(void)
{
   return retro_atomic_load_acquire_int(&task_http_watch_quiet) != 0;
}

static bool task_http_is_watched(const char *url)
{
   size_t      n, len;
   const char *s;
   if (!(n = strlen(task_http_watch_host)))
      return false;
   s = task_http_host(url, &len);
   return len >= n && !memcmp(s + len - n, task_http_watch_host, n);
}

static TASK_HTTP_NOINLINE void *task_push_http_transfer_generic_titled(
      struct http_connection_t *conn,
      const char *url, bool mute, bool headers_accept_err,
      const char *title, const char *sink_path,
      const char *sink_headers, enum task_http_output output,
      bool allow_not_modified, const char *partial,
      task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   retro_task_t  *t        = NULL;
   http_handle_t *http     = NULL;
   const char    *method   = NULL;

   if (!conn)
      return NULL;

   method = net_http_connection_method(conn);

   /* net_http_connection_new() permits a NULL method, so
    * net_http_connection_method() may legitimately return NULL here.
    * Treat that as a hard error: we cannot dispatch a request without
    * a method, and the GET fast-path below would deref NULL. */
   if (!method)
      goto error;

   /* POST requests usually mutate the server, so assume multiple calls are
    * intended, even if they're duplicated. Additionally, they may differ
    * only by the POST data, and task_http_finder doesn't look at that, so
    * unique requests could be misclassified as duplicates.
    */
   if (string_is_equal(method, "GET"))
   {
      task_finder_data_t find_data;
      find_data.func     = task_http_finder;
      find_data.userdata = (void*)url;

      /* Concurrent download of the same file is not allowed */
      if (task_queue_find(&find_data))
      {
         net_http_connection_free(conn);
         return NULL;
      }
   }

   if (!(t = task_http_alloc(url, sink_path, sink_headers,
               output)))
      goto error;
   http = (http_handle_t*)t->state;

   http->connection.handle  = conn;
   http->connection.cb      = &cb_http_conn_default;
   http->status             = HTTP_STATUS_CONNECTION_TRANSFER;
   http->headers_accept_err = headers_accept_err;
   http->allow_not_modified = allow_not_modified;
   http->tap                = tap;
   http->tap_data           = tap_data;
   http->watched            = task_http_is_watched(url);

   /* Arm the sink before net_http_new() consumes the connection. */
   if (sink_path)
   {
      /* A caller-owned staging file is still opened synchronously. */
      if (!partial || !task_http_open_partial(http, conn, partial))
      {
         if (!http->sink_temp && !task_http_open_output(http))
            goto error;
         if (partial && tap)
            tap(tap_data, NULL, 0);
      }
      net_http_connection_set_sink_spans_sized(conn,
            task_http_file_sink_spans, http);
   }

   t->handler              = task_http_transfer_handler;
   t->callback             = cb;
   t->progress_cb          = task_window_progress_cb;
   t->cleanup              = task_http_transfer_cleanup;
   t->user_data            = user_data;
   t->progress             = -1;
   t->flags               |=  RETRO_TASK_FLG_ALTERNATIVE_LOOK;
   if (mute)
      t->flags            |=  RETRO_TASK_FLG_MUTE;
   else
      t->flags            &= ~RETRO_TASK_FLG_MUTE;

   /* Set t->title BEFORE task_queue_push().  Once the task is on the
    * queue it can be picked up, run, finished, and freed by a worker
    * thread before this function returns; any later write to t->* is
    * a use-after-free.  This bit callers like task_push_http_transfer_file()
    * which previously assigned t->title after the push -- if a download
    * failed instantly (DNS failure, ENETUNREACH, cancelled task) the
    * worker could finalise and free t before t->title was written,
    * giving glibc a stale pointer to free or strdup later. */
   if (title)
      t->title             = strdup(title);

   task_queue_push(t);

   return t;

error:
   if (conn)
      net_http_connection_free(conn);
   if (http)
   {
      task_http_sink_close(http, false);
      free(t);
   }

   return NULL;
}

static void *task_push_http_transfer_generic(
      struct http_connection_t *conn,
      const char *url, bool mute, bool headers_accept_err,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic_titled(
         conn, url, mute, headers_accept_err, NULL, NULL, NULL, TASK_HTTP_ATOMIC, false,
         NULL, NULL, NULL, cb, user_data);
}

void* task_push_http_transfer(const char *url, bool mute,
      const char *type,
      retro_task_callback_t cb, void *user_data)
{
   if (url && *url)
      return task_push_http_transfer_generic(
            net_http_connection_new(url, type ? type : "GET", NULL),
            url, mute, false, cb, user_data);
   return NULL;
}

void *task_push_http_transfer_no_redirect(const char *url,
      const char *method, const char *data, const char *headers, bool mute,
      retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t *conn;

   if (!url || !*url || !method)
      return NULL;

   if (!(conn = net_http_connection_new(url, method, data)))
      return NULL;

   if (headers)
      net_http_connection_set_headers(conn, headers);
   net_http_connection_set_redirects(conn, false);

   return task_push_http_transfer_generic(conn, url, mute, false,
         cb, user_data);
}

/* "Destination: @dest" ahead of @headers, composed once */
static bool task_http_take_destination(struct http_connection_t *conn,
      const char *dest, const char *headers)
{
   size_t d_len = strlen(dest);
   size_t h_len = headers ? strlen(headers) : 0;
   size_t _len  = STRLEN_CONST("Overwrite: F\r\nDestination: ");
   char  *h     = (char*)malloc(_len + d_len + 2 + h_len + 1);

   if (!h)
      return false;
   memcpy(h, "Overwrite: F\r\nDestination: ", _len);
   memcpy(h + _len, dest, d_len);
   _len      += d_len;
   h[_len++]  = '\r';
   h[_len++]  = '\n';
   memcpy(h + _len, headers ? headers : "", h_len + 1);
   net_http_connection_take_headers(conn, h);
   return true;
}

void *task_push_webdav_stat(const char *url, bool mute, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t *conn;

   if (!url || !*url)
      return NULL;

   if (!(conn = net_http_connection_new(url, "OPTIONS", NULL)))
      return NULL;

   if (headers)
      net_http_connection_set_headers(conn, headers);

   return task_push_http_transfer_generic(conn, url, mute, false, cb, user_data);
}

void* task_push_webdav_mkdir(const char *url, bool mute,
      const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t *conn;

   if (!url || !*url)
      return NULL;

   if (!(conn = net_http_connection_new(url, "MKCOL", NULL)))
      return NULL;

   if (headers)
      net_http_connection_set_headers(conn, headers);

   return task_push_http_transfer_generic(conn, url, mute, false, cb, user_data);
}

void* task_push_webdav_put_stream(const char *url,
      net_http_source_t source, net_http_source_rewind_t rewind,
      void *source_data, size_t len, bool mute,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t *conn;

   if (!url || !*url || !source)
      return NULL;

   if (!(conn = net_http_connection_new(url, "PUT", NULL)))
      return NULL;

   if (headers)
      net_http_connection_set_headers(conn, headers);

   net_http_connection_set_content_source(conn, NULL, len,
         source, rewind, source_data);

   return task_push_http_transfer_generic(conn, url, mute, false, cb, user_data);
}

void* task_push_webdav_delete(const char *url, bool mute,
      const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t *conn;

   if (!url || !*url)
      return NULL;

   if (!(conn = net_http_connection_new(url, "DELETE", NULL)))
      return NULL;

   if (headers)
      net_http_connection_set_headers(conn, headers);

   return task_push_http_transfer_generic(conn, url, mute, false, cb, user_data);
}

/* MOVE and COPY (RFC 4918 9.8, 9.9): the target in a Destination
 * header, ahead of any caller headers. */
static void *task_push_webdav_to_destination(const char *url,
      const char *method, const char *dest, bool mute, const char *headers,
      retro_task_callback_t cb, void *userdata)
{
   struct http_connection_t *conn;

   if (!url || !*url)
      return NULL;

   if (!(conn = net_http_connection_new(url, method, NULL)))
      return NULL;

   if (!task_http_take_destination(conn, dest, headers))
   {
      net_http_connection_free(conn);
      return NULL;
   }

   return task_push_http_transfer_generic(conn, url, mute, false, cb, userdata);
}

void *task_push_webdav_move(const char *url,
      const char *dest, bool mute, const char *headers,
      retro_task_callback_t cb, void *userdata)
{
   return task_push_webdav_to_destination(url, "MOVE", dest, mute,
         headers, cb, userdata);
}

void *task_push_webdav_copy(const char *url,
      const char *dest, bool mute, const char *headers,
      retro_task_callback_t cb, void *userdata)
{
   return task_push_webdav_to_destination(url, "COPY", dest, mute,
         headers, cb, userdata);
}

static void *task_push_http_conditional_sink(const char *url, bool mute,
      net_http_sink_t sink, void *sink_data,
      const char *headers, retro_task_callback_t cb, file_transfer_t *transfer_data)
{
   struct http_connection_t *conn;
   size_t _len;
   const char *s               = NULL;
   char tmp[NAME_MAX_LENGTH]   = "";

   if (!url || !*url)
      return NULL;

   /* Build the task title BEFORE pushing to the queue.  See the
    * comment in task_push_http_transfer_generic_titled() -- writing
    * t->title after the push is a use-after-free if the worker
    * picks up and finalises the task before the write lands. */
   if (transfer_data)
      s        = transfer_data->path;
   else
      s        = url;
   _len = 0;
   strlcpy_append(tmp, sizeof(tmp), &_len,
         msg_hash_to_str(MSG_DOWNLOADING));
   strlcpy_append(tmp, sizeof(tmp), &_len, ": ");

   if (string_ends_with_size(s, ".index",
            strlen(s), STRLEN_CONST(".index")))
      s       = msg_hash_to_str(MSG_INDEX_FILE);

   strlcpy_append(tmp, sizeof(tmp), &_len, s);

   if (!(conn = net_http_connection_new(url, "GET", NULL)))
      return NULL;
   if (headers)
      net_http_connection_set_headers(conn, headers);
   if (sink)
      net_http_connection_set_range_sink(conn, sink, sink_data);
   return task_push_http_transfer_generic_titled(conn,
         url, mute, false, tmp, NULL, NULL, TASK_HTTP_ATOMIC, headers != NULL,
         NULL, NULL, NULL, cb, transfer_data);
}

void *task_push_http_conditional_file(const char *url, bool mute,
      const char *headers, retro_task_callback_t cb, file_transfer_t *transfer_data)
{
   return task_push_http_conditional_sink(url, mute, NULL, NULL,
         headers, cb, transfer_data);
}

void* task_push_http_transfer_file(const char* url, bool mute,
      const char* type,
      retro_task_callback_t cb, file_transfer_t* transfer_data)
{
   /* Some callers rely on type being ignored. */
   return task_push_http_conditional_file(url, mute, NULL, cb, transfer_data);
}

#ifdef HAVE_ASSET_MOUNTS
/* One task per request. The completion callback transfers the plan to
 * the next request or returns one complete body to the updater. */
typedef struct
{
   char etag[128];
   unsigned slot;
   unsigned index;
   size_t suffix;
   bool mute;
   retro_task_callback_t complete;
   file_archive_plan_t plan;
   size_t received;
   bool overflow;
} zip_http_t;

/* The plan is private until every range has passed validation. Only
 * one request owns it at a time. Never hand an interior pointer to
 * HTTP cleanup, which frees an ordinary buffered body. */
static bool task_zip_range_sink(void *userdata, const void *bytes, size_t len)
{
   zip_http_t *z = (zip_http_t*)userdata;
   const file_archive_range_t *r = z->plan.ranges + z->index;
   if (z->overflow || len > r->end - r->start - z->received)
   {
      /* Reject the response at completion and retry the whole file. */
      z->overflow = true;
      return true;
   }
   if (len)
      memcpy(z->plan.bytes + r->start + z->received, bytes, len);
   z->received += len;
   return true;
}

static bool task_zip_accept_range(zip_http_t *z, http_transfer_data_t *data)
{
   uint64_t start, last, total;
   const char *p = net_http_header_value(data->headers, "Content-Range");
   const char *tag = net_http_header_value(data->headers, "ETag");
   size_t len = z->plan.bytes ? z->received : data->len;
   if (z->overflow || (!z->plan.bytes && !data->data)
         || !p || strncmp(p, "bytes ", 6)
         || !file_archive_valid_tag(tag) || strlen(tag) >= sizeof(z->etag))
      return false;
   p += 6;
   if (!task_http_parse_u64(&p, &start) || *p++ != '-'
         || !task_http_parse_u64(&p, &last) || *p++ != '/'
         || !task_http_parse_u64(&p, &total) || *p || start > last
         || last >= total || total > SIZE_MAX || last - start + 1 != len)
      return false;
   if (!z->plan.bytes)
   {
      if (last + 1 != total || data->len != z->suffix)
         return false;
      strlcpy(z->etag, tag, sizeof(z->etag));
      return file_archive_plan(z->slot, (const uint8_t*)data->data,
            data->len, (size_t)total, &z->plan);
   }
   else
   {
      const file_archive_range_t *r = z->plan.ranges + z->index;
      if (strcmp(z->etag, tag) || z->plan.length != total
            || start != r->start || last + 1 != r->end)
         return false;
      z->received = 0;
      z->index++;
      return true;
   }
}

static void task_zip_response(retro_task_t *task, void *raw,
      void *userdata, const char *err)
{
   file_transfer_t *transfer = (file_transfer_t*)userdata;
   zip_http_t *z = (zip_http_t*)transfer->user_data;
   http_transfer_data_t *data = (http_transfer_data_t*)raw;
   /* The current handle outlives this callback. Each follow-up
    * copies the URL in task_http_alloc() before it is queued. */
   const http_handle_t *http = (const http_handle_t*)task->state;
   retro_task_callback_t complete = z->complete;
   bool retry = false;

   if (data && !err && data->status == 206)
   {
      if (!task_zip_accept_range(z, data))
         retry = true;
      else if (z->index < z->plan.count)
      {
         char headers[256];
         const file_archive_range_t *r = z->plan.ranges + z->index;
         snprintf(headers, sizeof(headers),
               "Range: bytes=%u-%u\r\nIf-Range: %s\r\n",
               (unsigned)r->start, (unsigned)(r->end - 1), z->etag);
         if (r->start < r->end && r->end <= z->plan.length
               && task_push_http_conditional_sink(http->connection_url, z->mute,
                  task_zip_range_sink, z, headers,
                  task_zip_response, transfer))
            return;
         err = "Could not queue ZIP range.";
      }
      else
      {
         free(data->data);
         data->data = (char*)z->plan.bytes;
         data->len = z->plan.length;
         data->status = 200;
         z->plan.bytes = NULL;
      }
   }
   else if (data && (data->status == 416 ||
            (data->status == 304 && z->plan.bytes)))
      retry = true;

   /* A 200 in response to If-Range already contains the replacement.
    * Never combine partial bodies after an inconsistent validator. */
   transfer->user_data = NULL;
   free(z->plan.bytes);
   if (retry && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      if (task_push_http_transfer_file(http->connection_url, z->mute,
               NULL, complete, transfer))
         complete = NULL;
      else
         err = "Could not queue full ZIP download.";
   }
   free(z);
   if (complete)
      complete(task, raw, transfer, err);
}

void *task_push_http_zip_update(const char *url, bool mute, unsigned slot,
      const char *tag, retro_task_callback_t cb, file_transfer_t *transfer)
{
   char headers[256];
   zip_http_t *z;
   size_t suffix = file_archive_tail_size(slot);
   if (!file_archive_valid_tag(tag) || strlen(tag) >= 128)
      return task_push_http_transfer_file(url, mute, NULL, cb, transfer);
   if (suffix && !transfer->user_data && (z = (zip_http_t*)calloc(1, sizeof(*z))))
   {
      void *t;
      z->slot = slot;
      z->suffix = suffix;
      z->mute = mute;
      z->complete = cb;
      transfer->user_data = z;
      snprintf(headers, sizeof(headers),
            "If-None-Match: %s\r\nRange: bytes=-%u\r\n", tag, (unsigned)suffix);
      t = task_push_http_conditional_file(url, mute, headers,
            task_zip_response, transfer);
      if (t)
         return t;
      transfer->user_data = NULL;
      free(z);
   }
   snprintf(headers, sizeof(headers), "If-None-Match: %s\r\n", tag);
   return task_push_http_conditional_file(url, mute, headers, cb, transfer);
}
#endif


void* task_push_http_transfer_with_user_agent(const char *url, bool mute,
   const char *type, const char *user_agent,
   retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t *conn;

   if (!url || !*url)
      return NULL;

   if (!(conn = net_http_connection_new(url, type ? type : "GET", NULL)))
      return NULL;

   if (user_agent)
      net_http_connection_set_user_agent(conn, user_agent);

   return task_push_http_transfer_generic(conn, url, mute, false, cb, user_data);
}

void* task_push_http_transfer_with_headers(const char *url, bool mute,
   const char *type, const char *headers,
   retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t *conn;

   if (!url || !*url)
      return NULL;

   if (!(conn = net_http_connection_new(url, type ? type : "GET", NULL)))
      return NULL;

   if (headers)
      net_http_connection_set_headers(conn, headers);

   return task_push_http_transfer_generic(conn, url, mute, false, cb, user_data);
}

void *task_push_http_post_transfer_owned(const char *url, char *body,
      size_t len, bool mute, retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic(
         net_http_connection_new_owned(url, "POST", body, len),
         url, mute, false, cb, user_data);
}

void* task_push_http_post_transfer(const char *url,
      const char *post_data, bool mute,
      const char *type, retro_task_callback_t cb, void *user_data)
{
   if (url && *url)
      return task_push_http_transfer_generic(
            net_http_connection_new(url, type ? type : "POST", post_data),
            url, mute, false, cb, user_data);
   return NULL;
}

void* task_push_http_post_transfer_with_user_agent(const char *url,
   const char *post_data, bool mute,
   const char *type, const char *user_agent,
   retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t* conn;

   if (!url || !*url)
      return NULL;

   if (!(conn = net_http_connection_new(url, type ? type : "POST", post_data)))
      return NULL;

   if (user_agent)
      net_http_connection_set_user_agent(conn, user_agent);

   return task_push_http_transfer_generic(conn, url, mute, false, cb, user_data);
}

void* task_push_http_post_transfer_with_headers(const char *url,
   const char *post_data, bool mute,
   const char *type, const char *headers,
   retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t* conn;

   if (!url || !*url)
      return NULL;

   if (!(conn = net_http_connection_new(url, type ? type : "POST", post_data)))
      return NULL;

   if (headers)
      net_http_connection_set_headers(conn, headers);

   return task_push_http_transfer_generic(conn, url, mute, false, cb, user_data);
}

void *task_push_http_transfer_with_content(const char *url,
      const char *method, const void *content, size_t content_len,
      const char *content_type, bool mute, bool headers_accept_err,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t *conn;

   if (!url || !*url)
      return NULL;

   if (!(conn = net_http_connection_new(url, method, NULL)))
      return NULL;

   if (content && content_len)
      net_http_connection_set_content(conn, content_type,
            content_len, content);

   if (headers)
      net_http_connection_set_headers(conn, headers);

   return task_push_http_transfer_generic(conn, url, mute,
         headers_accept_err, cb, user_data);
}

void *task_push_http_transfer_with_source(const char *url,
      const char *method, net_http_source_t source,
      net_http_source_rewind_t rewind, void *source_data, size_t len,
      const char *content_type, bool mute, bool headers_accept_err,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t *conn;

   if (!url || !*url || !source)
      return NULL;

   if (!(conn = net_http_connection_new(url, method, NULL)))
      return NULL;

   net_http_connection_set_content_source(conn, content_type, len,
         source, rewind, source_data);

   if (headers)
      net_http_connection_set_headers(conn, headers);

   return task_push_http_transfer_generic(conn, url, mute,
         headers_accept_err, cb, user_data);
}

/**
 * task_push_http_download_file:
 *
 * Download @url straight to @path, streaming the body to disk as it
 * arrives instead of accumulating it in RAM and writing once at the
 * end.  Peak memory is the receive window rather than the payload,
 * which for core and asset downloads is the difference between tens
 * of kilobytes and up to NET_HTTP_MAX_CONTENT_LENGTH.
 *
 * The completion callback receives an http_transfer_data_t with
 * status and headers populated but data == NULL and len == 0 -- the
 * body is already on disk.  The body goes to a temporary file beside
 * @path, which replaces @path only once the transfer has finished
 * cleanly with a 2xx; otherwise it is removed and @path is left as
 * it was.
 *
 * The output directory must exist; this does not create it.
 **/
void *task_push_http_download_file(const char *url, const char *path,
      bool mute, const char *title,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_download_file_with_headers(url, path, mute,
         title, NULL, cb, user_data);
}

static void *task_push_http_download(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      enum task_http_output output, const char *partial,
      task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   struct http_connection_t *conn;
   if (!url || !*url || !path || !*path)
      return NULL;
   if (!(conn = net_http_connection_new(url, "GET", NULL)))
      return NULL;
   if (headers)
      net_http_connection_set_headers(conn, headers);
   return task_push_http_transfer_generic_titled(conn,
         url, mute, false, title, path, headers, output, false,
         partial, tap, tap_data, cb, user_data);
}

void *task_push_http_thumbnail(const char *url, const char *path,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_download(url, path, true, NULL, NULL,
         TASK_HTTP_THUMBNAIL, NULL, NULL, NULL, cb, user_data);
}

void *task_push_http_download_file_with_headers(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_download(url, path, mute, title, headers,
         TASK_HTTP_ATOMIC, NULL, NULL, NULL, cb, user_data);
}

void *task_push_http_download_staged_file(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_download(url, path, mute, title, headers,
         TASK_HTTP_STAGED, NULL, tap, tap_data, cb, user_data);
}

void *task_push_http_download_partial_file(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      const char *etag, task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_download(url, path, mute, title, headers,
         TASK_HTTP_STAGED, etag && *etag == '"' && !strpbrk(etag, "\r\n")
         ? etag : "", tap, tap_data, cb, user_data);
}
