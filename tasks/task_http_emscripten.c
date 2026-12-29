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

#ifndef __EMSCRIPTEN__
#error "task_http_emscripten only makes sense in emscripten builds"
#endif

/* Emscripten HTTP task backend.
 *
 * This used to sit on emscripten_async_wget2_data(), whose signature
 * is the reason the file had drifted so far from tasks/task_http.c:
 * it takes the request body as a single NUL-terminated `const char*`
 * and has no provision at all for request headers, a user agent, or
 * reading response headers back.  Everything the native path offers
 * beyond "GET a URL into memory" was therefore silently dropped or
 * stubbed out with an error log.
 *
 * emscripten_fetch() covers all of it: binary request bodies with an
 * explicit length, arbitrary request headers, the real response
 * status, and the response headers.  It needs -sFETCH at link time,
 * which Makefile.emscripten now passes.
 */

#include <stdlib.h>
#include <string.h>

#include "verbosity.h"
#include <emscripten/emscripten.h>
#include <emscripten/fetch.h>

#include <string/stdstring.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <retro_timers.h>
#include <retro_miscellaneous.h>

#include "task_file_transfer.h"
#include "tasks_internal.h"

enum http_fetch_state
{
   HTTP_FETCH_PENDING,
   HTTP_FETCH_COMPLETE,
   HTTP_FETCH_START_FAILED
};

struct http_handle
{
   /* In-flight fetch, NULL once the transfer has settled or been
    * aborted.  emscripten_fetch does not copy requestData or
    * requestHeaders, so this struct owns both for the fetch's
    * lifetime. */
   emscripten_fetch_t   *fetch;
   char                **req_headers;
   char                 *req_data;
   size_t                req_len;
   http_transfer_data_t  response;
   /* Destination for task_push_http_download_file().  The browser
    * buffers the whole response either way, so unlike the native
    * backend this is not a memory optimisation -- it exists so the
    * two backends honour the same API contract: body on disk,
    * data == NULL in the callback unless the response was an error. */
   char                 *sink_path;
   /* What is written to the file goes here too, for a caller that asked;
    * see task_http_tap_t. */
   task_http_tap_t       tap;
   void                 *tap_data;
   bool                  sink_in_place; /* the caller's staging file */
   /* Set by the fetch callbacks on the thread that started the fetch,
    * after the response; read by the handler, which may be on the
    * task worker. */
   retro_atomic_int_t    settled;
   /* Full request URL, owned; see the matching comment in
    * tasks/task_http.c.  A fixed buffer truncated the stored copy but
    * not the candidate task_http_finder() compares it against, so the
    * duplicate-download guard stopped working past NAME_MAX_LENGTH. */
   char                 *connection_url;
};

typedef struct http_handle http_handle_t;

/* Watchdog for a task waiting on its fetch, which wakes it. */
#define HTTP_EMSCRIPTEN_PARK_USEC 1000000

/* What a download's error response hands its callback; see
 * task_push_http_download_file_with_headers(). */
#define HTTP_EMSCRIPTEN_ERROR_BODY_MAX 4096
#define HTTP_EMSCRIPTEN_ERR_WRITE "Download failed: cannot write the file."

/* ------------------------------------------------------------------ */
/* Header marshalling                                                  */
/* ------------------------------------------------------------------ */

/* RetroArch passes request headers around as one raw CRLF-delimited
 * blob ("Key: Value\r\nKey2: Value2\r\n"), which the native path
 * writes straight onto the wire.  emscripten_fetch instead wants a
 * NULL-terminated array of alternating key/value C strings, so split
 * the blob.  Malformed and blank lines are skipped rather than sent
 * as-is.  @name, a literal, and @value go ahead of the blob's; a NULL
 * or empty @value adds none.  With @no_overwrite, "Overwrite: F" goes
 * first. */
