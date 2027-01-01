/* The frontend and task-queue symbols network/cloud_sync/google_drive.c reaches
 * for.  Each request the driver starts is recorded - method, URL,
 * headers, body length - for the test, which plays the server and
 * answers it.  Signatures are copied from the tree's own headers. */

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <net/net_http.h>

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
stub_request_t stub_multi_requests[STUB_MULTI_MAX];
unsigned       stub_multi_count;
bool           stub_multi_mode;
bool           stub_fail_next_push;

void stub_multi_reset(void)
{
   memset(stub_multi_requests, 0, sizeof(stub_multi_requests));
   stub_multi_count = 0;
}

void stub_multi_complete(unsigned index, int status, const char *body)
{
   stub_request_t req;
   http_transfer_data_t response;
   const char *response_body = body ? body : "";

   if (index >= stub_multi_count || stub_multi_requests[index].completed)
      abort();

   req = stub_multi_requests[index];
   stub_multi_requests[index].completed = true;
   memset(&response, 0, sizeof(response));
   response.status = status;
   response.data   = (char*)response_body;
   response.len    = strlen(response_body);
   req.cb(NULL, &response, req.user_data, NULL);
}

static void *stub_record(const char *method, const char *url,
      const char *headers, size_t body_len,
      retro_task_callback_t cb, void *user_data)
{
   stub_request_t *request;

   if (stub_fail_next_push)
   {
      stub_fail_next_push = false;
      return NULL;
   }

   if (stub_multi_mode)
   {
      unsigned i;
      if (stub_multi_count >= STUB_MULTI_MAX)
         return NULL;
      /* As task_http.c does: a GET that is already being made */
      for (i = 0; i < stub_multi_count && (!method || !strcmp(method, "GET")); i++)
         if (     !stub_multi_requests[i].completed
               && !strcmp(stub_multi_requests[i].method, "GET")
               && !strcmp(stub_multi_requests[i].url, url))
            return NULL;
      request = &stub_multi_requests[stub_multi_count++];
      memset(request, 0, sizeof(*request));
      strlcpy(request->method, method ? method : "GET",
            sizeof(request->method));
      strlcpy(request->url, url ? url : "", sizeof(request->url));
      strlcpy(request->headers, headers ? headers : "",
            sizeof(request->headers));
      request->body_len = body_len;
      request->cb = cb;
      request->user_data = user_data;
      return request;
   }

   stub_pending.body[0] = '\0';
   /* The driver starts one request at a time per file and waits for
    * its answer, so one slot is enough; a second start before the
    * answer is a driver bug the test reports. */
   if (stub_has_pending)
      stub_pending.overlapped = true;
   strlcpy(stub_pending.method, method ? method : "GET",
         sizeof(stub_pending.method));
   strlcpy(stub_pending.url, url ? url : "", sizeof(stub_pending.url));
   strlcpy(stub_pending.headers, headers ? headers : "",
         sizeof(stub_pending.headers));
   stub_pending.body_len  = body_len;
   stub_pending.streamed  = false;
   stub_pending.rewound   = false;
   stub_pending.cb        = cb;
   stub_pending.user_data = user_data;
   stub_has_pending       = true;
   return &stub_pending;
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
   return stub_record("GET", url, headers, 0, cb, user_data);
}

unsigned stub_partials;
void *task_push_http_download_partial_file(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      const char *etag, task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   (void)etag;
   stub_partials++;
   return task_push_http_download_staged_file(url, path, mute, title, headers,
         tap, tap_data, cb, user_data);
}

void *task_push_http_transfer_with_headers(const char *url, bool mute,
      const char *type, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   (void)mute;
   return stub_record(type, url, headers, 0, cb, user_data);
}

void *task_push_http_transfer_with_content(const char *url,
      const char *method, const void *content, size_t content_len,
      const char *content_type, bool mute, bool headers_accept_err,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   stub_request_t *req = (stub_request_t*)stub_record(method, url, headers,
         content_len, cb, user_data);
   (void)mute; (void)headers_accept_err;
   if (req)
   {
      size_t n = content_len < sizeof(req->body) - 1 ? content_len : sizeof(req->body) - 1;
      strlcpy(req->type, content_type ? content_type : "", sizeof(req->type));
      if (content)
         memcpy(req->body, content, n);
      req->body[content ? n : 0] = '\0';
   }
   return req;
}

/* Plays the socket: takes the body from the source a few bytes at a
 * time, then restarts it as a replayed request would. */
void *task_push_http_transfer_with_source(const char *url,
      const char *method, net_http_source_t source,
      net_http_source_rewind_t rewind, void *source_data, size_t len,
      const char *content_type, bool mute, bool headers_accept_err,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   stub_request_t *req;
   size_t got = 0;
   (void)mute; (void)headers_accept_err;
   req = (stub_request_t*)stub_record(method, url, headers, len,
         cb, user_data);
   if (!req)
      return NULL;
   strlcpy(req->type, content_type ? content_type : "", sizeof(req->type));
   while (got + 1 < sizeof(req->body))
   {
      size_t  ask = sizeof(req->body) - 1 - got;
      int64_t n   = source(source_data, req->body + got, ask < 3 ? ask : 3);
      if (n <= 0)
         break;
      got += (size_t)n;
   }
   req->body[got] = '\0';
   req->streamed  = true;
   req->rewound   = rewind && rewind(source_data);
   return req;
}

void *task_push_http_post_transfer_owned(const char *url, char *body,
      size_t len, bool mute, retro_task_callback_t cb, void *user_data)
{
   void *ret = task_push_http_post_transfer_with_headers(url, body, mute,
         NULL, NULL, cb, user_data);
   (void)len;
   free(body);
   return ret;
}

void *task_push_http_post_transfer_with_headers(const char *url,
      const char *post_data, bool mute, const char *type,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   void *ret;
   (void)mute;
   ret = stub_record(type ? type : "POST", url, headers,
         post_data ? strlen(post_data) : 0, cb, user_data);
   if (ret)
      strlcpy(((stub_request_t*)ret)->body, post_data ? post_data : "",
            sizeof(((stub_request_t*)ret)->body));
   return ret;
}

/* The OAuth device flow drives the task queue directly; the upload
 * paths under test never reach it. */
static void unreachable(const char *what)
{
   fprintf(stderr, "stub %s reached; the upload paths should not start the OAuth flow\n", what);
   abort();
}

retro_task_t *task_init(void)
{
   unreachable("task_init");
   return NULL;
}

/* The OAuth lanes drive the polling task's handler on a task the test
 * owns: flags on its own word, parks and wakes recorded. */
void task_set_flags(retro_task_t *task, uint8_t flags, bool set)
{
   if (set)
      task->flags |=  flags;
   else
      task->flags &= ~flags;
}

uint8_t task_get_flags(retro_task_t *task)
{
   return (uint8_t)task->flags;
}

unsigned     stub_parks       = 0;
retro_time_t stub_park_usec   = 0;
unsigned     stub_wakes       = 0;
uint32_t     stub_woken_ident = 0;

void task_queue_park(retro_task_t *task, retro_time_t horizon_usec)
{
   (void)task;
   stub_parks++;
   stub_park_usec = horizon_usec;
}

void task_queue_wake(uint32_t ident)
{
   stub_wakes++;
   stub_woken_ident = ident;
}

bool task_queue_push(retro_task_t *task)
{
   (void)task;
   unreachable("task_queue_push");
   return false;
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
