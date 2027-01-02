/* Blocking cloud sync drivers (SMB, NFS) run on a worker thread.
 *
 * Their calls block on the network until done, and the sync used to
 * make them from its task handler - the frame loop itself with Threaded
 * Tasks off - so a slow or unreachable server froze the frontend for as
 * long as each call took. network/cloud_sync_driver.c now queues those
 * calls for one worker per sync and hands each result back through
 * cloud_sync_poll() on the caller's thread. Checked here against a
 * driver that blocks until the test lets it go:
 *
 * - every call returns at once while the driver is still blocked, and
 *   nothing completes until cloud_sync_poll() is called;
 * - handlers run on the polling thread, once each, in call order, and
 *   the driver sees the calls in that order, never two at a time;
 * - path and file names are copied: the caller's buffers can change
 *   straight after the call;
 * - success, the path given back and a read's RFILE reach the handler;
 *   a call the driver refuses without calling back fails, an upload's
 *   file going back to the handler to close;
 * - a sync whose BEGIN fails, and one that ends, let the worker go, and
 *   the next sync starts a new one, even one begun as the worker leaves;
 * - a poll given a budget runs the oldest result whatever the budget,
 *   and then only as many as the budget allows, in order;
 * - on exit, cloud_sync_deinit() waits for the call under way, drops
 *   the ones not started (closing an upload's file) without running
 *   their handlers, and gives up on a call stuck past its bound; that
 *   call's result, once it comes, is freed by the worker and never
 *   reaches a poll - not one of a sync begun after it either;
 * - a finished call wakes the task that polls, once its result is
 *   there to poll;
 * - a driver without the blocking flag is still called directly;
 * - cloud_sync_capture() runs the driver's capture hook on the calling
 *   thread, and is a no-op for a driver without one.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <rthreads/rthreads.h>
#include <features/features_cpu.h>
#include <compat/strl.h>
#include <streams/file_stream.h>

#include "../../../network/cloud_sync_driver.h"

/* what cloud_sync_driver.c links against, outside the test */
int driver_find_index(const char *label, const char *drv)
{ (void)label; (void)drv; return -1; }
char *char_list_new_special(int type, void *data)
{ (void)type; (void)data; return NULL; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_LOG_OUTPUT(const char *fmt, ...) { (void)fmt; }
cloud_sync_driver_t cloud_sync_webdav;

static retro_atomic_int_t wakes;
static retro_atomic_int_t woken;
void task_queue_wake(uint32_t ident)
{
   retro_atomic_store_release_int(&woken, (int)ident);
   retro_atomic_inc_int(&wakes);
}

/* The transfers are without an answer for a while */
static bool quiet;
bool task_http_quiet(void) { return quiet; }

/* As if the queue ran on the main thread, when it is not */
static bool threaded = true;
bool task_queue_is_threaded(void) { return threaded; }

static unsigned failures;
#define CHECK(cond, msg) \
   do { if (!(cond)) { printf("FAIL %d: %s\n", __LINE__, msg); failures++; } } while (0)

/* ---- the blocking driver ---- */

static slock_t *gate_lock;
static scond_t *gate_cond;
static unsigned gate_open;     /* calls allowed to finish */
static unsigned entered;       /* calls the driver has started */
static unsigned inside;        /* calls running right now */
static unsigned max_inside;
static char     seen[16][64];  /* calls in the order the driver saw them */
static bool     refuse;        /* return false without calling back */
static uintptr_t driver_thread;

static void drv_enter(const char *what, const char *path)
{
   slock_lock(gate_lock);
   snprintf(seen[entered & 15], sizeof(seen[0]), "%s:%s", what,
         path ? path : "-");
   entered++;
   inside++;
   if (inside > max_inside)
      max_inside = inside;
   driver_thread = sthread_get_current_thread_id();
   while (gate_open == 0)
      scond_wait(gate_cond, gate_lock);
   gate_open--;
   inside--;
   slock_unlock(gate_lock);
}

static void gate_release(unsigned n)
{
   slock_lock(gate_lock);
   gate_open += n;
   scond_broadcast(gate_cond);
   slock_unlock(gate_lock);
}

static void release_later(void *data)
{
   (void)data;
   retro_sleep(50);
   gate_release(1);
}

static unsigned entered_count(void)
{
   unsigned n;
   slock_lock(gate_lock);
   n = entered;
   slock_unlock(gate_lock);
   return n;
}

static bool drv_begin(cloud_sync_complete_handler_t cb, void *ud)
{
   drv_enter("begin", NULL);
   cb(ud, NULL, !refuse, NULL);
   return true;
}
static bool drv_end(cloud_sync_complete_handler_t cb, void *ud)
{
   drv_enter("end", NULL);
   cb(ud, NULL, true, NULL);
   return true;
}
static RFILE *const read_file = (RFILE*)(uintptr_t)0x1000;
/* The version the driver was handed, as it was on the way in; it leaves
 * its own */
static cloud_sync_version_t *version_seen;
static cloud_sync_version_t  version_was;
static void drv_version(cloud_sync_version_t *version, const char *leaves)
{
   version_seen = version;
   if (!version)
      return;
   version_was    = *version;
   version->known = true;
   strlcpy(version->etag, leaves, sizeof(version->etag));
}
static retro_atomic_int_t waited;
static bool drv_read(const char *path, const char *file,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *ud)
{
   char what[48];
   snprintf(what, sizeof(what), "read(%s)", file);
   drv_enter(what, path);
   if (!strcmp(path, "wait"))
   {
      retro_atomic_store_release_int(&waited,
            cloud_sync_wait(20) ? cloud_sync_wait(20000) ? 3 : 2 : 1);
      cb(ud, path, false, NULL);
      return true;
   }
   drv_version(version, "read");
   if (refuse)
      return false;
   cb(ud, path, true, strcmp(path, "missing") ? read_file : NULL);
   return true;
}
static bool drv_update(const char *path, RFILE *file,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *ud)
{
   drv_enter("update", path);
   drv_version(version, "written");
   if (refuse)
      return false;
   cb(ud, path, true, file);
   return true;
}
static bool drv_free(const char *path, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb,
      void *ud)
{
   drv_enter("free", path);
   drv_version(version, "");
   cb(ud, path, false, NULL);
   return true;
}

static unsigned other_frees;
static bool other_free(const char *path, cloud_sync_version_t *version,
      cloud_sync_complete_handler_t cb, void *ud)
{
   (void)version;
   other_frees++;
   cb(ud, path, true, NULL);
   return true;
}

static unsigned  captures;
static uintptr_t capture_thread;
static void drv_capture(void)
{
   captures++;
   capture_thread = sthread_get_current_thread_id();
}

static RFILE *const list_file = (RFILE*)(uintptr_t)0x3000;
static bool drv_list(const char *file, cloud_sync_complete_handler_t cb, void *ud)
{
   drv_enter("list", file);
   if (refuse)
      return false;
   cb(ud, NULL, true, list_file);
   return true;
}

static cloud_sync_driver_t blocking = {
   drv_begin, drv_end, drv_read, drv_update, drv_free, "blocking",
   CLOUD_SYNC_DRIVER_FLG_BLOCKING, drv_capture, drv_list
};

/* The worker's leaving hook: once armed, it begins the next sync right
 * there, from the worker's own thread. */
static retro_atomic_int_t leaving_arm;
static void on_done(void *ud, const char *path, bool success, RFILE *file);
void cloud_sync_test_worker_leaving(void)
{
   if (retro_atomic_exchange_int(&leaving_arm, 0))
      cloud_sync_begin(on_done, (void*)3);
}

/* ---- results as the handlers see them ---- */

typedef struct
{
   char      path[64];
   RFILE    *file;
   uintptr_t thread;
   int       tag;
   bool      success;
   bool      has_path;
} result_t;

static result_t results[16];
static unsigned nresults;

static void on_done(void *ud, const char *path, bool success, RFILE *file)
{
   result_t *r = &results[nresults++ & 15];
   r->tag      = (int)(intptr_t)ud;
   r->success  = success;
   r->has_path = path != NULL;
   r->file     = file;
   r->thread   = sthread_get_current_thread_id();
   snprintf(r->path, sizeof(r->path), "%s", path ? path : "");
}

/* A budget with @budget more results in it after the first. */
static bool budget_left(void *budget, size_t avail, size_t len)
{
   unsigned *left = (unsigned*)budget;
   (void)avail;
   (void)len;
   if (!*left)
      return false;
   (*left)--;
   return true;
}

/* polls until @n results have arrived, or about five seconds pass */
static bool wait_results(unsigned n)
{
   int i;
   for (i = 0; i < 5000 && nresults < n; i++)
   {
      cloud_sync_poll(NULL, NULL);
      if (nresults < n)
         retro_sleep(1);
   }
   return nresults == n;
}

static void reset(void)
{
   memset(results, 0, sizeof(results));
   memset(seen, 0, sizeof(seen));
   nresults = entered = max_inside = 0;
   refuse   = false;
}

/* ---- one that tells of a silent server ---- */

/* What becomes of each call made, in turn, the last one of all after it:
 * o done, s silent, f failed by the server's word, q failed without one,
 * r refused, n not made */
static const char *tell_script;
static char        tell_made[64];  /* the first letter of each path */
static char        tell_said[64];  /* the paths answered, capital on success */
static unsigned    tell_wrong;
static cloud_sync_complete_handler_t tell_late_cb;   /* ~ under way */
static void       *tell_late_ud;
static bool        tell_begins;    /* by the script; otherwise it does */

static void on_tell(void *ud, const char *path, bool success, RFILE *file)
{
   size_t n = strlen(tell_said);
   (void)path;
   if (!ud)
      return;
   tell_said[n]     = (char)((*(const char*)ud) - (success ? 'a' - 'A' : 0));
   tell_said[n + 1] = '\0';
   if (file)
      filestream_close(file);
}

static bool tell_call(const char *path, cloud_sync_version_t *v, RFILE *file,
      cloud_sync_complete_handler_t cb, void *ud)
{
   size_t n    = strlen(tell_made);
   char   what = *tell_script;
   if (tell_script[1])
      tell_script++;
   tell_made[n]     = path ? *path : 'l';
   tell_made[n + 1] = '\0';
   /* each time as it was asked for, whatever the last left */
   if (v && (!v->known || strcmp(v->etag, "v1") || v->refused))
      tell_wrong++;
   if (v)
   {
      v->known   = false;
      *v->etag   = '\0';
      v->refused = what == 'r';
   }
   if (file)
   {
      if (filestream_tell(file) != 0)
         tell_wrong++;
      filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_END);
   }
   if (what == 'n')
      return false;
   if (what == '~')
   {
      tell_late_cb = cb;
      tell_late_ud = ud;
      return true;
   }
   if (what == 's')
      cloud_sync_silent();
   else if (what == 'f')
      cloud_sync_heard();
   cb(ud, path, what == 'o', file);
   return true;
}
static bool tell_begin(cloud_sync_complete_handler_t cb, void *ud)
{
   if (tell_begins)
      return tell_call("g", NULL, NULL, cb, ud);
   cb(ud, NULL, true, NULL);
   return true;
}
static bool tell_read(const char *path, const char *file, cloud_sync_version_t *v,
      cloud_sync_complete_handler_t cb, void *ud)
{
   (void)v;
   if (strcmp(file, "/l"))
      tell_wrong++;
   return tell_call(path, NULL, NULL, cb, ud);
}
static bool tell_update(const char *path, RFILE *file, cloud_sync_version_t *v,
      cloud_sync_complete_handler_t cb, void *ud)
{
   return tell_call(path, v, file, cb, ud);
}
static bool tell_free(const char *path, cloud_sync_version_t *v,
      cloud_sync_complete_handler_t cb, void *ud)
{
   return tell_call(path, v, NULL, cb, ud);
}
static bool tell_list(const char *file, cloud_sync_complete_handler_t cb, void *ud)
{
   if (strcmp(file, "/l"))
      tell_wrong++;
   return tell_call(NULL, NULL, NULL, cb, ud);
}
static cloud_sync_driver_t tells = { tell_begin, NULL, tell_read, tell_update,
   tell_free, "tells", CLOUD_SYNC_DRIVER_FLG_VERSIONS | CLOUD_SYNC_DRIVER_FLG_TELLS,
   NULL, tell_list };