static char **http_req_headers_parse(const char *name, const char *value,
      bool no_overwrite, const char *blob)
{
   const char *end;
   const char *next;
   size_t lines = 0;
   size_t value_size = (value && *value) ? strlen(value) + 1 : 0;
   size_t len, slots, n = 0;
   char **out;
   char *p;

   if (!blob)
      blob = "";
   if (!value_size && !no_overwrite && !*blob)
      return NULL;

   /* Reserve a pair per possible header and split a private copy
    * in place. Fetch borrows both until the request settles. */
   end = blob;
   while ((next = strchr(end, '\n')) != NULL)
   {
      lines++;
      end = next + 1;
   }
   if (*end)
      lines++;
   if (value_size)
      lines++;
   if (no_overwrite)
      lines++;
   len = (size_t)(end - blob) + strlen(end) + 1;
   if (value_size > SIZE_MAX - len)
      return NULL;
   slots = (SIZE_MAX - len - value_size) / sizeof(*out);
   if (!slots || lines > (slots - 1) / 2)
      return NULL;
   slots = lines * 2 + 1;
   if (!(out = (char**)malloc(slots * sizeof(*out) + len + value_size)))
      return NULL;
   p = (char*)(out + slots);
   memcpy(p, blob, len);
   if (no_overwrite)
   {
      out[n++] = (char*)"Overwrite";
      out[n++] = (char*)"F";
   }
   if (value_size)
   {
      memcpy(p + len, value, value_size);
      out[n++] = (char*)name;
      out[n++] = p + len;
   }

   while (*p)
   {
      char *line = p;
      char *eol  = strchr(line, '\n');
      char *colon;
      char *text;

      if (!eol)
         eol = (char*)(out + slots) + len - 1;
      p = *eol ? eol + 1 : eol;
      colon = (char*)memchr(line, ':', (size_t)(eol - line));
      if (!colon || colon == line)
         continue;

      *colon = '\0';
      text   = colon + 1;
      while (text < eol && (*text == ' ' || *text == '\t'))
         text++;
      while (eol > text && (eol[-1] == '\r' || eol[-1] == ' '))
         eol--;
      *eol = '\0';
      out[n++] = line;
      out[n++] = text;
   }

   if (!n)
   {
      free(out);
      return NULL;
   }
   out[n] = NULL;
   return out;
}

/* Turn the fetch's response headers into the same header block of
 * "Name: Value" lines that net_http.c produces (each NUL-terminated,
 * an empty line at the end), so consumers such as
 * network/cloud_sync/webdav.c behave identically on both backends.
 * The lines are compacted in the buffer the browser filled, by
 * net_http_headers_compact(): one allocation, and the same code the
 * native-side test exercises.
 *
 * Browsers normalise response header names to lower case, so these
 * arrive as "www-authenticate: Digest ..." where the native path
 * gives "WWW-Authenticate: ...".  Header names are case-insensitive
 * per RFC 9110, so the consumers were what needed fixing. */
static char *http_response_headers(emscripten_fetch_t *fetch)
{
   size_t  len;
   char   *raw;

   if (!(len = emscripten_fetch_get_response_headers_length(fetch)))
      return NULL;

   /* +2: the browser's terminator and room for the closing empty line */
   if (!(raw = (char*)malloc(len + 2)))
      return NULL;

   emscripten_fetch_get_response_headers(fetch, raw, len + 1);
   raw[len] = '\0';
   net_http_headers_compact(raw);
   return raw;
}

/* ------------------------------------------------------------------ */
/* Task plumbing                                                       */
/* ------------------------------------------------------------------ */

/* Closing an unfinished fetch can call onerror synchronously.
 * Detach first so it cannot settle or close the fetch again. */
static void http_fetch_close(emscripten_fetch_t *fetch)
{
   fetch->userData = NULL;
   emscripten_fetch_close(fetch);
}

static void http_handle_free(http_handle_t *http)
{
   if (!http)
      return;
   /* Aborts the transfer if it is still running.  emscripten_fetch
    * guarantees no further callbacks after close, which is what makes
    * freeing the handle immediately afterwards safe.  The wget2 path
    * never aborted at all on cancel. */
   if (http->fetch)
   {
      http_fetch_close(http->fetch);
      http->fetch = NULL;
   }
   /* Cancellation can skip delivery entirely. Release the body and
    * headers here, after closing any outstanding fetch. */
   free(http->response.headers);
   free(http->response.data);
   free(http->req_headers);
   free(http);
}

