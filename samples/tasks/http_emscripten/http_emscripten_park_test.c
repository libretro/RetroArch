/* The Emscripten HTTP task waiting on its fetch, on the threaded task
 * queue.
 *
 * tasks/task_http_emscripten.c builds on the host against the stand-in
 * headers in include/, which carry the fetch API's types; the suite
 * includes the shipping translation unit and plays the browser: its
 * emscripten_fetch() keeps the request, and the lane settles it from
 * this thread, which is where the fetch's callbacks run.
 *
 * Lanes: while the fetch is in flight the task parks, and the settle
 * wakes it - a few passes, not one per worker spin, and the task
 * retires well inside its one-second watchdog.  A download is written
 * once it settles, but not when a cancel lands between the settle and
 * the handler.  A write that fails sets the task error, muted or not,
 * keeps a file already there and leaves no part-written one.  Request
 * headers reach the fetch as pairs, whatever their length.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <retro_miscellaneous.h>
#include <features/features_cpu.h>
#include <string/stdstring.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

/* The unit refuses to build outside Emscripten.  Its headers are in
 * already, the host's view of them; only the unit sees the define. */
#define __EMSCRIPTEN__ 1
#include "../../../tasks/task_http_emscripten.c"
#undef __EMSCRIPTEN__

static unsigned failures = 0;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
         fprintf(stderr, __VA_ARGS__); \
         fprintf(stderr, "\n"); \
         failures++; \
      } \
   } while (0)

/* ---- the browser ---- */

static emscripten_fetch_t *in_flight = NULL;
static bool fail_start;
static bool abort_on_close;

void emscripten_fetch_attr_init(emscripten_fetch_attr_t *fetch_attr)
{
   memset(fetch_attr, 0, sizeof(*fetch_attr));
}

emscripten_fetch_t *emscripten_fetch(emscripten_fetch_attr_t *fetch_attr,
      const char *url)
{
   emscripten_fetch_t *fetch;
   if (fail_start)
      return NULL;
   fetch = (emscripten_fetch_t*)calloc(1,
         sizeof(*fetch));
   (void)url;
   if (!fetch)
      return NULL;
   fetch->userData     = fetch_attr->userData;
   fetch->__attributes = *fetch_attr;
   in_flight           = fetch;
   return fetch;
}

/* As Emscripten's: the body was malloc()ed for the fetch and is freed
 * with it. */
EMSCRIPTEN_RESULT emscripten_fetch_close(emscripten_fetch_t *fetch)
{
   if (abort_on_close)
   {
      abort_on_close = false;
      fetch->__attributes.onerror(fetch);
   }
   if (fetch == in_flight)
      in_flight = NULL;
   free((void*)fetch->data);
   free(fetch);
   return 0;
}

/* The body the browser handed the fetch, for the lanes to tell a lent
 * body from a copy. */
static const void *fetched_body;

/* The browser settles the fetch in flight, on this thread. */
static void settle(unsigned short status, const char *body)
{
   size_t len          = strlen(body);
   char  *data         = (char*)malloc(len);
   memcpy(data, body, len);
   fetched_body        = data;
   in_flight->status   = status;
   in_flight->data     = data;
   in_flight->numBytes = len;
   if (status >= 200 && status <= 299)
      in_flight->__attributes.onsuccess(in_flight);
   else
      in_flight->__attributes.onerror(in_flight);
}

size_t emscripten_fetch_get_response_headers_length(emscripten_fetch_t *fetch)
{ (void)fetch; return 0; }
size_t emscripten_fetch_get_response_headers(emscripten_fetch_t *fetch,
      char *dst, size_t dstSizeBytes)
{ (void)fetch; (void)dst; (void)dstSizeBytes; return 0; }

/* ---- the rest of the frontend, stubbed ---- */

void RARCH_DBG(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return ""; }
void task_window_progress_cb(retro_task_t *task) { (void)task; }
static retro_atomic_int_t writes;
static const void        *written_body;

/* The one file at the target, and which writes to it fail. */
enum { TARGET_NONE = 0, TARGET_OLD, TARGET_PARTIAL, TARGET_NEW };
static retro_atomic_int_t target;
static retro_atomic_int_t atomic_fails;
static retro_atomic_int_t direct_fails;

