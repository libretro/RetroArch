/* The frontend and task-queue symbols network/cloud_sync/webdav.c
 * reaches for. The probe under test touches none of them - it reads a
 * header list and nothing else - but they have to resolve for the
 * translation unit to link. Signatures are copied from the tree's own
 * headers rather than guessed, and any that a future probe change
 * starts calling will fail loudly here rather than silently doing
 * nothing. */

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>

#include <boolean.h>

#include "../../../configuration.h"
#include "../../../tasks/tasks_internal.h"
#include "../../../tasks/task_file_transfer.h"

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

static void unreachable(const char *what)
{
   fprintf(stderr, "stub %s reached; the probe should not perform I/O\n",
         what);
   abort();
}

/* The OPTIONS probe is the one piece of I/O the driver is expected to
 * start, so this stub records the call rather than aborting on it.
 * webdav_stub_stat_auth says whether an Authorization header went with
 * it, which is what separates an anonymous probe from an authenticated
 * one. */
unsigned webdav_stub_stat_calls = 0;
bool     webdav_stub_stat_auth  = false;

void webdav_stub_reset(void)
{
   webdav_stub_stat_calls = 0;
   webdav_stub_stat_auth  = false;
}

void *task_push_webdav_stat(const char *url, bool head,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)url; (void)head; (void)cb;
   webdav_stub_stat_calls++;
   webdav_stub_stat_auth = (headers != NULL);
   /* The caller owns this until the task completes; nothing here does,
    * so release it now and keep the harness leak-clean under ASan. */
   free(user_data);
   /* started, or the driver would free it too */
   return &webdav_stub_stat_calls;
}

void *task_push_webdav_mkdir(const char *url, bool suppress,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)url; (void)suppress; (void)headers; (void)cb; (void)user_data;
   unreachable("task_push_webdav_mkdir");
   return NULL;
}

void *task_push_webdav_put_stream(const char *url,
      net_http_source_t source, net_http_source_rewind_t rewind,
      void *source_data, size_t len, bool suppress, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   (void)url; (void)source; (void)rewind; (void)source_data; (void)len;
   (void)suppress; (void)headers; (void)cb; (void)user_data;
   unreachable("task_push_webdav_put_stream");
   return NULL;
}

void *task_push_http_transfer_with_content(const char *url,
      const char *method, const void *content, size_t content_len,
      const char *content_type, bool mute, bool headers_accept_err,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)content; (void)content_len; (void)content_type; (void)mute;
   (void)headers_accept_err;
   (void)url; (void)method; (void)headers; (void)cb; (void)user_data;
   unreachable("task_push_http_transfer_with_content");
   return NULL;
}

void *task_push_webdav_delete(const char *url, bool suppress,
      const char *headers, retro_task_callback_t cb, void *user_data)
{
   (void)url; (void)suppress; (void)headers; (void)cb; (void)user_data;
   unreachable("task_push_webdav_delete");
   return NULL;
}

void *task_push_http_transfer_with_headers(const char *url, bool mute,
      const char *type, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   (void)url; (void)mute; (void)type; (void)headers; (void)cb;
   (void)user_data;
   unreachable("task_push_http_transfer_with_headers");
   return NULL;
}

void *task_push_http_download_staged_file(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      task_http_tap_t tap, void *tap_data,
      retro_task_callback_t cb, void *user_data)
{
   (void)tap; (void)tap_data;
   (void)url; (void)path; (void)mute; (void)title; (void)headers;
   (void)cb; (void)user_data;
   unreachable("task_push_http_download_staged_file");
   return NULL;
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

void *task_push_webdav_move(const char *url, const char *dest,
      bool suppress, const char *headers, retro_task_callback_t cb,
      void *user_data)
{
   (void)url; (void)dest; (void)suppress; (void)headers; (void)cb;
   (void)user_data;
   unreachable("task_push_webdav_move");
   return NULL;
}

void *task_push_webdav_copy(const char *url, const char *dest,
      bool suppress, const char *headers, retro_task_callback_t cb,
      void *user_data)
{
   (void)url; (void)dest; (void)suppress; (void)headers; (void)cb;
   (void)user_data;
   unreachable("task_push_webdav_copy");
   return NULL;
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