static void task_http_transfer_handler(retro_task_t *task)
{
   http_handle_t *http = (http_handle_t*)task->state;
   uint8_t        flg  = task_get_flags(task);
   int            state = retro_atomic_load_acquire_int(&http->settled);

   if (state == HTTP_FETCH_PENDING && !(flg & RETRO_TASK_FLG_CANCELLED))
   {
      task_queue_park(task, HTTP_EMSCRIPTEN_PARK_USEC);
      return;
   }

   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);

   if (flg & RETRO_TASK_FLG_CANCELLED)
      task_set_error(task,
            strldup("Task cancelled.", sizeof("Task cancelled.")));
   else if (state == HTTP_FETCH_START_FAILED)
      task_set_error(task,
            strldup("Internal error.", sizeof("Internal error.")));
   else
   {
      http_transfer_data_t *resp = &http->response;
      bool mute      = ((task_get_flags(task) & RETRO_TASK_FLG_MUTE) > 0);
      bool failed    = false;
      int  status;
      /* Written here, past the cancel check.  Only a whole 2xx body
       * replaces the file; it is written in place only when there
       * is no file to lose, or it is the caller's staging file.  An
       * error response keeps the start of its body for the callback,
       * as the native backend does. */
      if (http->sink_path)
      {
         if (resp->status >= 200 && resp->status <= 299)
         {
            const char *body = resp->data ? resp->data : "";
            /* The whole file, written at once */
            if (http->tap)
            {
               http->tap(http->tap_data, NULL, 0);
               http->tap(http->tap_data, body, resp->len);
            }
            if (     http->sink_in_place
                  || !filestream_write_file_atomic(http->sink_path, body,
                     (int64_t)resp->len))
            {
               if (!http->sink_in_place && path_is_valid(http->sink_path))
                  failed = true;
               else if (!filestream_write_file_staged(http->sink_path,
                        body, (int64_t)resp->len))
                  failed = true;
            }
            free(resp->data);
            resp->data = NULL;
            resp->len  = 0;
         }
         else if (resp->len > HTTP_EMSCRIPTEN_ERROR_BODY_MAX)
            resp->len = HTTP_EMSCRIPTEN_ERROR_BODY_MAX;
         if (failed)
         {
            RARCH_ERR("[HTTP] Failed writing %s\n", http->sink_path);
            resp->status = -1;
         }
      }
      status         = resp->status;
      task_set_data(task, resp);
      if (failed)
         task_set_error(task, strldup(HTTP_EMSCRIPTEN_ERR_WRITE,
               sizeof(HTTP_EMSCRIPTEN_ERR_WRITE)));
      else if (!mute && status >= 400)
         task_set_error(task, strldup("Download failed.",
            sizeof("Download failed.")));
   }

   /* Handle freed in task_http_transfer_cleanup(), not here: the task
    * stays findable until the queue retires it, and
    * task_http_finder() dereferences task->state.  See the matching
    * note in tasks/task_http.c. */
}

/* A finished transfer is no longer in flight; see task_http.c. */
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

static void task_http_transfer_cleanup(retro_task_t *task)
{
   http_handle_t *http = (http_handle_t*)task->state;

   if (http)
   {
      task->state = NULL;
      http_handle_free(http);
   }
}

/* ------------------------------------------------------------------ */
/* fetch callbacks                                                     */
/* ------------------------------------------------------------------ */

static void http_fetch_settle(emscripten_fetch_t *fetch)
{
   retro_task_t         *task = (retro_task_t*)fetch->userData;
   http_handle_t        *http = (http_handle_t*)task->state;
   http_transfer_data_t *resp = &http->response;
   uint32_t ident             = task->ident;

   http->fetch   = NULL;
   resp->status  = (int)fetch->status;
   resp->headers = http_response_headers(fetch);

   /* fetch->data is malloc()ed in this heap and freed by
    * emscripten_fetch_close(), which skips a NULL one: the body is
    * taken over rather than copied out.  A download's body is
    * written by the handler, which sees a cancel. */
   if (fetch->numBytes > 0 && fetch->data)
   {
      resp->data      = (char*)fetch->data;
      resp->len       = (size_t)fetch->numBytes;
      fetch->data     = NULL;
      fetch->numBytes = 0;
   }

   retro_atomic_store_release_int(&http->settled, HTTP_FETCH_COMPLETE);
   task_queue_wake(ident);
   http_fetch_close(fetch);
}

