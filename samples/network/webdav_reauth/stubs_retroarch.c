/* The frontend and task-queue symbols network/cloud_sync/webdav.c
 * reaches for. Unlike the webdav_options harness, every request the
 * driver starts is recorded rather than refused: the test plays the
 * server, feeding each recorded request's callback the response it
 * chooses. Signatures are copied from the tree's own headers. */

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>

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

stub_request_t stub_req;
bool stub_refuse_download;

void stub_reset(void)
{
   free(stub_req.put_data);
   memset(&stub_req, 0, sizeof(stub_req));
}

/* Any non-NULL handle: callers only test it for NULL. */
static void *stub_record(const char *method, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   stub_req.count++;
   stub_req.method    = method;
   stub_req.had_auth  = (headers != NULL);
   stub_req.cb        = cb;
   stub_req.user_data = user_data;
   return &stub_req;
}

void *task_push_webdav_stat(const char *url, bool head,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)url; (void)head;
   return stub_record("OPTIONS", headers, cb, user_data);
}

void *task_push_webdav_mkdir(const char *url, bool suppress,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)url; (void)suppress;
   return stub_record("MKCOL", headers, cb, user_data);
}

void *task_push_webdav_put_stream(const char *url,
      net_http_source_t source, net_http_source_rewind_t rewind,
      void *source_data, size_t len, bool suppress, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   size_t got = 0;
   (void)url; (void)rewind; (void)suppress;
   /* Pull the body the way the socket would, in send-buffer sized
    * pieces, and keep what arrived: a source left at the end of the
    * file gives a short body and the test sees it. */
   free(stub_req.put_data);
   stub_req.put_data = (char*)malloc(len ? len : 1);
   while (stub_req.put_data && got < len)
   {
      size_t  want = len - got;
      int64_t n;
      if (want > 512)
         want = 512;
      n = source(source_data, stub_req.put_data + got, want);
      if (n <= 0)
         break;
      got += (size_t)n;
   }
   stub_req.put_len = got;
   return stub_record("PUT", headers, cb, user_data);
}

void *task_push_http_transfer_with_content(const char *url,
      const char *method, const void *content, size_t content_len,
      const char *content_type, bool mute, bool headers_accept_err,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)content; (void)content_len; (void)content_type; (void)mute;
   (void)headers_accept_err;
   (void)url;
   return stub_record(method, headers, cb, user_data);
}

void *task_push_webdav_delete(const char *url, bool suppress,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)url; (void)suppress;
   return stub_record("DELETE", headers, cb, user_data);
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
   (void)url; (void)mute; (void)path; (void)title;
   if (stub_refuse_download)
      return NULL;
   return stub_record("GET", headers, cb, user_data);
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

void *task_push_http_transfer_with_headers(const char *url, bool mute,
      const char *type, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   (void)url; (void)mute; (void)type;
   return stub_record("GET", headers, cb, user_data);
}

void *task_push_webdav_move(const char *url, const char *dest,
      bool suppress, const char *headers, retro_task_callback_t cb,
      void *user_data)
{
   (void)url; (void)dest; (void)suppress;
   return stub_record("MOVE", headers, cb, user_data);
}

void *task_push_webdav_copy(const char *url, const char *dest,
      bool suppress, const char *headers, retro_task_callback_t cb,
      void *user_data)
{
   (void)url; (void)dest; (void)suppress;
   return stub_record("COPY", headers, cb, user_data);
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