static void fake_target(int state, int atomic_fail, int direct_fail)
{
   retro_atomic_store_release_int(&target, state);
   retro_atomic_store_release_int(&atomic_fails, atomic_fail);
   retro_atomic_store_release_int(&direct_fails, direct_fail);
}

static retro_atomic_int_t atomic_writes;

bool filestream_write_file_staged(const char *path, const void *data, int64_t size)
{
   (void)size;
   written_body = data;
   retro_atomic_fetch_add_int(&writes, 1);
   if (retro_atomic_load_acquire_int(&direct_fails))
   {
      filestream_delete(path);
      return false;
   }
   retro_atomic_store_release_int(&target, TARGET_NEW);
   return true;
}
bool filestream_write_file_atomic(const char *path, const void *data,
      int64_t size)
{
   (void)path; (void)size;
   written_body = data;
   retro_atomic_fetch_add_int(&writes, 1);
   retro_atomic_fetch_add_int(&atomic_writes, 1);
   if (retro_atomic_load_acquire_int(&atomic_fails))
      return false;
   retro_atomic_store_release_int(&target, TARGET_NEW);
   return true;
}
int filestream_delete(const char *path)
{
   (void)path;
   retro_atomic_store_release_int(&target, TARGET_NONE);
   return 0;
}
bool path_is_valid(const char *path)
{
   (void)path;
   return retro_atomic_load_acquire_int(&target) != TARGET_NONE;
}
size_t net_http_headers_compact(char *raw)
{ return raw ? strlen(raw) : 0; }

/* ---- counting the handler's passes ---- */

static retro_atomic_int_t passes;

/* Armed, the first look at the task's flags after its fetch settled
 * cancels it, so the cancel lands before the handler sees the settle. */
static retro_atomic_int_t cancel_armed;
static http_handle_t     *cancel_http;

/* The HTTP task is the only one queued; its handler is set before the
 * push, so the worker can tell it by that. */
uint8_t __real_task_get_flags(retro_task_t *task);
uint8_t __wrap_task_get_flags(retro_task_t *task)
{
   if (task->handler == task_http_transfer_handler)
   {
      retro_atomic_fetch_add_int(&passes, 1);
      if (     retro_atomic_load_acquire_int(&cancel_armed)
            && retro_atomic_load_acquire_int(&cancel_http->settled))
      {
         task_set_flags(task, RETRO_TASK_FLG_CANCELLED, true);
         retro_atomic_store_release_int(&cancel_armed, 0);
      }
   }
   return __real_task_get_flags(task);
}

/* ---- the lane ---- */

static retro_atomic_int_t retired;
static int                retired_status;
static bool               retired_body;
static const void        *retired_ptr;
static size_t             retired_len;
static char               retired_err[64];

static void on_done(retro_task_t *task, void *task_data, void *user_data,
      const char *err)
{
   http_transfer_data_t *data = (http_transfer_data_t*)task_data;
   (void)task; (void)user_data;
   retired_status = data ? data->status : -1;
   retired_body   = data && data->data;
   retired_ptr    = data ? data->data : NULL;
   retired_len    = data ? data->len : 0;
   strlcpy(retired_err, err ? err : "", sizeof(retired_err));
   retro_atomic_store_release_int(&retired, 1);
}