static void http_fetch_onsuccess(emscripten_fetch_t *fetch)
{
   http_fetch_settle(fetch);
}

static void http_fetch_onerror(emscripten_fetch_t *fetch)
{
   if (!fetch->userData)
      return;
   /* Settle with the real status rather than discarding it.  The old
    * onerror path recorded nothing, so callers that branch on
    * data->status -- webdav's 401 digest challenge, the thumbnail
    * downloader's 404 check -- got a NULL task_data and could not
    * tell "not found" from "the network died".  Error bodies are kept
    * too, since 4xx/5xx responses routinely carry one. */
   http_fetch_settle(fetch);
}

static void http_fetch_onprogress(emscripten_fetch_t *fetch)
{
   retro_task_t *task = (retro_task_t*)fetch->userData;
   uint64_t      pos  = fetch->dataOffset + fetch->numBytes;
   uint64_t      tot  = fetch->totalBytes;

   if (!task)
      return;

   if (tot == 0)
      task_set_progress(task, -1);
   else if (pos < (((uint64_t)-1) / 100))
      /* prefer multiply then divide for more accurate results */
      task_set_progress(task, (signed)(pos * 100 / tot));
   else
      /* but invert the logic if it would cause an overflow */
      task_set_progress(task, MIN((signed)(pos / (tot / 100)), 100));
}

/* ------------------------------------------------------------------ */

/* Fetch borrows the binary body. Keep it and the task's private
 * strings in the handle allocation until after fetch_close(). */
static http_handle_t *http_handle_alloc(const char *url,
      const void *data, size_t data_len, const char *path, bool in_place)
{
   size_t url_size  = strlen(url) + 1;
   size_t path_size = path ? strlen(path) + 1 : 0;
   size_t size      = sizeof(http_handle_t);
   http_handle_t *http;
   char *tail;

   if (!data)
      data_len = 0;
   if (url_size > SIZE_MAX - size)
      return NULL;
   size += url_size;
   if (path_size > SIZE_MAX - size)
      return NULL;
   size += path_size;
   if (data_len > SIZE_MAX - size
         || !(http = (http_handle_t*)malloc(size + data_len)))
      return NULL;

   memset(http, 0, sizeof(*http));
   retro_atomic_int_init(&http->settled, HTTP_FETCH_PENDING);
   tail = (char*)(http + 1);
   http->connection_url = tail;
   memcpy(tail, url, url_size);
   tail += url_size;
   if (path)
   {
      http->sink_path     = tail;
      http->sink_in_place = in_place;
      memcpy(tail, path, path_size);
      tail += path_size;
   }
   if (data_len)
   {
      http->req_data = tail;
      http->req_len  = data_len;
      memcpy(tail, data, data_len);
   }
   return http;
}

