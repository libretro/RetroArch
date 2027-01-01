/* The frontend and task-queue symbols network/cloud_sync/webdav.c
 * reaches for.  Every request the driver starts is appended to a
 * queue with its method, URL and destination; the test plays the
 * server, answering them one by one.  Signatures are copied from the
 * tree's own headers. */

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>

#include "../../../configuration.h"
#include "../../../tasks/tasks_internal.h"

#include "stubs_retroarch.h"

void RARCH_LOG(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
}

void RARCH_WARN(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   printf("WARN: ");
   vprintf(fmt, ap);
   va_end(ap);
}

void RARCH_ERR(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   printf("ERR: ");
   vprintf(fmt, ap);
   va_end(ap);
}

void RARCH_DBG(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
}

settings_t *config_get_ptr(void)
{
   static settings_t settings;
   return &settings;
}

stub_request_t stub_pending;
bool           stub_has_pending;
unsigned       stub_fail_start;
stub_request_t *stub_queue;
unsigned       stub_queued;

static void *stub_record(const char *method, const char *url,
      const char *dest, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   if (stub_fail_start && !--stub_fail_start)
      return NULL;
   if (stub_queue)
   {
      stub_request_t *req = &stub_queue[stub_queued++];
      memset(req, 0, sizeof(*req));
      req->method    = method;
      strlcpy(req->url, url ? url : "", sizeof(req->url));
      strlcpy(req->dest, dest ? dest : "", sizeof(req->dest));
      req->cb        = cb;
      req->user_data = user_data;
      strlcpy(req->headers, headers ? headers : "", sizeof(req->headers));
      return req;
   }
   /* The driver starts one request at a time and waits for its
    * answer, so one slot is enough; a second start before the answer
    * would be a driver bug the test reports. */
   if (stub_has_pending)
      stub_pending.overlapped = true;
   stub_pending.method    = method;
   strlcpy(stub_pending.url, url ? url : "", sizeof(stub_pending.url));
   strlcpy(stub_pending.dest, dest ? dest : "", sizeof(stub_pending.dest));
   stub_pending.had_auth  = (headers != NULL);
   strlcpy(stub_pending.headers, headers ? headers : "", sizeof(stub_pending.headers));
   stub_pending.cb        = cb;
   stub_pending.user_data = user_data;
   stub_has_pending       = true;
   return &stub_pending;
}

void *task_push_webdav_stat(const char *url, bool head,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)head;
   return stub_record("OPTIONS", url, NULL, headers, cb, user_data);
}

void *task_push_webdav_mkdir(const char *url, bool suppress,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)suppress;
   return stub_record("MKCOL", url, NULL, headers, cb, user_data);
}

size_t stub_put_len;
void *task_push_webdav_put_stream(const char *url,
      net_http_source_t source, net_http_source_rewind_t rewind,
      void *source_data, size_t len, bool suppress, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   /* Drained as the socket would, after some of it on a connection that
    * the server had closed */
   char   run[64];
   size_t total = 0;
   (void)suppress;
   if (len > 1)
      source(source_data, run, 1);
   if (!rewind(source_data))
      return NULL;
   while (total < len)
   {
      int64_t got = source(source_data, run, len - total < sizeof(run) ? len - total : sizeof(run));
      if (got <= 0)
         break;
      total += (size_t)got;
   }
   stub_put_len = len;
   return stub_record("PUT", url, NULL, headers, cb, user_data);
}

void *task_push_http_transfer_with_content(const char *url,
      const char *method, const void *content, size_t content_len,
      const char *content_type, bool mute, bool headers_accept_err,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)content; (void)content_len; (void)content_type; (void)mute;
   (void)headers_accept_err;
   return stub_record(method, url, NULL, headers, cb, user_data);
}

void *task_push_webdav_delete(const char *url, bool suppress,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)suppress;
   return stub_record("DELETE", url, NULL, headers, cb, user_data);
}

/* A download to a staging file (cloud sync reads) is a GET
 * like any other here. */
task_http_tap_t stub_tap;
void          *stub_tap_data;

void *task_push_http_download_staged_file(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   stub_tap      = tap;
   stub_tap_data = tap_data;
   (void)mute; (void)path; (void)title;
   return stub_record("GET", url, NULL, headers, cb, user_data);
}

void *task_push_http_download_partial_file(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      const char *etag, task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   (void)etag;
   return task_push_http_download_staged_file(url, path, mute, title, headers,
         tap, tap_data, cb, user_data);
}

unsigned stub_forgotten;
void *task_push_http_transfer_with_headers(const char *url, bool mute,
      const char *type, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   (void)mute;
   /* What nothing waits for goes on beside the request that is made next */
   if (type && !strcmp(type, "DELETE") && strstr(url, "/deleted/retroarch-"))
   {
      stub_forgotten++;
      cb(NULL, NULL, user_data, NULL);
      return &stub_forgotten;
   }
   return stub_record(type ? type : "GET", url, NULL, headers, cb, user_data);
}

void *task_push_webdav_move(const char *url, const char *dest,
      bool suppress, const char *headers, retro_task_callback_t cb,
      void *user_data)
{
   (void)suppress;
   return stub_record("MOVE", url, dest, headers, cb, user_data);
}

void *task_push_webdav_copy(const char *url, const char *dest,
      bool suppress, const char *headers, retro_task_callback_t cb,
      void *user_data)
{
   (void)suppress;
   return stub_record("COPY", url, dest, headers, cb, user_data);
}

/* The server is gone, by the driver's word */
unsigned stub_silences;
void cloud_sync_silent(void)
{
   stub_silences++;
}
/* or failed the call itself */
unsigned stub_heards;
void cloud_sync_heard(void)
{
   stub_heards++;
}

/* The server whose silence the user is to know of */
char stub_watched[256];
void task_http_watch(const char *url)
{
   snprintf(stub_watched, sizeof(stub_watched), "%s", url ? url : "");
}