static void lane_parks_until_settled(void)
{
   static char  body[] = "hello";
   unsigned     had    = failures;
   retro_time_t start;
   retro_time_t settled_at;
   int          i;

   retro_atomic_store_release_int(&passes, 0);
   retro_atomic_store_release_int(&retired, 0);
   CHECK(task_push_http_transfer("http://example.invalid/x", true, NULL,
            on_done, NULL) != NULL && in_flight != NULL,
         "the fetch did not start");
   if (!in_flight)
      return;

   /* In flight for a while: the handler parks. */
   start = cpu_features_get_time_usec();
   while (cpu_features_get_time_usec() - start < 50000)
   {
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(retro_atomic_load_acquire_int(&passes) <= 3,
         "the handler ran %d times with the fetch in flight",
         retro_atomic_load_acquire_int(&passes));

   /* The browser settles it, on this thread. */
   settled_at          = cpu_features_get_time_usec();
   settle(200, body);

   for (i = 0; i < 3000 && !retro_atomic_load_acquire_int(&retired); i++)
   {
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(retro_atomic_load_acquire_int(&retired) == 1, "the task did not retire");
   CHECK(retired_status == 200, "the response was %d", retired_status);
   CHECK(retired_ptr == fetched_body && retired_len == sizeof(body) - 1,
         "the body reached the callback as a copy, not the fetch's own");
   CHECK(cpu_features_get_time_usec() - settled_at < 500000,
         "the settle did not wake the task (%lld us)",
         (long long)(cpu_features_get_time_usec() - settled_at));

   if (failures == had)
      fprintf(stderr, "[pass] parks until settled: %d passes\n",
            retro_atomic_load_acquire_int(&passes));
}

/* A download the browser settles with a 200; @cancel cancels it right
 * after the settle. */
/* Pushed as a caller's staging file (task_push_http_download_staged_file) */
static bool staged;

/* What a tap on the staging file was handed */
static bool               tapped;
static retro_atomic_int_t tap_starts;
static retro_atomic_int_t tap_runs;
static retro_atomic_int_t tap_late;
static const void        *tap_body;
static size_t             tap_len;

static void on_tap(void *tap_data, const void *data, size_t len)
{
   if (tap_data != (void*)&tapped || retro_atomic_load_acquire_int(&retired))
      retro_atomic_store_release_int(&tap_late, 1);
   if (!data)
   {
      /* Counts as a start only ahead of the bytes */
      if (!retro_atomic_load_acquire_int(&tap_runs))
         retro_atomic_inc_int(&tap_starts);
      return;
   }
   tap_body = data;
   tap_len  = len;
   retro_atomic_inc_int(&tap_runs);
}

static bool run_download_status(bool cancel, bool mute,
      unsigned short status)
{
   static char   body[] = "hello";
   retro_task_t *t;
   retro_time_t  start;
   int           i;

   retro_atomic_store_release_int(&retired, 0);
   retro_atomic_store_release_int(&writes, 0);
   retro_atomic_store_release_int(&atomic_writes, 0);
   retro_atomic_store_release_int(&tap_starts, 0);
   retro_atomic_store_release_int(&tap_runs, 0);
   retro_atomic_store_release_int(&tap_late, 0);
   t = (retro_task_t*)(staged
      ? task_push_http_download_staged_file("http://example.invalid/f",
            "/x/f.png", mute, NULL, NULL, tapped ? on_tap : NULL,
            tapped ? (void*)&tapped : NULL, on_done, NULL)
      : task_push_http_download_file("http://example.invalid/f",
            "/x/f.png", mute, NULL, on_done, NULL));
   CHECK(t && in_flight, "the download did not start");
   if (!t || !in_flight)
      return false;
   if (cancel)
   {
      cancel_http = (http_handle_t*)t->state;
      retro_atomic_store_release_int(&cancel_armed, 1);
   }

   start = cpu_features_get_time_usec();
   while (cpu_features_get_time_usec() - start < 20000)
   {
      task_queue_check();
      retro_sleep(1);
   }

   settle(status, body);

   for (i = 0; i < 3000 && !retro_atomic_load_acquire_int(&retired); i++)
   {
      task_queue_check();
      retro_sleep(1);
   }
   retro_atomic_store_release_int(&cancel_armed, 0);
   CHECK(retro_atomic_load_acquire_int(&retired) == 1, "the task did not retire");
   return retro_atomic_load_acquire_int(&retired) == 1;
}

static bool run_download(bool cancel, bool mute)
{
   return run_download_status(cancel, mute, 200);
}

static void lane_download_written(void)
{
   unsigned had = failures;
   if (!run_download(false, true))
      return;
   CHECK(retro_atomic_load_acquire_int(&writes) == 1,
         "the file was written %d times", retro_atomic_load_acquire_int(&writes));
   CHECK(retired_status == 200 && !retired_body && !*retired_err,
         "the download retired with %d, body %s, error \"%s\"",
         retired_status, retired_body ? "kept" : "dropped", retired_err);
   CHECK(written_body == fetched_body,
         "the file was written from a copy, not the fetch's own body");
   if (failures == had)
      fprintf(stderr, "[pass] a settled download is written\n");
}

static void lane_cancel_after_settle(void)
{
   unsigned had = failures;
   if (!run_download(true, true))
      return;
   CHECK(retro_atomic_load_acquire_int(&writes) == 0,
         "a cancelled download wrote the file %d times",
         retro_atomic_load_acquire_int(&writes));
   CHECK(string_is_equal(retired_err, "Task cancelled."),
         "the cancelled download retired with \"%s\"", retired_err);
   if (failures == had)
      fprintf(stderr, "[pass] a cancel after the settle writes nothing\n");
}

static void lane_write_fails_over_file(bool mute)
{
   unsigned had = failures;
   fake_target(TARGET_OLD, 1, 0);
   if (run_download(false, mute))
   {
      CHECK(retro_atomic_load_acquire_int(&target) == TARGET_OLD,
            "the existing file is now %d",
            retro_atomic_load_acquire_int(&target));
      CHECK(retired_status == -1, "the response was %d", retired_status);
      CHECK(string_is_equal(retired_err,
               "Download failed: cannot write the file."),
            "the failed write retired with \"%s\"", retired_err);
   }
   fake_target(TARGET_NONE, 0, 0);
   if (failures == had)
      fprintf(stderr, "[pass] a failed write keeps the file there%s\n",
            mute ? " (muted)" : "");
}

static void lane_write_fails_no_file(bool mute)
{
   unsigned had = failures;
   fake_target(TARGET_NONE, 1, 1);
   if (run_download(false, mute))
   {
      CHECK(retro_atomic_load_acquire_int(&target) == TARGET_NONE,
            "the failed write left file state %d",
            retro_atomic_load_acquire_int(&target));
      CHECK(retired_status == -1, "the response was %d", retired_status);
      CHECK(string_is_equal(retired_err,
               "Download failed: cannot write the file."),
            "the failed write retired with \"%s\"", retired_err);
   }
   fake_target(TARGET_NONE, 0, 0);
   if (failures == had)
      fprintf(stderr, "[pass] a failed write leaves no file%s\n",
            mute ? " (muted)" : "");
}

/* A download answered with an error page: no file, and the start of
 * the page for the callback, as the native backend hands it. */
static void lane_download_error_body(void)
{
   unsigned had = failures;
   fake_target(TARGET_OLD, 0, 0);
   if (run_download_status(false, true, 404))
   {
      CHECK(retro_atomic_load_acquire_int(&writes) == 0,
            "an error page was written to the file %d times",
            retro_atomic_load_acquire_int(&writes));
      CHECK(retro_atomic_load_acquire_int(&target) == TARGET_OLD,
            "the existing file is now %d",
            retro_atomic_load_acquire_int(&target));
      CHECK(retired_status == 404 && retired_body && retired_len == 5,
            "the error retired with %d, body %s (%u bytes)", retired_status,
            retired_body ? "kept" : "dropped", (unsigned)retired_len);
   }
   fake_target(TARGET_NONE, 0, 0);
   if (failures == had)
      fprintf(stderr, "[pass] a download's error page reaches its callback\n");
}

/* A caller's staging file is written straight to, even over a file
 * already there: no temporary one beside it */
static void lane_download_staged(void)
{
   unsigned had = failures;
   fake_target(TARGET_OLD, 0, 0);
   staged = true;
   if (run_download(false, true))
   {
      CHECK(retro_atomic_load_acquire_int(&atomic_writes) == 0
            && retro_atomic_load_acquire_int(&writes) == 1
            && retro_atomic_load_acquire_int(&target) == TARGET_NEW
            && written_body == fetched_body,
            "the staging file took %d atomic of %d writes, now %d",
            retro_atomic_load_acquire_int(&atomic_writes),
            retro_atomic_load_acquire_int(&writes),
            retro_atomic_load_acquire_int(&target));
   }
   staged = false;
   fake_target(TARGET_NONE, 0, 0);
   if (failures == had)
      fprintf(stderr, "[pass] a staging file is written straight to\n");
}

/* Drive both early exits without a worker racing the cancellation. */
static void lane_early_exit(bool fail)
{
   retro_task_t *task;
   fail_start = fail;
   retro_atomic_store_release_int(&retired, 0);
   task = (retro_task_t*)task_push_http_transfer("http://example.invalid/x",
         true, NULL, on_done, NULL);
   fail_start = false;
   CHECK(task != NULL, "the task was not queued");
   if (!task)
      return;
   if (!fail)
   {
      abort_on_close = true;
      task_queue_cancel_task(task);
   }
   task_queue_check();
   CHECK(retro_atomic_load_acquire_int(&retired) && retired_status == -1
         && !retired_body && !in_flight && !abort_on_close,
         "unexpected early retirement state (start failure %d)", (int)fail);
   CHECK(string_is_equal(retired_err, fail ? "Internal error." : "Task cancelled."),
         "early exit reported %s", retired_err);
}

/* The request in flight has exactly these headers, name and value in
 * turn; then it is settled and retired. */
static void check_headers(const char *name, void *task,
      const char * const *want)
{
   size_t i;
   const char * const *got;

   CHECK(task && in_flight, "%s: the fetch did not start", name);
   if (!task || !in_flight)
      return;
   if ((got = in_flight->__attributes.requestHeaders))
   {
      for (i = 0; got[i] && want[i]; i++)
         CHECK(string_is_equal(got[i], want[i]),
               "%s: string %u is \"%.60s\" (%u), not \"%.60s\" (%u)", name,
               (unsigned)i, got[i], (unsigned)strlen(got[i]),
               want[i], (unsigned)strlen(want[i]));
      CHECK(!got[i] && !want[i], "%s: %s headers than expected", name,
            got[i] ? "more" : "fewer");
   }
   else
      CHECK(!*want, "%s: no headers", name);

   retro_atomic_store_release_int(&retired, 0);
   settle(200, "x");
   for (i = 0; i < 100 && !retro_atomic_load_acquire_int(&retired); i++)
      task_queue_check();
   CHECK(retro_atomic_load_acquire_int(&retired), "%s: did not retire", name);
}

static void lane_request_headers(void)
{
#define URL "http://example.invalid/h"
#define GET(h) task_push_http_transfer_with_headers(URL, true, NULL, h, on_done, NULL)
#define PUT(type, h) task_push_http_transfer_with_content(URL, "PUT", "b", 1, \
      type, true, false, h, on_done, NULL)
   static const char *const none[]     = { NULL };
   static const char *const pairs[]    = { "A", "1", "B", "http://h/a b", NULL };
   static const char *const empty[]    = { "X", "", "Y", "1", NULL };
   static const char *const typed[]    = { "Content-Type", "t/x", "A", "1", NULL };
   static const char *const type[]     = { "Content-Type", "t/x", NULL };
   static const char *const dest[]     = { "Overwrite", "F", "Destination", "http://h/d", "A", "1", NULL };
   const char *longer[]                = { "Content-Type", "t/x", "Authorization", NULL,
      "X-Last", "end", NULL };
   const char *far[]                   = { "Overwrite", "F", "Destination", NULL, NULL };
   unsigned had = failures;
   static char value[8193];
   static char blob[8300];

   check_headers("none",            GET(NULL), none);
   check_headers("an empty blob",   GET(""), none);
   check_headers("blank lines",     GET("\r\n\r\n"), none);
   check_headers("no colon",        GET("nothing here"), none);
   check_headers("CRLF",            GET("A: 1\r\nB: http://h/a b\r\n"), pairs);
   check_headers("bare LF",         GET("A:1\nB:   http://h/a b\n"), pairs);
   check_headers("no end of line",  GET("A: 1\r\nB: http://h/a b"), pairs);
   check_headers("malformed lines", GET("bad\r\nA: 1\r\n:v\r\nB: http://h/a b\r\n"), pairs);
   check_headers("an empty value",  GET("X:\r\nY: 1\r\n"), empty);
   check_headers("a type",          PUT("t/x", "A: 1\r\n"), typed);
   check_headers("a type alone",    PUT("t/x", NULL), type);
   check_headers("no type",         PUT(NULL, "A: 1\r\nB: http://h/a b\r\n"), pairs);
   check_headers("no type, no headers", PUT("", ""), none);
   check_headers("a move", task_push_webdav_move(URL, "http://h/d", true,
            "A: 1\r\n", on_done, NULL), dest);
   check_headers("a copy", task_push_webdav_copy(URL, "http://h/d", true,
            "A: 1\r\n", on_done, NULL), dest);

   /* A bearer token of thousands of characters, and what follows it */
   memset(value, 't', sizeof(value) - 1);
   longer[3] = value;
   far[3]    = value;
   snprintf(blob, sizeof(blob), "Authorization: %s\r\nX-Last: end\r\n", value);
   check_headers("a long value",       PUT("t/x", blob), longer);
   check_headers("a long destination", task_push_webdav_move(URL, value, true,
            NULL, on_done, NULL), far);

   /* A second GET of a URL in flight is refused, and frees its headers */
   {
      void *first = GET("A: 1\r\nB: http://h/a b\r\n");
      CHECK(!GET("A: 1\r\n"), "a duplicate GET was queued");
      check_headers("the first of two", first, pairs);
   }
   /* So is one past NAME_MAX_LENGTH */
   {
      static char url[NAME_MAX_LENGTH * 2];
      static char again[sizeof(url)];
      void *first;
      memset(url, 'u', sizeof(url) - 1);
      memcpy(url, URL, sizeof(URL) - 1);
      memcpy(again, url, sizeof(url));
      first = task_push_http_transfer(url, true, NULL, on_done, NULL);
      CHECK(!task_push_http_transfer(again, true, NULL, on_done, NULL),
            "a long duplicate GET was queued");
      check_headers("the first of two long ones", first, none);
   }
   if (failures == had)
      fprintf(stderr, "[pass] request headers\n");
#undef URL
#undef GET
#undef PUT
}

/* A tap on a staging file is handed the body the file is written from,
 * itself and whole, before the callback; an error page is not the file */
static void lane_download_tapped(void)
{
   unsigned had = failures;
   staged = tapped = true;
   if (run_download(false, true))
   {
      CHECK(retro_atomic_load_acquire_int(&tap_starts) == 1
            && retro_atomic_load_acquire_int(&tap_runs) == 1
            && !retro_atomic_load_acquire_int(&tap_late),
            "the tap was started %d times and handed %d runs, %s the callback",
            retro_atomic_load_acquire_int(&tap_starts),
            retro_atomic_load_acquire_int(&tap_runs),
            retro_atomic_load_acquire_int(&tap_late) ? "after" : "before");
      CHECK(tap_body == fetched_body && tap_len == 5
            && retro_atomic_load_acquire_int(&writes) == 1,
            "the tap was handed %u bytes%s", (unsigned)tap_len,
            tap_body == fetched_body ? "" : " of a copy");
   }
   if (run_download_status(false, true, 404))
      CHECK(!retro_atomic_load_acquire_int(&tap_starts)
            && !retro_atomic_load_acquire_int(&tap_runs),
            "the tap was handed an error page");
   staged = tapped = false;
   fake_target(TARGET_NONE, 0, 0);
   if (failures == had)
      fprintf(stderr, "[pass] a tap is handed what the staging file is\n");
}

int main(void)
{
   task_queue_init(true, NULL);
   lane_parks_until_settled();
   lane_download_written();
   lane_cancel_after_settle();
   lane_write_fails_over_file(false);
   lane_write_fails_over_file(true);
   lane_write_fails_no_file(false);
   lane_write_fails_no_file(true);
   lane_download_error_body();
   lane_download_staged();
   lane_download_tapped();
   task_queue_deinit();
   task_queue_unset_threaded();
   task_queue_init(false, NULL);
   lane_early_exit(true);
   lane_early_exit(false);
   lane_request_headers();
   task_queue_deinit();

   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   fprintf(stderr, "all lanes passed\n");
   return 0;
}