/* Takes @req_headers, whatever comes of it */
static void *task_push_http_transfer_internal(
      const char *url, const char *method,
      const void *data, size_t data_len, const char *user_agent,
      char **req_headers, bool mute, const char *title,
      const char *path, bool in_place,
      task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   retro_task_t            *t    = NULL;
   http_handle_t           *http = NULL;
   emscripten_fetch_attr_t  attr;

   if (!url || !*url || !method)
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
         goto error;
   }

   if (!(http = http_handle_alloc(url, data, data_len, path, in_place)))
      goto error;

   http->req_headers = req_headers;
   req_headers       = NULL;
   http->tap         = tap;
   http->tap_data    = tap_data;

   if (user_agent)
      /* Browsers refuse to let script set User-Agent; the request
       * carries the browser's own.  Say so once rather than pretend
       * the argument took effect. */
      RARCH_DBG("[HTTP] User agent \"%s\" ignored: the browser controls "
            "this header.\n", user_agent);

   if (!(t = task_init()))
      goto error;

   t->handler     = task_http_transfer_handler;
   t->state       = http;
   t->callback    = cb;
   t->progress_cb = task_window_progress_cb;
   t->cleanup     = task_http_transfer_cleanup;
   t->user_data   = user_data;
   t->progress    = -1;
   t->flags      |= RETRO_TASK_FLG_ALTERNATIVE_LOOK;
   if (mute)
      t->flags   |=  RETRO_TASK_FLG_MUTE;
   else
      t->flags   &= ~RETRO_TASK_FLG_MUTE;

   /* Set t->title BEFORE task_queue_push(), matching task_http.c.
    * Once queued, the task can be picked up, finished and freed
    * before this function returns, so any later write to t->* is a
    * use-after-free.  task_push_http_transfer_file() used to assign
    * t->title after the push -- harmless single-threaded, a genuine
    * race under -pthread/PROXY_TO_PTHREAD. */
   if (title)
      t->title = strdup(title);

   emscripten_fetch_attr_init(&attr);
   strlcpy(attr.requestMethod, method, sizeof(attr.requestMethod));
   attr.attributes      = EMSCRIPTEN_FETCH_LOAD_TO_MEMORY
                        | EMSCRIPTEN_FETCH_REPLACE;
   attr.userData        = t;
   attr.onsuccess       = http_fetch_onsuccess;
   attr.onerror         = http_fetch_onerror;
   attr.onprogress      = http_fetch_onprogress;
   attr.requestHeaders  = (const char* const*)http->req_headers;
   attr.requestData     = http->req_data;
   attr.requestDataSize = http->req_len;

   /* Queue before dispatching.  The callbacks reach the task through
    * fetch->userData and cannot run until this function yields to the
    * browser event loop, but pushing first keeps the task visible for
    * the whole life of the fetch. */
   task_queue_push(t);

   if (!(http->fetch = emscripten_fetch(&attr, url)))
      /* Could not even start.  Mark it settled so the handler
       * finalises the task on its next tick; the task owns `http`
       * from here, so it must not be freed on this path. */
      retro_atomic_store_release_int(&http->settled, HTTP_FETCH_START_FAILED);

   return t;

error:
   free(req_headers);
   http_handle_free(http);
   return NULL;
}

static void *task_push_http_transfer_generic(
      const char *url, const char *method,
      const void *data, size_t data_len, const char *user_agent,
      const char *headers, bool mute, const char *title,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_internal(url, method, data, data_len,
         user_agent, http_req_headers_parse(NULL, NULL, false, headers), mute,
         title, NULL, false, NULL, NULL, cb, user_data);
}

void* task_push_http_transfer(const char *url, bool mute,
      const char *type,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic(url, type ? type : "GET",
         NULL, 0, NULL, NULL, mute, NULL, cb, user_data);
}

/* emscripten_fetch() always follows redirects, so a caller that
 * needs them refused gets no transfer. */
void *task_push_http_transfer_no_redirect(const char *url,
      const char *method, const char *data, const char *headers, bool mute,
      retro_task_callback_t cb, void *user_data)
{
   return NULL;
}

void *task_push_webdav_stat(const char *url, bool mute, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic(url, "OPTIONS", NULL, 0, NULL,
         headers, mute, NULL, cb, user_data);
}

void* task_push_webdav_mkdir(const char *url, bool mute,
      const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic(url, "MKCOL", NULL, 0, NULL,
         headers, mute, NULL, cb, user_data);
}

void* task_push_webdav_delete(const char *url, bool mute,
      const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic(url, "DELETE", NULL, 0, NULL,
         headers, mute, NULL, cb, user_data);
}

/* MOVE and COPY (RFC 4918 9.8, 9.9), replacing nothing: the target in
 * a Destination header, ahead of any caller headers. */
void *task_push_webdav_move(const char *url,
      const char *dest, bool mute, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_internal(url, "MOVE", NULL, 0, NULL,
         http_req_headers_parse("Destination", dest, true, headers), mute,
         NULL, NULL, false, NULL, NULL, cb, user_data);
}

void *task_push_webdav_copy(const char *url,
      const char *dest, bool mute, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_internal(url, "COPY", NULL, 0, NULL,
         http_req_headers_parse("Destination", dest, true, headers), mute,
         NULL, NULL, false, NULL, NULL, cb, user_data);
}