static void test_silent(void)
{
   /* a, d and m are files read, uploaded and the manifest read, b one
    * deleted, l the list and g the begin, G on the main thread. Those not made are told as failed at
    * once; what is after a / is called for once the rest is answered. */
   static const struct { const char *calls, *script, *made, *said; } c[] = {
      { "a",     "o",      "a",        "A" },
      { "abdml", "ffqrf",  "abdml",    "abdml" },
      /* held, and made again when there is an answer */
      { "a",     "so",     "aa",       "A" },
      { "d",     "so",     "dd",       "D" },
      { "l",     "so",     "ll",       "L" },
      { "a",     "sf",     "aa",       "a" },
      { "d",     "sr",     "dd",       "d" },
      { "a",     "sqqo",   "aaaa",     "A" },
      { "a",     "sn",     "aa",       "a" },
      /* what comes next waits too, and goes first */
      { "abd",   "so",     "abad",     "BAD" },
      { "abd",   "ssso",   "abdabd",   "ABD" },
      { "abd",   "sfn",    "abad",     "bad" },
      { "abm",   "so",     "abam",     "BAM" },
      /* once more after that */
      { "ab",    "sossoo", "abaaa",    "BA" },
      /* never: failed, the manifest is asked for yet, and no more */
      { "a/bm/m", "s",     "+m",       "abmm" },
      { "a/bm/bdm", "ss~o", "+mm",     "abMbdM" },
      { "m/am",  "s",      "+",        "mam" },
      /* a sync that begins; not without a thread */
      { "g/a",   "o",      "ga",       "GA" },
      { "g/a",   "sso",    "ggga",     "GA" },
      { "g",     "sf",     "gg",       "g" },
      { "g",     "sn",     "gg",       "g" },
      { "g",     "s",      "+",        "g" },
      { "G/G",   "so",     "gg",       "gG" }
   };
   static const char *const names[] = { "a.srm", "b.srm", CLOUD_SYNC_SERVER_MANIFEST, "d.srm" };
   char     tmp[] = "/tmp/cloudsync_silent_XXXXXX";
   int      fd    = mkstemp(tmp);
   unsigned i;

   if (write(fd, "SAVE", 4) != 4)
      tell_wrong++;
   close(fd);
   cloud_sync_state_get_ptr()->driver = &tells;
   cloud_sync_capture();
   for (i = 0; i <= sizeof(c) / sizeof(c[0]); i++)
   {
      static cloud_sync_version_t v[16];
      const char *call;
      unsigned    n = 0, k;
      char        script[16], *more;
      bool        waited = false;

      if (i == sizeof(c) / sizeof(c[0]))
      {
         /* held as RetroArch is closed: dropped, with its file */
         tell_script = "s";
         tell_begins = false;
         cloud_sync_begin(on_tell, NULL);
         cloud_sync_update("d.srm", filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE), NULL, on_tell, (void*)"d");
         *tell_said = '\0';
         cloud_sync_deinit(0);
         retro_sleep(30);
         cloud_sync_poll(NULL, NULL);
         CHECK(!*tell_said, "what is held is dropped on exit");
         break;
      }
      *tell_made = *tell_said = '\0';
      tell_wrong = 0;
      strlcpy(script, c[i].script, sizeof(script));
      if ((more = strchr(script, '~')))
         *more++ = '\0';
      tell_script = script;
      tell_begins = *c[i].calls == 'g' || *c[i].calls == 'G';
      if (!tell_begins)
         cloud_sync_begin(on_tell, NULL);
      for (call = c[i].calls; ; call++)
      {
         const char *path = *call == 'm' ? names[2] : *call == 'd' ? names[3]
            : *call == 'b' ? names[1] : names[0];
         bool made;
         if (!*call || *call == '/')
         {
            for (k = 0; k < 500 && strlen(tell_said) < n; k++)
            {
               retro_sleep(1);
               cloud_sync_poll(NULL, NULL);
            }
            if (!*call)
               break;
            continue;
         }
         if (*call == 'b' || *call == 'd')
         {
            memset(&v[n], 0, sizeof(v[n]));
            v[n].known = true;
            strlcpy(v[n].etag, "v1", sizeof(v[n].etag));
         }
         if (*call == 'm' && more)
            tell_script = more;
         threaded = *call != 'G';
         if (*call == 'g' || *call == 'G')
            made = cloud_sync_begin(on_tell, (void*)(threaded ? call : "g"));
         else if (*call == 'l')
            made = cloud_sync_list("/l", on_tell, (void*)call);
         else if (*call == 'b')
            made = cloud_sync_free(path, &v[n], on_tell, (void*)call);
         else if (*call == 'd')
         {
            RFILE *file = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE);
            if (!(made = cloud_sync_update(path, file, &v[n], on_tell, (void*)call)))
               filestream_close(file);
         }
         else
            made = cloud_sync_read(path, "/l", NULL, on_tell, (void*)call);
         if (!made)
            on_tell((void*)call, NULL, false, NULL);
         waited |= cloud_sync_server_status() == CLOUD_SYNC_SERVER_WAITS;
         n++;
      }
      {
         /* + for any number, of the first call or the manifest's */
         const char *made = tell_made, *want = c[i].made;
         if (*want == '+')
         {
            CHECK(made[0] == *c[i].calls && made[1] == made[0], "tried again before it is given up");
            while (*made == *c[i].calls && c[i].made[1])
               made++;
            if (!c[i].made[1])
               made += strlen(made);
            want++;
         }
         if (strcmp(made, want) || strcmp(tell_said, c[i].said) || tell_wrong)
            printf("case %u: made \"%s\", said \"%s\", %u wrong\n", i, tell_made, tell_said, tell_wrong);
         CHECK(!strcmp(made, want), "the calls made to a silent server");
         CHECK(!strcmp(tell_said, c[i].said), "what is told of them");
         CHECK(!tell_wrong, "made again as asked for at first");
         CHECK(waited == (*c[i].script == 's' && *c[i].calls != 'G'), "the user is told that it waits");
         CHECK((cloud_sync_server_status() == CLOUD_SYNC_SERVER_LOST)
               == (*c[i].made == '+' && !more), "and what for in vain");
      }
   }
   remove(tmp);

   /* no answer for a while, which is for one that is asked */
   *tell_said  = '\0';
   tell_begins = false;
   cloud_sync_begin(on_tell, NULL);
   tell_script = "~";
   quiet       = true;
   CHECK(cloud_sync_server_status() == CLOUD_SYNC_SERVER_OK, "nothing is asked for");
   cloud_sync_read("a.srm", "/l", NULL, on_tell, (void*)"a");
   CHECK(cloud_sync_server_status() == CLOUD_SYNC_SERVER_WAITS, "the user is told before it is given up");
   tell_late_cb(tell_late_ud, "a.srm", true, NULL);
   CHECK(!strcmp(tell_said, "A") && cloud_sync_server_status() == CLOUD_SYNC_SERVER_OK, "it came");
   quiet       = false;
   cloud_sync_state_get_ptr()->driver = &blocking;
   cloud_sync_capture();
}