void* task_push_http_transfer_file(const char* url, bool mute,
      const char* type,
      retro_task_callback_t cb, file_transfer_t* transfer_data)
{
   size_t _len;
   const char *s               = NULL;
   char tmp[NAME_MAX_LENGTH]   = "";

   if (!url || !*url)
      return NULL;

   /* Build the title BEFORE pushing; see the comment in
    * task_push_http_transfer_generic(). */
   if (transfer_data)
      s = transfer_data->path;
   else
      s = url;

   _len = 0;
   strlcpy_append(tmp, sizeof(tmp), &_len,
         msg_hash_to_str(MSG_DOWNLOADING));
   strlcpy_append(tmp, sizeof(tmp), &_len, ": ");

   if (string_ends_with_size(s, ".index",
            strlen(s), STRLEN_CONST(".index")))
      s = msg_hash_to_str(MSG_INDEX_FILE);

   strlcpy_append(tmp, sizeof(tmp), &_len, s);

   /* should be using type but some callers now rely on type being ignored */
   return task_push_http_transfer_generic(url, "GET", NULL, 0, NULL, NULL,
         mute, tmp, cb, transfer_data);
}

void* task_push_http_transfer_with_user_agent(const char *url, bool mute,
   const char *type, const char *user_agent,
   retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic(url, type ? type : "GET", NULL, 0,
         user_agent, NULL, mute, NULL, cb, user_data);
}

void* task_push_http_transfer_with_headers(const char *url, bool mute,
   const char *type, const char *headers,
   retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic(url, type ? type : "GET", NULL, 0,
         NULL, headers, mute, NULL, cb, user_data);
}

void* task_push_http_post_transfer(const char *url,
      const char *post_data, bool mute,
      const char *type, retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic(url, type ? type : "POST",
         post_data, post_data ? strlen(post_data) : 0,
         NULL, NULL, mute, NULL, cb, user_data);
}

void* task_push_http_post_transfer_with_user_agent(const char *url,
   const char *post_data, bool mute,
   const char *type, const char *user_agent,
   retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic(url, type ? type : "POST",
         post_data, post_data ? strlen(post_data) : 0,
         user_agent, NULL, mute, NULL, cb, user_data);
}

void* task_push_http_post_transfer_with_headers(const char *url,
   const char *post_data, bool mute,
   const char *type, const char *headers,
   retro_task_callback_t cb, void *user_data)
{
   return task_push_http_transfer_generic(url, type ? type : "POST",
         post_data, post_data ? strlen(post_data) : 0,
         NULL, headers, mute, NULL, cb, user_data);
}

void *task_push_http_transfer_with_content(const char *url,
      const char *method, const void *content, size_t content_len,
      const char *content_type, bool mute, bool headers_accept_err,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   /* Content-Type arrives as its own argument on this entry point but
    * is just another header to fetch. */
   return task_push_http_transfer_internal(url, method, content, content_len,
         NULL, http_req_headers_parse("Content-Type", content_type, false, headers),
         mute, NULL, NULL, false, NULL, NULL, cb, user_data);
}

void *task_push_http_download_file(const char *url, const char *path,
      bool mute, const char *title,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_download_file_with_headers(url, path, mute,
         title, NULL, cb, user_data);
}

static void *task_push_http_download(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      bool in_place, task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   if (!path || !*path)
      return NULL;

   return task_push_http_transfer_internal(url, "GET", NULL, 0, NULL,
         http_req_headers_parse(NULL, NULL, false, headers), mute, title, path,
         in_place, tap, tap_data, cb, user_data);
}

void *task_push_http_download_file_with_headers(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_download(url, path, mute, title, headers,
         false, NULL, NULL, cb, user_data);
}

void *task_push_http_download_staged_file(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_http_download(url, path, mute, title, headers,
         true, tap, tap_data, cb, user_data);
}

/* A fetch hands over the body whole: from its start, always */
void *task_push_http_download_partial_file(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      const char *etag, task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   (void)etag;
   if (tap)
      tap(tap_data, NULL, 0);
   return task_push_http_download_staged_file(url, path, mute, title, headers,
         tap, tap_data, cb, user_data);
}