int main(void)
{
   uintptr_t me = sthread_get_current_thread_id();
   char      path[64], local[64];
   RFILE    *upload_file = (RFILE*)(uintptr_t)0x2000;
   sthread_t *releaser;
   int       i;

   retro_atomic_int_init(&wakes, 0);
   retro_atomic_int_init(&woken, 0);
   gate_lock = slock_new();
   gate_cond = scond_new();
   cloud_sync_state_get_ptr()->driver = &blocking;
   cloud_sync_capture();

   /* a whole sync, every call returning while the driver blocks */
   reset();
   CHECK(cloud_sync_begin(on_done, (void*)1), "begin queued");
   strcpy(path, "saves/a.srm");
   strcpy(local, "/local/a.srm");
   CHECK(cloud_sync_read(path, local, NULL, on_done, (void*)2), "read queued");
   strcpy(path, "XXXXXXXXXXX");
   strcpy(local, "XXXXXXXXXXXX");
   CHECK(cloud_sync_read("missing", "/local/m", NULL, on_done, (void*)3), "read queued");
   CHECK(cloud_sync_update("saves/b.srm", upload_file, NULL, on_done, (void*)4), "update queued");
   CHECK(cloud_sync_free("saves/c.srm", NULL, on_done, (void*)5), "free queued");
   CHECK(cloud_sync_end(on_done, (void*)6), "end queued");

   for (i = 0; i < 2000 && entered_count() == 0; i++)
      retro_sleep(1);
   CHECK(entered_count() == 1, "driver blocked inside the first call");
   cloud_sync_poll(NULL, NULL);
   CHECK(nresults == 0, "nothing completes while the driver blocks");

   gate_release(6);
   CHECK(wait_results(6), "every call completes");
   for (i = 0; i < 6; i++)
   {
      CHECK(results[i].tag == i + 1, "handlers run in call order");
      CHECK(results[i].thread == me, "handlers run on the polling thread");
   }
   CHECK(driver_thread != me, "driver ran on another thread");
   CHECK(max_inside == 1, "one call at a time");
   CHECK(!strcmp(seen[0], "begin:-")
         && !strcmp(seen[1], "read(/local/a.srm):saves/a.srm")
         && !strcmp(seen[2], "read(/local/m):missing")
         && !strcmp(seen[3], "update:saves/b.srm")
         && !strcmp(seen[4], "free:saves/c.srm")
         && !strcmp(seen[5], "end:-"), "driver saw the calls in order, names copied");
   CHECK(results[0].success && !results[0].has_path, "begin result");
   CHECK(results[1].success && results[1].file == read_file
         && !strcmp(results[1].path, "saves/a.srm"), "read result");
   CHECK(results[2].success && !results[2].file, "missing file result");
   CHECK(results[3].success && results[3].file == upload_file, "update result");
   CHECK(!results[4].success && results[4].has_path, "failed free result");
   CHECK(results[5].success, "end result");
   cloud_sync_poll(NULL, NULL);
   CHECK(nresults == 6, "each handler runs once");

   /* a finished call wakes the poller, with its result ready */
   reset();
   cloud_sync_wake_set(77);
   retro_atomic_store_release_int(&wakes, 0);
   cloud_sync_begin(on_done, (void*)1);
   gate_release(1);
   for (i = 0; i < 5000 && !retro_atomic_load_acquire_int(&wakes); i++)
      retro_sleep(1);
   CHECK(retro_atomic_load_acquire_int(&wakes) == 1
         && retro_atomic_load_acquire_int(&woken) == 77, "a finished call wakes the poller");
   cloud_sync_poll(NULL, NULL);
   CHECK(nresults == 1 && results[0].success, "its result is there when woken");
   cloud_sync_end(on_done, (void*)2);
   gate_release(1);
   CHECK(wait_results(2), "end after the woken begin");

   /* refused calls fail; the upload's file goes back to be closed */
   reset();
   cloud_sync_begin(on_done, (void*)1);
   gate_release(1);
   CHECK(wait_results(1) && results[0].success, "second sync begins on a new worker");
   refuse = true;
   cloud_sync_read("saves/a.srm", "/l", NULL, on_done, (void*)2);
   cloud_sync_update("saves/b.srm", upload_file, NULL, on_done, (void*)3);
   gate_release(2);
   CHECK(wait_results(3), "refused calls complete");
   CHECK(!results[1].success && !results[1].file, "refused read fails");
   CHECK(!results[2].success && results[2].file == upload_file, "refused update hands its file back");
   refuse = false;
   cloud_sync_end(on_done, (void*)4);
   gate_release(1);
   CHECK(wait_results(4), "end after refusals");

   /* a failed BEGIN ends the sync; the next one still runs */
   reset();
   refuse = true;
   cloud_sync_begin(on_done, (void*)1);
   gate_release(1);
   CHECK(wait_results(1) && !results[0].success, "failed begin");
   refuse = false;
   cloud_sync_begin(on_done, (void*)2);
   cloud_sync_end(on_done, (void*)3);
   gate_release(2);
   CHECK(wait_results(3) && results[1].success && results[2].success,
         "a sync after a failed begin");

   /* a burst of results is spread over the polls by the budget */
   reset();
   {
      unsigned left;
      cloud_sync_begin(on_done, (void*)1);
      cloud_sync_read("saves/a.srm", "/l", NULL, on_done, (void*)2);
      cloud_sync_read("saves/b.srm", "/l", NULL, on_done, (void*)3);
      cloud_sync_end(on_done, (void*)4);
      gate_release(4);
      for (i = 0; i < 5000 && entered_count() < 4; i++)
         retro_sleep(1);
      /* the worker queues END's result just after the driver returns */
      retro_sleep(50);
      left = 0;
      cloud_sync_poll(budget_left, &left);
      CHECK(nresults == 1 && results[0].tag == 1,
            "a spent budget still runs the oldest result, and only it");
      left = 1;
      cloud_sync_poll(budget_left, &left);
      CHECK(nresults == 3 && results[1].tag == 2 && results[2].tag == 3,
            "one more for each unit of budget, in order");
      cloud_sync_poll(NULL, NULL);
      CHECK(nresults == 4 && results[3].tag == 4, "no budget runs the rest");
   }

   /* a sync begun just as the last one's worker decides to leave */
   reset();
   retro_atomic_store_release_int(&leaving_arm, 1);
   gate_release(3);
   cloud_sync_begin(on_done, (void*)1);
   cloud_sync_end(on_done, (void*)2);
   CHECK(wait_results(3) && results[2].tag == 3,
         "a sync begun as the worker leaves gets a worker");
   cloud_sync_end(on_done, (void*)4);
   gate_release(1);
   CHECK(wait_results(4), "and ends");

   test_silent();

   /* exit: a driver between two tries is not waited for */
   reset();
   {
      retro_time_t t0;
      gate_release(2);
      cloud_sync_begin(on_done, (void*)1);
      cloud_sync_read("wait", "/l", NULL, on_done, (void*)2);
      retro_sleep(200);
      CHECK(!retro_atomic_load_acquire_int(&waited), "it waits");
      t0 = cpu_features_get_time_usec();
      cloud_sync_deinit(5000);
      CHECK(cpu_features_get_time_usec() - t0 < 1000000, "deinit ends the wait");
      CHECK(retro_atomic_load_acquire_int(&waited) == 2, "which says so");
   }

   /* exit: the call under way finishes, the rest are dropped */
   reset();
   {
      char   tmp[] = "/tmp/cloudsync_async_XXXXXX";
      int    fd    = mkstemp(tmp);
      RFILE *up;
      retro_time_t t0;
      if (fd >= 0)
         close(fd);
      up = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(up != NULL, "upload file opened");
      cloud_sync_begin(on_done, (void*)1);
      cloud_sync_read("saves/a.srm", "/l", NULL, on_done, (void*)2);
      cloud_sync_update("saves/b.srm", up, NULL, on_done, (void*)3);
      for (i = 0; i < 2000 && entered_count() == 0; i++)
         retro_sleep(1);
      /* the blocked call is let go only once deinit holds the queue */
      releaser = sthread_create(release_later, NULL);
      t0 = cpu_features_get_time_usec();
      cloud_sync_deinit(1000);
      sthread_join(releaser);
      CHECK(cpu_features_get_time_usec() - t0 < 900000, "deinit returned once the call finished");
      CHECK(entered_count() == 1, "calls not started were dropped");
      cloud_sync_poll(NULL, NULL);
      CHECK(nresults == 0, "no handler runs after deinit");
      /* LeakSanitizer reports the upload's RFILE if it was not closed */
      unlink(tmp);
   }

   /* A file's version goes to a driver that keeps them, the caller's own
    * on the worker too; any other is handed none, and none is known */
   for (i = 0; i < 2; i++)
   {
      cloud_sync_version_t v;
      reset();
      blocking.flags = CLOUD_SYNC_DRIVER_FLG_BLOCKING
         | (i ? CLOUD_SYNC_DRIVER_FLG_VERSIONS : 0);
      memset(&v, 0xff, sizeof(v));
      v.keep = false;
      v.known = v.refused = true;
      strcpy(v.etag, "mine");
      cloud_sync_update("saves/b.srm", upload_file, &v, on_done, (void*)1);
      gate_release(1);
      CHECK(wait_results(1), "the update completes");
      if (i)
         CHECK(version_seen == &v && version_was.known && !version_was.refused
               && !strcmp(version_was.etag, "mine") && !strcmp(v.etag, "written"),
               "the driver replaces the version named, and names the new one");
      else
         CHECK(!version_seen && !v.known && !v.refused && !*v.etag,
               "no versions kept: none handed over, none known");
      v.known = v.refused = true;
      strcpy(v.etag, "mine");
      cloud_sync_read("saves/a.srm", "/l", &v, on_done, (void*)2);
      gate_release(1);
      CHECK(wait_results(2), "the read completes");
      if (i)
         CHECK(version_seen == &v && !version_was.known && !version_was.refused
               && !*version_was.etag && !strcmp(v.etag, "read"),
               "a read starts from nothing known, and names what it read");
      else
         CHECK(!version_seen && !v.known && !v.refused && !*v.etag,
               "no versions kept: a read knows none");
      cloud_sync_update("saves/b.srm", upload_file, NULL, on_done, (void*)3);
      gate_release(1);
      CHECK(wait_results(3) && !version_seen, "and none given is none");
      /* a free as an update; and what a reader has is the driver's to
       * see, never what an earlier answer said of it */
      v.known = v.refused = v.same = true;
      strcpy(v.etag, "mine");
      strcpy(v.have, "had");
      cloud_sync_free("saves/b.srm", &v, on_done, (void*)4);
      gate_release(1);
      CHECK(wait_results(4), "the free completes");
      if (i)
         CHECK(version_seen == &v && version_was.known && !version_was.refused
               && !version_was.same && !strcmp(version_was.etag, "mine"),
               "the driver removes the version named");
      else
         CHECK(!version_seen && !v.known && !v.refused && !v.same && !*v.etag,
               "no versions kept: a free is handed none");
      v.same = v.keep = v.known = true;
      strcpy(v.etag, "mine");
      cloud_sync_read("saves/a.srm", "/l", &v, on_done, (void*)5);
      gate_release(1);
      CHECK(wait_results(5) && !strcmp(v.have, "had"), "what the reader has stays");
      CHECK(!i || (version_was.known && !strcmp(version_was.etag, "mine")),
            "a read that may have a part of the file is told of which version");
      v.keep = false;
      if (i)
         CHECK(version_seen == &v && !version_was.same && !strcmp(version_was.have, "had"),
               "and the driver sees it, with no answer yet");
      else
         CHECK(!version_seen && !v.same, "no versions kept: nothing is the same");
      cloud_sync_deinit(2000);
   }
   blocking.flags = CLOUD_SYNC_DRIVER_FLG_BLOCKING;

   /* A driver that only takes a file's MD5 as it reads or sends it is
    * handed the version for that, and for nothing else */
   {
      cloud_sync_version_t v;
      reset();
      blocking.flags = CLOUD_SYNC_DRIVER_FLG_BLOCKING | CLOUD_SYNC_DRIVER_FLG_HASHES;
      memset(&v, 0, sizeof(v));
      v.known = true;
      strcpy(v.etag, "mine");
      strcpy(v.md5, "stale");
      cloud_sync_read("saves/a.srm", "/l", &v, on_done, (void*)1);
      gate_release(1);
      CHECK(wait_results(1) && version_seen == &v && !*version_was.md5
            && !version_was.known, "a read hands it over, with no MD5 yet");
      v.known = true;
      strcpy(v.etag, "mine");
      strcpy(v.md5, "stale");
      cloud_sync_update("saves/b.srm", upload_file, &v, on_done, (void*)2);
      gate_release(1);
      CHECK(wait_results(2) && version_seen == &v && !*version_was.md5
            && !version_was.known && !*version_was.etag,
            "as does an update, with no version to go by");
      cloud_sync_free("saves/b.srm", &v, on_done, (void*)3);
      gate_release(1);
      CHECK(wait_results(3) && !version_seen, "nor a free");
      cloud_sync_deinit(2000);
      blocking.flags = CLOUD_SYNC_DRIVER_FLG_BLOCKING;
   }

   /* The list of the server's files is made on the worker as any call,
    * and a driver without one has none */
   reset();
   strcpy(local, "/local/list");
   CHECK(cloud_sync_list(local, on_done, (void*)1), "list queued");
   strcpy(local, "XXXXXXXXXXX");
   for (i = 0; i < 2000 && entered_count() == 0; i++)
      retro_sleep(1);
   cloud_sync_poll(NULL, NULL);
   CHECK(nresults == 0, "nothing completes while the driver blocks");
   gate_release(1);
   CHECK(wait_results(1) && results[0].tag == 1 && results[0].success
         && results[0].file == list_file && !results[0].has_path
         && results[0].thread == me && driver_thread != me,
         "the list is the worker's to make and the poller's to hear of");
   CHECK(!strcmp(seen[0], "list:/local/list"), "by the name given, copied");
   blocking.cloud_sync_list = NULL;
   CHECK(!cloud_sync_list("/local/list", on_done, (void*)2), "no list, no call");
   blocking.cloud_sync_list = drv_list;
   cloud_sync_deinit(2000);

   /* exit with a call stuck: the wait gives up at its bound */
   reset();
   {
      retro_time_t t0, took;
      cloud_sync_begin(on_done, (void*)1);
      for (i = 0; i < 2000 && entered_count() == 0; i++)
         retro_sleep(1);
      t0   = cpu_features_get_time_usec();
      cloud_sync_deinit(100);
      took = cpu_features_get_time_usec() - t0;
      CHECK(took >= 90000 && took < 2000000, "deinit gives up at its bound");
      /* A sync begun while the abandoned call is still stuck: the same
       * worker serves it once that call ends, and the old result must
       * not come back through this sync's polls. */
      cloud_sync_begin(on_done, (void*)7);
      gate_release(2);
      CHECK(wait_results(1) && results[0].tag == 7,
            "a later sync gets its own result");
      for (i = 0; i < 100; i++)
      {
         cloud_sync_poll(NULL, NULL);
         retro_sleep(1);
      }
      CHECK(nresults == 1, "and never the abandoned one's");
      cloud_sync_end(on_done, (void*)8);
      gate_release(1);
      CHECK(wait_results(2) && results[1].tag == 8, "the later sync ends");
      /* the stuck call ended on its own and the worker leaves */
      t0 = cpu_features_get_time_usec();
      cloud_sync_deinit(2000);
      CHECK(cpu_features_get_time_usec() - t0 < 1900000, "the stuck call ended after release");
      cloud_sync_poll(NULL, NULL);
      CHECK(nresults == 2, "a late result is dropped, not handed back");
   }

   /* a driver without the flag is called directly */
   reset();
   blocking.flags = 0;
   gate_release(1);
   CHECK(cloud_sync_free("direct", NULL, on_done, (void*)9), "direct call");
   CHECK(nresults == 1 && results[0].tag == 9 && results[0].thread == me
         && driver_thread == me, "direct call completes inline on this thread");

   /* another driver is selected while a sync runs: its calls go on to the
    * one it was queued with, and those of the next sync to the other */
   {
      static cloud_sync_driver_t other;
      reset();
      other           = blocking;
      other.cloud_sync_free = other_free;
      other.transfers = 9;
      cloud_sync_state_get_ptr()->driver = &other;
      gate_release(1);
      CHECK(cloud_sync_free("its own", NULL, on_done, (void*)1)
            && entered_count() == 1 && !other_frees,
            "a sync's calls stay with its driver");
      CHECK(cloud_sync_transfers() == 5, "and what that one allows");
      cloud_sync_capture();
      CHECK(cloud_sync_free("the next", NULL, on_done, (void*)2)
            && other_frees == 1 && cloud_sync_transfers() == 9,
            "the next sync's go to the driver selected");
      cloud_sync_state_get_ptr()->driver = &blocking;
   }

   /* the settings a driver's calls read are copied on the caller's
    * thread, once per sync, and a driver without the hook is skipped */
   captures = 0;
   cloud_sync_capture();
   CHECK(captures == 1 && capture_thread == me,
         "capture runs once, on the calling thread");
   blocking.cloud_sync_capture = NULL;
   cloud_sync_capture();
   CHECK(captures == 1, "a driver without a capture hook is left alone");

   /* let the last worker leave before the process does */
   retro_sleep(50);
   slock_free(gate_lock);
   scond_free(gate_cond);
   if (failures)
   {
      printf("[FAIL] cloudsync_async_test: %u failure(s)\n", failures);
      return 1;
   }
   printf("[pass] cloudsync_async_test\n");
   return 0;
}
