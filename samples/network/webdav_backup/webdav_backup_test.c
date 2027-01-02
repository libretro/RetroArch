/* Harness for the WebDAV upload backup.
 *
 * With destructive sync off, cloud sync promises not to throw away the
 * server's copy of a file.  A delete kept that promise - WebDAV moved
 * the file into deleted/ - but an upload did not: it overwrote the
 * server's copy in place, so the one change most likely to lose a save
 * (an older or broken save from another device replacing a good one)
 * left nothing behind.
 *
 * An upload now copies the server's file to deleted/<path>-<time>
 * first, and only then PUTs.  COPY rather than MOVE, so the server
 * keeps its file until the PUT replaces it.  The test plays the
 * server and checks, request by request:
 *
 * - the backup is taken before the PUT, into deleted/, with the same
 *   naming a delete uses;
 * - a 404 (nothing on the server yet) is not an error;
 * - a backup that fails stops the upload, reported once, with no PUT;
 * - destructive sync, and the server manifest, which is rewritten
 *   every sync, are not backed up;
 * - the COPY and the PUT each get their own Digest retry.
 *
 * Includes the driver's translation unit so the paths are tested as
 * shipped rather than as a copy that can drift from them.
 */

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>

#include <boolean.h>
#include <streams/file_stream.h>

/* N: the driver's Nth malloc from here on fails, and 0 none */
static unsigned fail_alloc;
static void *test_malloc(size_t size)
{
   return fail_alloc && --fail_alloc == 0 ? NULL : malloc(size);
}
#define malloc test_malloc
#include "../../../network/cloud_sync/webdav.c"
#undef malloc

#include "stubs_retroarch.h"

#define BASE       "http://127.0.0.1/dav/"
#define MAX_STEPS  32

static unsigned failures = 0;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: ", __FILE__, __LINE__); \
         printf(__VA_ARGS__); \
         printf("\n"); \
         failures++; \
      } \
   } while (0)

/* What the scripted server answers.  copy[] and put[] are consumed in
 * order, one per request; everything else gets 201. */
typedef struct
{
   int copy[4];
   int put[4];
} script_t;

typedef struct
{
   char     trace[MAX_STEPS][600];
   unsigned steps;
   unsigned calls;
   bool     success;
} run_t;

/* header block: the line, its NUL, the closing NUL */
static char challenge_headers[] =
      "WWW-Authenticate: Digest realm=\"dav\", nonce=\"6f2a\", "
      "qop=\"auth\", algorithm=MD5\0";

static void on_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   run_t *run = (run_t*)user_data;
   (void)path; (void)file;
   run->calls++;
   run->success = success;
}

static const char *rel(const char *url)
{
   return strncmp(url, BASE, sizeof(BASE) - 1) ? url : url + sizeof(BASE) - 1;
}

/* The settings as they are now are the sync's */
static void capture(void)
{
   if (cloud_sync_webdav.cloud_sync_capture)
      cloud_sync_webdav.cloud_sync_capture();
}

static void run_update(const char *path, bool destructive,
      const script_t *script, run_t *run, const char *tmp)
{
   http_transfer_data_t resp;
   webdav_state_t *webdav_st = webdav_state_get_ptr();
   unsigned ncopy = 0, nput = 0;
   RFILE *rfile;

   memset(run, 0, sizeof(*run));
   config_get_ptr()->bools.cloud_sync_destructive = destructive;
   capture();

   /* A fresh sync, as webdav_sync_begin() leaves it: basic auth until
    * a Digest challenge says otherwise, no collections known yet. */
   webdav_cleanup_digest();
   webdav_st->basic = true;

   webdav_dirs_free(webdav_st);

   rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);

   stub_has_pending       = false;
   stub_pending.overlapped = false;
   webdav_update(path, rfile, NULL, on_done, run);

   while (stub_has_pending && run->steps < MAX_STEPS)
   {
      stub_request_t req = stub_pending;
      int status         = 201;

      stub_has_pending = false;
      if (req.dest[0])
         snprintf(run->trace[run->steps], sizeof(run->trace[0]),
               "%s %s -> %s", req.method, rel(req.url), rel(req.dest));
      else
         snprintf(run->trace[run->steps], sizeof(run->trace[0]),
               "%s %s", req.method, rel(req.url));
      run->steps++;

      if (!strcmp(req.method, "COPY") && ncopy < 4 && script->copy[ncopy])
         status = script->copy[ncopy++];
      else if (!strcmp(req.method, "PUT") && nput < 4 && script->put[nput])
         status = script->put[nput++];

      memset(&resp, 0, sizeof(resp));
      resp.status  = status;
      resp.headers = (status == 401) ? challenge_headers : NULL;
      req.cb(NULL, &resp, req.user_data, NULL);
   }

   CHECK(!stub_pending.overlapped, "%s: requests overlapped", path);
   filestream_close(rfile);
}

static int find_step(const run_t *run, const char *prefix, unsigned from)
{
   unsigned i;
   for (i = from; i < run->steps; i++)
      if (!strncmp(run->trace[i], prefix, strlen(prefix)))
         return (int)i;
   return -1;
}

static unsigned count_steps(const run_t *run, const char *prefix)
{
   unsigned i, n = 0;
   for (i = 0; i < run->steps; i++)
      if (!strncmp(run->trace[i], prefix, strlen(prefix)))
         n++;
   return n;
}

static void dump(const char *what, const run_t *run)
{
   unsigned i;
   printf("  %s:\n", what);
   for (i = 0; i < run->steps; i++)
      printf("    %s\n", run->trace[i]);
}

/* "COPY saves/a.srm -> deleted/saves/a.srm-yymmdd-hhmmss" */
static bool backup_named_like_delete(const char *step)
{
   static const char want[] = "COPY saves/a.srm -> deleted/saves/a.srm-";
   const char *p = step + sizeof(want) - 1;
   int i;
   if (strncmp(step, want, sizeof(want) - 1))
      return false;
   for (i = 0; i < 13; i++)
      if (i == 6 ? p[i] != '-' : !isdigit((unsigned char)p[i]))
         return false;
   return p[13] == '\0';
}

static void test_backup_then_put(const char *tmp)
{
   script_t script = {{0}, {0}};
   run_t    run;
   int      copy, put;

   run_update("saves/a.srm", false, &script, &run, tmp);
   dump("non-destructive upload", &run);

   copy = find_step(&run, "COPY ", 0);
   put  = find_step(&run, "PUT saves/a.srm", 0);
   CHECK(copy >= 0, "non-destructive upload must back up the server copy");
   CHECK(put >= 0, "non-destructive upload must still upload");
   CHECK(copy < 0 || put < 0 || copy < put, "backup must come before the PUT");
   CHECK(copy < 0 || backup_named_like_delete(run.trace[copy]),
         "backup must go to deleted/<path>-<yymmdd-hhmmss>, got \"%s\"",
         copy < 0 ? "" : run.trace[copy]);
   CHECK(find_step(&run, "MKCOL deleted/saves/", 0) >= 0
         && (copy < 0 || find_step(&run, "MKCOL deleted/saves/", 0) < copy),
         "deleted/saves/ must exist before the COPY");
   CHECK(!count_steps(&run, "MOVE") && !count_steps(&run, "DELETE"),
         "the server copy must be copied, never moved or deleted");
   CHECK(run.calls == 1 && run.success,
         "non-destructive upload must report success once");
}

static void test_nothing_to_back_up(const char *tmp)
{
   script_t script = {{404}, {0}};
   run_t    run;

   run_update("saves/a.srm", false, &script, &run, tmp);
   CHECK(count_steps(&run, "PUT saves/a.srm") == 1,
         "404 on the backup (no server copy yet) must still upload");
   CHECK(run.calls == 1 && run.success,
         "404 on the backup must report success once");
}

static void test_backup_fails(const char *tmp)
{
   script_t script = {{500}, {0}};
   run_t    run;

   run_update("saves/a.srm", false, &script, &run, tmp);
   CHECK(!count_steps(&run, "PUT"),
         "a failed backup must stop the upload");
   CHECK(run.calls == 1 && !run.success,
         "a failed backup must report failure once");
}

static void test_destructive(const char *tmp)
{
   script_t script = {{0}, {0}};
   run_t    run;

   run_update("saves/a.srm", true, &script, &run, tmp);
   CHECK(!count_steps(&run, "COPY") && !count_steps(&run, "MKCOL deleted/"),
         "destructive sync must not back up");
   CHECK(count_steps(&run, "PUT saves/a.srm") == 1 && run.calls == 1
         && run.success, "destructive sync must upload once");
}

static void test_manifest(const char *tmp)
{
   script_t script = {{0}, {0}};
   run_t    run;

   run_update(CLOUD_SYNC_SERVER_MANIFEST, false, &script, &run, tmp);
   CHECK(!count_steps(&run, "COPY") && !count_steps(&run, "MKCOL"),
         "the server manifest must not be backed up");
   CHECK(count_steps(&run, "PUT " CLOUD_SYNC_SERVER_MANIFEST) == 1
         && run.calls == 1 && run.success,
         "the server manifest must upload once");
}

static void test_each_request_reauths(const char *tmp)
{
   script_t script = {{401, 201}, {401, 201}};
   run_t    run;

   run_update("saves/a.srm", false, &script, &run, tmp);
   dump("challenge on COPY and on PUT", &run);
   CHECK(count_steps(&run, "COPY") == 2,
         "COPY must get its own Digest retry");
   CHECK(count_steps(&run, "PUT") == 2,
         "PUT must get its own Digest retry after the COPY used one");
   CHECK(run.calls == 1 && run.success,
         "one challenge each must still succeed, once");
}

static void test_collection_cache(void)
{
   webdav_state_t *st = webdav_state_get_ptr();
   char url[64];
   unsigned i;
   /* The mkdir walker reuses its URL buffer between requests. */
   for (i = 64; i > 0; i--)
   {
      snprintf(url, sizeof(url), BASE "saves/%02u/", i);
      webdav_dir_remember(url);
      webdav_dir_remember(url);
   }
   CHECK(st->offsets_size.count == 64, "remember each collection once");
   for (i = 1; i <= 64; i++)
   {
      snprintf(url, sizeof(url), BASE "saves/%02u/", i);
      CHECK(webdav_dir_find(st, url, NULL), "remembered collection %u", i);
   }
   CHECK(!webdav_dir_find(st, BASE "Saves/01/", NULL), "URL case matters");
   webdav_dirs_free(st);
   CHECK(!webdav_dir_find(st, BASE "saves/01/", NULL), "reset clears collections");
}

/* Answers a MOVE or DELETE with @status and the rest with 201; the first
 * @challenge request, if any, gets a Digest challenge first */
static void serve_all(run_t *run, int status, const char *challenge)
{
   while (stub_has_pending && run->steps < MAX_STEPS)
   {
      http_transfer_data_t resp;
      stub_request_t req = stub_pending;
      bool last          = !strcmp(req.method, "MOVE")
                        || !strcmp(req.method, "DELETE");

      stub_has_pending = false;
      snprintf(run->trace[run->steps++], sizeof(run->trace[0]),
            "%s %s", req.method, rel(req.url));
      memset(&resp, 0, sizeof(resp));
      resp.status = last ? status : 201;
      if (challenge && !strcmp(req.method, challenge))
      {
         challenge    = NULL;
         resp.status  = 401;
         resp.headers = challenge_headers;
      }
      req.cb(NULL, &resp, req.user_data, NULL);
   }
}

static void start_fresh(run_t *run, bool destructive)
{
   webdav_state_t *webdav_st = webdav_state_get_ptr();
   memset(run, 0, sizeof(*run));
   config_get_ptr()->bools.cloud_sync_destructive = destructive;
   capture();
   webdav_cleanup_digest();
   webdav_st->basic        = true;
   webdav_dirs_free(webdav_st);
   stub_has_pending        = false;
   stub_fail_start         = 0;
}

/* A file that is already gone from the server is removed */
static void test_delete_already_gone(void)
{
   static const int status[] = { 204, 404, 410, 403, 409, 500 };
   unsigned i, destructive;
   run_t    run;

   for (destructive = 0; destructive < 2; destructive++)
      for (i = 0; i < sizeof(status) / sizeof(status[0]); i++)
      {
         bool want = status[i] == 204 || status[i] == 404 || status[i] == 410;
         start_fresh(&run, destructive != 0);
         CHECK(webdav_delete("saves/a.srm", NULL, on_done, &run), "delete must start");
         serve_all(&run, status[i], NULL);
         CHECK(run.calls == 1 && run.success == want,
               "%s: %d must report %s once, got %u reports, success %d",
               destructive ? "DELETE" : "MOVE", status[i],
               want ? "success" : "failure", run.calls, run.success);
      }
}

static void reply(int status, char *headers);

/* nginx's own WebDAV module has no OPTIONS, and says 405 to making a
 * collection that is there: that is enough to upload with. Where OPTIONS
 * fails in another way, there is no sync. */
static void test_no_options(const char *tmp)
{
   static const struct { int status; bool ok; } c[] = {
      { 405, true }, { 501, true }, { 404, false }, { 403, false }, { 500, false }
   };
   settings_t *settings = config_get_ptr();
   unsigned    i;
   run_t       run;

   strlcpy(settings->arrays.webdav_url, "http://example.invalid/dav/",
         sizeof(settings->arrays.webdav_url));
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      RFILE *rfile;
      start_fresh(&run, true);
      CHECK(webdav_sync_begin(on_done, &run), "begin must start");
      reply(c[i].status, NULL);
      CHECK(!stub_has_pending && run.calls == 1 && run.success == c[i].ok,
            "OPTIONS answered %d: %u reports, success %d", c[i].status,
            run.calls, run.success);
      if (!c[i].ok)
         continue;
      memset(&run, 0, sizeof(run));
      rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(webdav_update("saves/a.srm", rfile, NULL, on_done, &run), "upload must start");
      CHECK(stub_has_pending && !strcmp(stub_pending.method, "MKCOL"), "with the collection");
      reply(405, NULL);
      CHECK(stub_has_pending && !strcmp(stub_pending.method, "PUT"),
            "a collection that is there: the upload goes on");
      reply(201, NULL);
      CHECK(run.calls == 1 && run.success, "and is done");
      filestream_close(rfile);
   }
   webdav_state_get_ptr()->dav_unsaid = false;
}

/* What is done with a file the server has is asked for at once. Where that
 * is refused, whatever with, the collections are made and it is asked for
 * again: a file is never replaced for a copy that was only not made. */
static void test_guess(const char *tmp)
{
   static const int refusals[] = { 409, 404, 403, 405, 500, 507 };
   static const struct { bool upload, destructive; const char *first; } op[] = {
      { true, false, "COPY" }, { true, true, "PUT" }, { false, false, "MOVE" } };
   cloud_sync_version_t v;
   unsigned             i, k, known;
   run_t                run;

   for (k = 0; k < sizeof(op) / sizeof(op[0]); k++)
   for (known = 0; known < 2; known++)
   for (i = 0; i <= sizeof(refusals) / sizeof(refusals[0]); i++)
   {
      int   says    = i ? refusals[i - 1] : 201;
      bool  done    = false;
      RFILE *rfile  = NULL;

      start_fresh(&run, op[k].destructive);
      webdav_state_get_ptr()->guess_missed = false;
      webdav_state_get_ptr()->dav_verified = true;
      memset(&v, 0, sizeof(v));
      if ((v.known = known != 0))
         strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
      if (op[k].upload)
      {
         rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
         webdav_update("saves/a.srm", rfile, &v, on_done, &run);
      }
      else
         webdav_delete("saves/a.srm", &v, on_done, &run);
      CHECK(stub_has_pending && !strcmp(stub_pending.method, op[k].first),
            "%s first, got %s", op[k].first, stub_pending.method);
      reply(says, NULL);
      if (i)
      {
         unsigned made = 0;
         CHECK(!run.calls, "%s %d: not the end of it", op[k].first, says);
         for (; stub_has_pending && !strcmp(stub_pending.method, "MKCOL") && made < 9; made++)
            reply(made ? 201 : 405, NULL);
         CHECK(made && stub_has_pending && !strcmp(stub_pending.method, op[k].first),
               "%s %d: again after %u collections, got %s", op[k].first, says, made, stub_pending.method);
         CHECK(webdav_state_get_ptr()->guess_missed, "and the next is not guessed");
         reply(201, NULL);
      }
      if (!strcmp(op[k].first, "COPY"))
      {
         CHECK(stub_has_pending && !strcmp(stub_pending.method, "PUT"),
               "COPY %d: then the upload, got %s", says, stub_pending.method);
         reply(204, NULL);
      }
      done = !stub_has_pending && run.calls == 1 && run.success;
      CHECK(done, "%s %d: %u reports, success %d", op[k].first, says, run.calls, run.success);
      if (rfile)
         filestream_close(rfile);
   }

   /* a new file's is made, and what says no more than that is taken for it */
   for (i = 0; i < 3; i++)
   {
      RFILE *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      start_fresh(&run, true);
      webdav_state_get_ptr()->guess_missed = false;
      memset(&v, 0, sizeof(v));
      if ((v.known = i < 2) && i)
         strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
      webdav_update("saves/a.srm", rfile, &v, on_done, &run);
      CHECK(stub_has_pending && !strcmp(stub_pending.method, i ? "PUT" : "MKCOL"),
            "%u: got %s", i, stub_pending.method);
      if (i)
      {
         reply(i == 1 ? 412 : -1, NULL);
         CHECK(!stub_has_pending && run.calls == 1 && !run.success
               && !webdav_state_get_ptr()->guess_missed, "%u: no guess to blame", i);
      }
      stub_has_pending = false;
      filestream_close(rfile);
      if (!i)
      {
         webdav_mkdir_state_t *at = webdav_state_get_ptr()->mkdirs;
         webdav_state_get_ptr()->mkdirs = NULL;
         if (at)
            free(at->cb_st);
         free(at);
      }
   }
   webdav_state_get_ptr()->guess_missed = false;
}

/* One that was to be new and is there is found by its backup, and stays */
static void test_new_is_there(const char *tmp)
{
   cloud_sync_version_t v;
   unsigned             i;
   run_t                run;

   for (i = 0; i < 3; i++)
   {
      RFILE *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      start_fresh(&run, false);
      webdav_state_get_ptr()->guess_missed = false;
      memset(&run, 0, sizeof(run));
      memset(&v, 0, sizeof(v));
      v.known = i < 2;
      if (i == 1)
         strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
      CHECK(webdav_update("saves/a.srm", rfile, &v, on_done, &run), "%u: must start", i);
      while (stub_has_pending && !strcmp(stub_pending.method, "MKCOL"))
         reply(201, NULL);
      CHECK(stub_has_pending && !strcmp(stub_pending.method, "COPY"), "%u: backed up first", i);
      reply(201, NULL);
      while (stub_has_pending && !strcmp(stub_pending.method, "MKCOL"))
         reply(201, NULL);
      if (i)
      {
         CHECK(stub_has_pending && !strcmp(stub_pending.method, "PUT") && strcmp(stub_pending.method, "COPY"), "%u: replaced", i);
         reply(201, NULL);
         CHECK(!stub_has_pending && run.calls == 1 && run.success && !v.refused, "%u: done", i);
      }
      else
         CHECK(!stub_has_pending && run.calls == 1 && !run.success && v.refused && !v.known,
               "%u: another's is left there", i);
      filestream_close(rfile);
   }
}

/* A condition that does not go with the credentials for want of memory
 * keeps the request back */
static void test_condition_out_of_memory(const char *tmp)
{
   cloud_sync_version_t v;
   unsigned             i, n;
   run_t                run;

   memset(&v, 0, sizeof(v));
   memset(v.etag, 'e', sizeof(v.etag) - 1);
   v.etag[0] = v.etag[sizeof(v.etag) - 2] = '"';
   for (i = 0; i < 6; i++)
   {
      RFILE             *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      webdav_cb_state_t *st    = (webdav_cb_state_t*)calloc(1, sizeof(*st));
      start_fresh(&run, true);
      /* Credentials that there is no room for with a condition, as Digest
       * ones can be */
      free(webdav_state_get_ptr()->basic_auth_header);
      if ((webdav_state_get_ptr()->basic_auth_header = (char*)malloc(sizeof(st->headers))))
      {
         memset(webdav_state_get_ptr()->basic_auth_header, 'a', sizeof(st->headers) - 1);
         webdav_state_get_ptr()->basic_auth_header[sizeof(st->headers) - 1] = '\0';
      }
      v.known       = true;
      st->cb        = on_done;
      st->user_data = &run;
      st->version   = &v;
      st->rfile     = rfile;
      strlcpy(st->path, "a.srm", sizeof(st->path));
      fail_alloc    = i & 1;
      if (i < 2)
         webdav_do_update(true, st);
      else if (i < 4)
         webdav_send_delete(st);
      else
         webdav_do_backup(true, st);
      fail_alloc    = 0;
      CHECK(stub_has_pending == !(i & 1) && run.calls == (i & 1) && !run.success,
            "%u: pending %d, called back %u", i, stub_has_pending, run.calls);
      if (stub_has_pending)
         reply(204, NULL);
      filestream_close(rfile);
      memset(v.etag, 'e', sizeof(v.etag) - 1);
      v.etag[0] = v.etag[sizeof(v.etag) - 2] = '"';
   }

   /* The condition itself, with and without the room and the memory */
   memset(&v, 0, sizeof(v));
   v.known = true;
   for (n = 0; n < 2; n++)
   {
      char        buf[64], *owned;
      const char *headers;
      fail_alloc = 0;
      CHECK(webdav_conditional(&headers, n ? "A: b\r\n" : NULL, &v, false, buf, sizeof(buf), &owned)
            && headers == buf && !owned && !strcmp(headers, n ? "A: b\r\nIf-None-Match: *\r\n" : "If-None-Match: *\r\n"), "%u: in place", n);
      CHECK(webdav_conditional(&headers, "A: b\r\n", &v, false, buf, 8, &owned)
            && owned && headers == owned && !strcmp(headers, "A: b\r\nIf-None-Match: *\r\n"), "%u: in memory of its own", n);
      free(owned);
      fail_alloc = 1;
      CHECK(!webdav_conditional(&headers, "A: b\r\n", &v, false, buf, 8, &owned) && !owned, "%u: not without it", n);
      fail_alloc = 0;
   }
   free(webdav_state_get_ptr()->basic_auth_header);
   webdav_state_get_ptr()->basic_auth_header = NULL;
   start_fresh(&run, false);
}

/* The request pending gets no answer */
static void no_answer(void)
{
   stub_request_t req = stub_pending;
   CHECK(stub_has_pending, "a request must be pending");
   stub_has_pending = false;
   req.cb(NULL, NULL, req.user_data, NULL);
}

static bool to_trial(const char *method)
{
   return stub_has_pending && !strcmp(stub_pending.method, method)
       && strstr(stub_pending.url, "/" CLOUD_SYNC_TRIAL_NAME) != NULL;
}

/* A file that is new to a server is not backed up once that is known to
 * refuse one it has, which is found out once and by its refusal alone */
static void test_new_files(const char *tmp)
{
   /* What the two uploads of the trial are answered, 0 for not at all */
   static const struct { int first, again; bool refuses; } c[] = {
      { 201, 412, true }, { 412, -1, true }, { 200, 412, true },
      { 201, 201, false }, { 201, 204, false }, { 201, 409, false },
      { 201, 500, false }, { 201, 0, false }, { 403, -1, false },
      { 409, -1, false }, { 501, -1, false }, { 0, -1, false } };
   cloud_sync_version_t v;
   unsigned             i, n;
   run_t                run;

   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      start_fresh(&run, false);
      webdav_state_get_ptr()->dav_verified = true;
      webdav_state_get_ptr()->guess_missed = false;
      webdav_state_get_ptr()->refuses      = CLOUD_SYNC_REFUSES_UNTRIED;
      webdav_state_get_ptr()->news         = 0;
      /* five that are new, the fifth with the trial, and after it one that
       * is new, one that is not and one nothing is known of */
      for (n = 0; n < 8; n++)
      {
         bool   keeps = n < 4 || n > 5 || !c[i].refuses;
         RFILE *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
         memset(&run, 0, sizeof(run));
         memset(&v, 0, sizeof(v));
         v.known = n != 7;
         if (n == 6)
            strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
         CHECK(webdav_update("saves/a.srm", rfile, &v, on_done, &run), "%u, %u: must start", i, n);
         while (stub_has_pending && !strcmp(stub_pending.method, "MKCOL"))
            reply(201, NULL);
         if (n == 4)
         {
            CHECK(to_trial("PUT")
                  && strstr(stub_pending.headers, "If-None-Match: *\r\n"), "%u: tried, got %s %s",
                  i, stub_pending.method, stub_pending.url);
            /* Digest credentials that ran out are no answer */
            if (i < 2)
            {
               char challenge[] = "WWW-Authenticate: Digest realm=\"r\", nonce=\"n2\", qop=\"auth\"\0";
               reply(401, challenge);
               CHECK(to_trial("PUT") && strstr(stub_pending.headers, "nonce=\"n2\""), "%u: with new ones", i);
            }
            if (c[i].first)
            {
               reply(c[i].first, NULL);
               if (c[i].again >= 0)
               {
                  CHECK(to_trial("PUT") && strstr(stub_pending.headers, "If-None-Match: *\r\n"), "%u: and again", i);
                  if (c[i].again)
                     reply(c[i].again, NULL);
                  else
                     no_answer();
               }
               if (c[i].again)
               {
                  CHECK(to_trial("DELETE") && !strstr(stub_pending.headers, "If-"), "%u: nothing is left, got %s",
                        i, stub_pending.method);
                  reply(204, NULL);
               }
            }
            else
               no_answer();
         }
         CHECK(!to_trial("PUT") && !to_trial("DELETE"), "%u, %u: no trial", i, n);
         while (stub_has_pending && !strcmp(stub_pending.method, "MKCOL"))
            reply(201, NULL);
         if (keeps)
         {
            CHECK(stub_has_pending && !strcmp(stub_pending.method, "COPY"), "%u, %u: backed up first, got %s", i, n, stub_pending.method);
            reply(n > 5 ? 201 : 404, NULL);
         while (stub_has_pending && !strcmp(stub_pending.method, "MKCOL"))
            reply(201, NULL);
         }
         CHECK(stub_has_pending && !strcmp(stub_pending.method, "PUT") && strcmp(stub_pending.method, "COPY")
               && strstr(stub_pending.url, "/saves/a.srm") && !run.calls
               && (n > 5 || strstr(stub_pending.headers, "If-None-Match: *\r\n")),
               "%u, %u: the upload, got %s %s", i, n, stub_pending.method, stub_pending.url);
         reply(201, NULL);
         CHECK(!stub_has_pending && run.calls == 1 && run.success, "%u, %u: done", i, n);
         filestream_close(rfile);
      }
   }
   webdav_state_get_ptr()->refuses = CLOUD_SYNC_REFUSES_UNTRIED;
   webdav_state_get_ptr()->news    = 0;
}

/* A server of Go's answers 403 to moving what is not there: the file is
 * asked for, and only one that is gone is removed */
static void test_move_forbidden(void)
{
   static const struct { int status; bool gone; } c[] = {
      { 404, true }, { 410, true }, { 200, false }, { 403, false },
      { 401, false }, { 503, false }
   };
   unsigned i;
   run_t    run;

   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      cloud_sync_version_t v;
      memset(&v, 0, sizeof(v));
      start_fresh(&run, false);
      webdav_state_get_ptr()->dav_verified = true;
      webdav_state_get_ptr()->guess_missed = true;
      CHECK(webdav_delete("saves/a.srm", &v, on_done, &run), "delete must start");
      while (stub_has_pending && strcmp(stub_pending.method, "MOVE"))
         reply(201, NULL);
      reply(403, NULL);
      CHECK(stub_has_pending && !strcmp(stub_pending.method, "HEAD")
            && strstr(stub_pending.url, "/saves/a.srm") && !run.calls,
            "a move refused: the file itself is asked for, got %s", stub_pending.method);
      reply(c[i].status, NULL);
      CHECK(!stub_has_pending && run.calls == 1 && run.success == c[i].gone,
            "it is %d: %u reports, success %d", c[i].status, run.calls, run.success);
   }
   /* the question cannot start: the move failed */
   start_fresh(&run, false);
   webdav_delete("saves/a.srm", NULL, on_done, &run);
   while (stub_has_pending && strcmp(stub_pending.method, "MOVE"))
      reply(201, NULL);
   stub_fail_start = 1;
   reply(403, NULL);
   CHECK(!stub_has_pending && run.calls == 1 && !run.success,
         "nothing asked: %u reports, success %d", run.calls, run.success);
   stub_fail_start = 0;
}

/* A request that cannot start is reported, wherever in the sequence it
 * is: unreported, the sync would wait for it for good. */
static void test_requests_that_cannot_start(const char *tmp)
{
   /* upload, delete to deleted/, delete, and each with a challenge */
   static const struct { bool upload, destructive; const char *challenge; }
   c[] = {
      { true,  false, NULL },    { false, false, NULL },
      { false, true,  NULL },    { true,  false, "MKCOL" },
      { true,  false, "COPY" },  { true,  false, "PUT" },
      { false, false, "MOVE" },  { false, true,  "DELETE" }
   };
   unsigned n, op;
   run_t    run;

   for (op = 0; op < sizeof(c) / sizeof(c[0]); op++)
      for (n = 1; n < MAX_STEPS; n++)
      {
         RFILE *rfile = NULL;
         bool   fired, started;

         start_fresh(&run, c[op].destructive);
         stub_fail_start = n;
         if (c[op].upload)
         {
            rfile   = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE);
            started = webdav_update("saves/a.srm", rfile, NULL, on_done, &run);
         }
         else
            started = webdav_delete("saves/a.srm", NULL, on_done, &run);
         serve_all(&run, 201, c[op].challenge);
         fired           = !stub_fail_start;
         stub_fail_start = 0;
         if (rfile)
            filestream_close(rfile);
         CHECK(run.calls + !started == 1 && (run.calls && run.success) == !fired,
               "op %u, request %u: %u reports, success %d", op, n,
               run.calls, run.success);
         if (!fired)
            break;
      }

   start_fresh(&run, false);
   strlcpy(config_get_ptr()->arrays.webdav_url, BASE,
         sizeof(config_get_ptr()->arrays.webdav_url));
   capture();
   stub_fail_start = 1;
   CHECK(!webdav_sync_begin(on_done, &run) && !run.calls,
         "a sync whose first request cannot start must not begin");
   stub_fail_start = 0;
}

/* A backup's name that is taken: the server says 412 and the next is
 * tried, on COPY (an upload) and on MOVE (a delete). */
static void test_backup_name_taken(const char *tmp)
{
   static const int busy[] = { 1, 3, 8, 9, 100 };
   unsigned i, op;

   for (i = 0; i < sizeof(busy) / sizeof(busy[0]); i++)
      for (op = 0; op < 2; op++)
      {
         run_t    run;
         RFILE   *rfile = NULL;
         unsigned asked = 0;
         bool     want  = busy[i] < CLOUD_SYNC_BACKUP_NAMES;

         start_fresh(&run, false);
         if (op)
            webdav_delete("saves/a.srm", NULL, on_done, &run);
         else
         {
            rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE);
            webdav_update("saves/a.srm", rfile, NULL, on_done, &run);
         }
         while (stub_has_pending && run.steps++ < MAX_STEPS)
         {
            http_transfer_data_t resp;
            stub_request_t req = stub_pending;

            stub_has_pending   = false;
            memset(&resp, 0, sizeof(resp));
            resp.status        = 201;
            if (!strcmp(req.method, op ? "MOVE" : "COPY"))
            {
               const char *name = rel(req.dest) + STRLEN_CONST("deleted/saves/a.srm-yymmdd-hhmmss");
               char        end[8] = "";
               if (asked)
                  snprintf(end, sizeof(end), "-%u", asked + 1);
               CHECK(!strcmp(name, end), "try %u goes to %s, wanted it to end in \"%s\"",
                     asked + 1, rel(req.dest), end);
               if (asked++ < (unsigned)busy[i])
                  resp.status = 412;
            }
            else if (!strcmp(req.method, "PUT"))
               CHECK(want, "%d names taken: nothing kept, so nothing may be replaced", busy[i]);
            req.cb(NULL, &resp, req.user_data, NULL);
         }
         CHECK(run.calls == 1 && run.success == want
               && asked == (want ? busy[i] + 1u : CLOUD_SYNC_BACKUP_NAMES),
               "%s, %d names taken: %u tries, %u reports, success %d",
               op ? "MOVE" : "COPY", busy[i], asked, run.calls, run.success);
         if (rfile)
            filestream_close(rfile);
      }
}

/* Files uploaded side by side into one directory: each collection is
 * asked for by one request at a time. With @fail that many of them are
 * answered 500, and one file each fails, no more; @silent, the first gets
 * no answer, and none of the files that wait for it asks again. */
static void test_side_by_side(const char *tmp, unsigned fail, bool silent)
{
   static stub_request_t queue[64];
   run_t    run[5];
   RFILE   *rfile[5];
   unsigned i, done, puts_seen = 0, mkcols = 0, ok = 0;

   start_fresh(&run[0], true);
   stub_silences = stub_heards = 0;
   stub_queue  = queue;
   stub_queued = 0;
   for (i = 0; i < 5; i++)
   {
      char path[32];
      memset(&run[i], 0, sizeof(run[i]));
      snprintf(path, sizeof(path), "saves/core/%u.srm", i);
      rfile[i] = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      webdav_update(path, rfile[i], NULL, on_done, &run[i]);
   }
   for (done = 0; done < stub_queued && stub_queued < 60; done++)
   {
      http_transfer_data_t resp;
      stub_request_t      *req = &queue[done];
      memset(&resp, 0, sizeof(resp));
      resp.status = 201;
      if (!strcmp(req->method, "MKCOL"))
      {
         for (i = done + 1; i < stub_queued; i++)
            CHECK(strcmp(queue[i].method, "MKCOL") || strcmp(queue[i].url, req->url),
                  "%s is asked for twice at once", rel(req->url));
         if (mkcols++ < fail)
            resp.status = 500;
         else if (silent)
         {
            resp.status = -1;
            resp.silent = true;
         }
      }
      else
         puts_seen++;
      req->cb(NULL, &resp, req->user_data, NULL);
   }
   stub_queue = NULL;
   for (i = 0; i < 5; i++)
   {
      CHECK(run[i].calls == 1, "file %u: %u reports", i, run[i].calls);
      ok += run[i].success;
      filestream_close(rfile[i]);
   }
   if (silent)
   {
      CHECK(!ok && mkcols == 1 && !puts_seen && stub_silences
            && !webdav_state_get_ptr()->mkdirs,
            "no answer: %u files uploaded, %u MKCOLs, %u PUTs, told %u times",
            ok, mkcols, puts_seen, stub_silences);
      return;
   }
   CHECK(!fail == !stub_heards, "a server that fails a call is heard");
   CHECK(!stub_silences, "a server that answers is not silent");
   CHECK(ok == 5 - fail && puts_seen == ok && !webdav_state_get_ptr()->mkdirs,
         "%u MKCOLs failed: %u of 5 files uploaded with %u PUTs", fail, ok, puts_seen);
   CHECK(mkcols == fail + (fail < 5 ? 2 : 0), "%u MKCOLs failed: %u sent", fail, mkcols);
}

static void on_read(void *user_data, const char *path, bool success,
      RFILE *file)
{
   (void)user_data; (void)path; (void)success;
   if (file)
      filestream_close(file);
}

/* Answers the request pending with @status and @headers */
static void reply(int status, char *headers)
{
   http_transfer_data_t resp;
   stub_request_t       req = stub_pending;
   CHECK(stub_has_pending, "a request must be pending");
   stub_has_pending = false;
   memset(&resp, 0, sizeof(resp));
   resp.status  = status;
   resp.headers = headers;
   req.cb(NULL, &resp, req.user_data, NULL);
}

/* A file is replaced only as its caller last saw it: a read leaves its
 * version, an upload names it and leaves the new one, and one given no
 * version asks for nothing. */
static void test_version_condition(const char *tmp)
{
   /* a header block: each line and its NUL, and the closing NUL */
   static char strong[] = "Content-Length: 2\0ETag: \"v1\"\0";
   static char weak[]   = "Content-Length: 2\0ETag: W/\"v1\"\0";
   static char none[]   = "Content-Length: 2\0";
   static char put2[]   = "etag: \"v2\"\0";
   static const struct { int status; char *headers; const char *want; bool known; } c[] = {
      { 200, strong, "If-Match: \"v1\"\r\n",  true  },
      { 404, NULL,   "If-None-Match: *\r\n", true  },
      { 200, weak,   NULL,                   false },
      { 200, none,   NULL,                   false },
      { 500, NULL,   NULL,                   false }
   };
   static const char *paths[] = { CLOUD_SYNC_SERVER_MANIFEST, "a.srm" };
   unsigned             i, p;
   run_t                run;
   RFILE               *rfile;
   cloud_sync_version_t v;

   for (i = 0; i < 2 * sizeof(c) / sizeof(c[0]); i++)
   {
      p = i & 1;
      i >>= 1;
      start_fresh(&run, true);
      filestream_write_file(tmp, "[]", 2);
      memset(&v, 0xff, sizeof(v));
      v.keep = false;
      v.refused = false;
      webdav_read(paths[p], tmp, &v, on_read, NULL);
      reply(c[i].status, c[i].headers);
      CHECK(v.known == c[i].known && !v.refused
            && !strcmp(v.etag, i ? "" : "\"v1\""),
            "case %u: read as %d \"%s\"", i, v.known, v.etag);
      rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      /* Without a version, whatever is there is replaced */
      webdav_update(paths[p], rfile, NULL, on_done, &run);
      CHECK(!strstr(stub_pending.headers, "If-"), "no version, no condition");
      reply(201, NULL);
      v.md5[0] = '\0';
      webdav_update(paths[p], rfile, &v, on_done, &run);
      CHECK(strstr(stub_pending.headers, "Authorization: ") == stub_pending.headers,
            "case %u: the credentials come first, got %s", i, stub_pending.headers);
      if (c[i].want)
         CHECK(strstr(stub_pending.headers, c[i].want) != NULL
               && !strcmp(strstr(stub_pending.headers, c[i].want), c[i].want),
               "case %u: wanted %s in %s", i, c[i].want, stub_pending.headers);
      else
         CHECK(!strstr(stub_pending.headers, "If-"), "case %u: no condition, got %s",
               i, stub_pending.headers);

      /* Written, its new version is the one to replace next; refused,
       * nothing is known of what is there */
      run.calls = 0;
      reply(i ? 412 : 201, i ? NULL : put2);
      if (!i)
         CHECK(v.known && !v.refused && !strcmp(v.etag, "\"v2\"")
               && run.calls == 1 && run.success,
               "after a write: wanted v2, got %d \"%s\"", v.known, v.etag);
      else
         CHECK(!v.known && v.refused && !*v.etag && run.calls == 1 && !run.success,
               "case %u: refused, and told so once", i);
      if (!i)
         CHECK(!strcmp(v.md5, "d751713988987e9331980363e24189ce"),
               "and the MD5 of what was sent, got \"%s\"", v.md5);
      else
         CHECK(!*v.md5, "case %u: nothing was stored", i);

      /* Another failure is not a refusal, nor asked for again but for a
       * guess: test_guess() */
      webdav_state_get_ptr()->guess_missed = true;
      v.refused = false;
      webdav_update(paths[p], rfile, &v, on_done, &run);
      reply(500, NULL);
      CHECK(!v.refused && !v.known, "case %u: a server error refuses nothing", i);
      /* nor is a written file with no version one to hold on to */
      v.known = true;
      strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
      webdav_update(paths[p], rfile, &v, on_done, &run);
      reply(204, weak);
      CHECK(!v.refused && !v.known && !*v.etag, "case %u: no strong ETag, no version", i);

      filestream_close(rfile);
      i = (i << 1) | p;
   }

   /* The copy kept of the file replaced is asked for nothing; the upload
    * after it is */
   start_fresh(&run, false);
   config_get_ptr()->bools.cloud_sync_destructive = false;
   webdav_state_get_ptr()->dav_verified           = true;
   rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   v.known   = true;
   v.refused = false;
   strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
   webdav_update("a.srm", rfile, &v, on_done, &run);
   for (i = 0; i < 4 && stub_has_pending && strcmp(stub_pending.method, "PUT"); i++)
   {
      CHECK(!strstr(stub_pending.headers ? stub_pending.headers : "", "If-"),
            "%s asks for no version", stub_pending.method);
      reply(201, NULL);
   }
   CHECK(stub_has_pending && !strcmp(stub_pending.method, "PUT")
         && strstr(stub_pending.headers, "If-Match: \"v1\"\r\n"),
         "the upload after the backup names the version");
   reply(412, NULL);
   CHECK(v.refused, "and is refused as any other");
   filestream_close(rfile);
   config_get_ptr()->bools.cloud_sync_destructive = true;
   filestream_write_file(tmp, "SAVEDATA", 8);

   /* A delete removes only the version named, and none is known after */
   {
      static const struct { int status; bool ok, refused, known; } d[] = {
         { 204, true,  false, false },
         { 404, true,  false, false },
         { 412, false, true,  false },
         { 500, false, false, true  }
      };
      for (i = 0; i < sizeof(d) / sizeof(d[0]); i++)
      {
         start_fresh(&run, true);
         memset(&v, 0, sizeof(v));
         v.known = true;
         strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
         CHECK(webdav_delete("a.srm", &v, on_done, &run), "delete must start");
         CHECK(!strcmp(stub_pending.method, "DELETE")
               && strstr(stub_pending.headers, "Authorization: ") == stub_pending.headers
               && strstr(stub_pending.headers, "If-Match: \"v1\"\r\n"),
               "delete names the version, got %s", stub_pending.headers);
         if (!i)
         {
            /* asked again for its credentials, it names it again */
            reply(401, challenge_headers);
            CHECK(stub_has_pending && !strcmp(stub_pending.method, "DELETE")
                  && strstr(stub_pending.headers, "If-Match: \"v1\"\r\n"),
                  "the delete sent again names the version too");
         }
         reply(d[i].status, NULL);
         CHECK(run.calls == 1 && run.success == d[i].ok && v.refused == d[i].refused
               && v.known == d[i].known, "delete answered %d: ok %d refused %d known %d",
               d[i].status, run.success, v.refused, v.known);
      }
      /* Nothing to name: whatever is there goes */
      for (i = 0; i < 3; i++)
      {
         start_fresh(&run, true);
         memset(&v, 0, sizeof(v));
         v.known = i == 1;
         webdav_delete("a.srm", i == 2 ? NULL : &v, on_done, &run);
         CHECK(!strstr(stub_pending.headers, "If-"), "delete %u asks for nothing", i);
         reply(412, NULL);
         CHECK(!v.refused, "and an answer it did not ask for refuses nothing");
      }
      /* Moved to the backups, the same: a 412 is the version or a name
       * that is taken, and one more name tells */
      for (i = 0; i < 2; i++)
      {
         unsigned moves = 0;
         char     first[sizeof(stub_pending.dest)];
         start_fresh(&run, false);
         webdav_state_get_ptr()->dav_verified = true;
         memset(&v, 0, sizeof(v));
         v.known = true;
         strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
         webdav_delete("a.srm", &v, on_done, &run);
         while (stub_has_pending && strcmp(stub_pending.method, "MOVE"))
            reply(201, NULL);
         CHECK(stub_has_pending && strstr(stub_pending.headers, "If-Match: \"v1\"\r\n"),
               "the move names the version");
         strlcpy(first, stub_pending.dest, sizeof(first));
         reply(412, NULL);
         CHECK(stub_has_pending && !strcmp(stub_pending.method, "MOVE")
               && strcmp(first, stub_pending.dest)
               && strstr(stub_pending.headers, "If-Match: \"v1\"\r\n"),
               "another name is tried, for the same version");
         reply(i ? 201 : 412, NULL);
         while (stub_has_pending && moves++ < 12)
            reply(412, NULL);
         CHECK(!moves && run.calls == 1 && run.success == (i != 0)
               && v.refused == !i && !v.known,
               "move %u: ok %d refused %d after %u more", i, run.success, v.refused, moves);
      }
      config_get_ptr()->bools.cloud_sync_destructive = true;
   }
}

/* What a list handed over, and how */
static char     listed[512];
static bool     listed_file;
static void on_list(void *user_data, const char *path, bool success, RFILE *file)
{
   run_t  *run = (run_t*)user_data;
   int64_t n   = file ? filestream_read(file, listed, sizeof(listed) - 1) : 0;
   (void)path;
   listed[n > 0 ? n : 0] = '\0';
   listed_file           = file != NULL;
   if (file)
      filestream_close(file);
   run->calls++;
   run->success = success;
}

static void reply_body(int status, const char *body)
{
   http_transfer_data_t resp;
   stub_request_t       req = stub_pending;
   CHECK(stub_has_pending, "a request must be pending");
   stub_has_pending = false;
   memset(&resp, 0, sizeof(resp));
   resp.status = status;
   resp.data   = (char*)body;
   resp.len    = body ? strlen(body) : 0;
   req.cb(NULL, &resp, req.user_data, NULL);
}

/* The server's files are listed a collection at a time: the sync's own
 * and every one under it but the backups, each file with its version */
static void test_list(const char *tmp)
{
#define COLL "<D:propstat><D:prop><D:resourcetype><D:collection/></D:resourcetype></D:prop></D:propstat>"
#define FILE_(e) "<D:propstat><D:prop><D:getetag>" e "</D:getetag><D:resourcetype/></D:prop></D:propstat>"
   static const char root[] =
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<D:multistatus xmlns:D=\"DAV:\">\n"
      "<D:response><D:href>/dav/</D:href>" COLL "</D:response>\n"
      "<D:response><D:href>/dav/manifest.server</D:href>" FILE_("\"m1\"") "</D:response>\n"
      "<D:response><D:href>/dav/saves/</D:href>" COLL "</D:response>\n"
      "<D:response><D:href>/dav/deleted/</D:href>" COLL "</D:response>\n"
      "<D:response><D:href>http://127.0.0.1/dav/top%20file.cfg</D:href>" FILE_("&quot;t1&quot;") "</D:response>\n"
      "<d:response xmlns:d=\"DAV:\"><d:href>\n /dav/states \n</d:href><d:propstat><d:prop><d:resourcetype>"
      "<d:collection/></d:resourcetype></d:prop></d:propstat></d:response>\n"
      "<D:response><D:href>/elsewhere/x.srm</D:href>" FILE_("\"x\"") "</D:response>\n"
      "<D:response><D:href>/dav/tab%09bed.srm</D:href>" FILE_("\"x\"") "</D:response>\n"
      "</D:multistatus>\n";
   static const char saves[] =
      "<multistatus xmlns=\"DAV:\"><response><href>/dav/saves/</href></response>"
      "<response><href>/dav/</href><propstat><prop><resourcetype><collection/></resourcetype></prop></propstat></response>"
      "<response><href>/dav/states/s.state</href><propstat><prop><getetag>\"s1\"</getetag></prop></propstat></response>"
      "<response><href>/dav/saves/a%26b.srm</href><propstat><prop><getetag>W/\"weak\"</getetag></prop></propstat></response>"
      "<response><href>/dav/saves/sub/</href><propstat><prop><resourcetype><collection/></resourcetype></prop></propstat></response>"
      "</multistatus>";
   static const char sub[] =
      "<D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>/dav/saves/sub/</D:href>" COLL "</D:response>"
      "<D:response><D:href>/dav/saves/sub/c.srm</D:href>" FILE_("\"c1\"") "</D:response></D:multistatus>";
   static const char *bad[] = { "<D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>/dav/a.srm</D:hr",
      "<html><body>Welcome</body></html>", "", NULL };
   run_t    run;
   unsigned i;

   start_fresh(&run, true);
   webdav_state_get_ptr()->dav_verified = true;
   CHECK(webdav_list(tmp, on_list, &run), "the list must start");
   CHECK(stub_has_pending && !strcmp(stub_pending.method, "PROPFIND")
         && !strcmp(stub_pending.url, BASE)
         && strstr(stub_pending.headers, "Authorization: ") == stub_pending.headers
         && strstr(stub_pending.headers, "Depth: 1\r\n"),
         "the sync's own collection is asked for its members, got %s %s",
         stub_pending.url, stub_pending.headers);
   /* asked again for its credentials, it asks the same */
   reply(401, challenge_headers);
   CHECK(stub_has_pending && !strcmp(stub_pending.url, BASE)
         && strstr(stub_pending.headers, "Depth: 1\r\n"), "asked again with credentials");
   reply_body(207, root);
   CHECK(stub_has_pending && !strcmp(stub_pending.url, BASE "saves/"),
         "then the first collection in it, got %s", stub_pending.url);
   /* each collection can be asked for its credentials anew */
   reply(401, challenge_headers);
   CHECK(stub_has_pending && !strcmp(stub_pending.url, BASE "saves/"), "asked again there too");
   reply_body(207, saves);
   CHECK(stub_has_pending && !strcmp(stub_pending.url, BASE "states/"),
         "then the next, got %s", stub_pending.url);
   /* gone meanwhile: nothing in it */
   reply_body(404, NULL);
   CHECK(stub_has_pending && !strcmp(stub_pending.url, BASE "saves/sub/"),
         "then the one found in the first, got %s", stub_pending.url);
   reply_body(207, sub);
   CHECK(!stub_has_pending && run.calls == 1 && run.success && listed_file,
         "and no other: the backups and what lies elsewhere are not walked");
   CHECK(!strcmp(listed, "top file.cfg\t\"t1\"\nsaves/a&b.srm\nsaves/sub/c.srm\t\"c1\"\n"),
         "the files, each with its strong version: got \"%s\"", listed);

   /* No collection, no files */
   start_fresh(&run, true);
   webdav_list(tmp, on_list, &run);
   reply_body(404, NULL);
   CHECK(run.calls == 1 && run.success && !listed_file, "nothing there is an empty list");
   CHECK(access(tmp, F_OK) != 0, "and leaves no file");
   start_fresh(&run, true);
   webdav_list(tmp, on_list, &run);
   reply_body(207, "<D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>/dav/</D:href>" COLL "</D:response></D:multistatus>");
   CHECK(run.calls == 1 && run.success && !listed_file, "an empty collection too");

   /* A list that cannot be whole is none */
   for (i = 0; i < 6; i++)
   {
      start_fresh(&run, true);
      if (i == 5)
         stub_fail_start = 1;
      webdav_list(tmp, on_list, &run);
      if (i < 3)
         reply_body(207, bad[i]);
      else if (i == 3)
         reply_body(500, NULL);
      else if (i == 4)
      {
         reply_body(207, root);
         reply_body(403, NULL);
      }
      CHECK(!stub_has_pending && run.calls == 1 && !run.success && !listed_file,
            "list %u: must fail, once", i);
      CHECK(access(tmp, F_OK) != 0, "list %u: and leave no file", i);
   }
   filestream_write_file(tmp, "SAVEDATA", 8);
#undef COLL
#undef FILE_
}

/* Hands the tap of the download begun @plan: a letter is that byte, a '|'
 * ends a run, and a '<' is the file starting over */
static void feed(const char *plan)
{
   const char *run = plan;
   for (;; plan++)
   {
      if (*plan && *plan != '|' && *plan != '<')
         continue;
      if (plan > run)
         stub_tap(stub_tap_data, run, (size_t)(plan - run));
      if (*plan == '<')
         stub_tap(stub_tap_data, NULL, 0);
      if (!*plan)
         break;
      run = plan + 1;
   }
}

/* A file read comes with the MD5 of what was received: hashed as it came,
 * so nobody reads the file back for it.  Only of a file that is handed
 * over, and of nothing an earlier request or attempt received. */
static void test_read_hashes(const char *tmp)
{
   static char framed[] = "Content-Length: 5\0ETag: \"v1\"\0";
   static char bare[]   = "ETag: \"v1\"\0";
   static const struct { const char *plan; int status; char *headers;
      bool file; const char *want; } c[] = {
      { "hel|lo",      200, framed, true,  "5d41402abc4b2a76b9719d911017c592" },
      { "hello",       200, framed, true,  "5d41402abc4b2a76b9719d911017c592" },
      { "junk<hello",  200, framed, true,  "5d41402abc4b2a76b9719d911017c592" },
      { "junk<he|llo", 200, framed, true,  "5d41402abc4b2a76b9719d911017c592" },
      { "",            200, framed, true,  "d41d8cd98f00b204e9800998ecf8427e" },
      { "junk<",       200, framed, true,  "d41d8cd98f00b204e9800998ecf8427e" },
      { "hello",       500, NULL,   true,  "" },
      { "hello",       404, NULL,   true,  "" },
      { "hello",       200, bare,   true,  "" },
      { "hello",       200, framed, false, "" }
   };
   unsigned             i;
   run_t                run;
   cloud_sync_version_t v;

   CHECK((cloud_sync_webdav.flags & CLOUD_SYNC_DRIVER_FLG_HASHES) != 0,
         "the driver says it hashes what it reads");
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      start_fresh(&run, true);
      remove(tmp);
      if (c[i].file)
         filestream_write_file(tmp, "hello", 5);
      memset(&v, 0, sizeof(v));
      stub_tap = NULL;
      CHECK(webdav_read("saves/a.srm", tmp, &v, on_read, NULL) && stub_tap
            && stub_tap_data == stub_pending.user_data,
            "read %u: the download is tapped, for its own request", i);
      if (!stub_tap)
         continue;
      feed(c[i].plan);
      reply(c[i].status, c[i].headers);
      CHECK(!strcmp(v.md5, c[i].want), "read %u (\"%s\", %d): MD5 \"%s\", wanted \"%s\"",
            i, c[i].plan, c[i].status, v.md5, c[i].want);
   }

   /* Nobody to tell */
   start_fresh(&run, true);
   filestream_write_file(tmp, "hello", 5);
   webdav_read("saves/a.srm", tmp, NULL, on_read, NULL);
   feed("hello");
   reply(200, framed);
   filestream_write_file(tmp, "SAVEDATA", 8);
}

/* Large files go to a Nextcloud in pieces, those that are there stay when it
 * is cut off, and the next sync sends the others. A letter for each request:
 * Make the collection, a piece's number, Join, Drop, Whole. */
static void test_pieces(const char *tmp)
{
#define NC "http://127.0.0.1/remote.php/dav/files/u/ra/"
#define UP "http://127.0.0.1/remote.php/dav/uploads/u/retroarch-"
   static const struct
   {
      int64_t     len;
      const char *etag;
      /* the answers, the last one to all after it; what is asked */
      int         said[10];
      const char *asked;
      bool        ok, refused;
      /* and in the next sync, where all goes well unless it says 404 first */
      int         then;
      const char *next;
   } c[] = {
      /* larger ones as they go fast */
      { 25, "\"v1\"", { 201 }, "M124J", true, false, 0, NULL },
      { 25, "", { 201 }, "M124J", true, false, 0, NULL },
      { 25, NULL, { 201 }, "M124J", true, false, 0, NULL },
      { 10, "\"v1\"", { 201 }, "W", true, false, 0, NULL },
      /* no answer, once, and for good; from the smallest again */
      { 25, "\"v1\"", { 201, 201, -1, 201 }, "M12235J", true, false, 0, NULL },
      { 25, "\"v1\"", { 201, 201, -1 }, "M1222", false, false, 0, "235J" },
      { 25, "\"v1\"", { 201, -1 }, "M111", false, false, 0, "M124J" },
      { 25, "\"v1\"", { -1 }, "MMM", false, false, 0, "M124J" },
      { 25, "\"v1\"", { 201, 201, 201, 201, -1 }, "M124JJJ", false, false, 0, "J" },
      { 25, "\"v1\"", { 201, 201, 503 }, "M12", false, false, 0, "235J" },
      /* made, without an answer */
      { 25, "\"v1\"", { -1, 405, 201 }, "MM124J", true, false, 0, NULL },
      /* the server has let go of them by then */
      { 25, "\"v1\"", { 201, 201, -1 }, "M1222", false, false, 404, "2M124J" },
      /* another device's is there; or it was joined, without an answer */
      { 25, "\"v1\"", { 201, 201, 201, 201, 412 }, "M124JD", false, true, 0, "M124J" },
      { 25, "\"v1\"", { 201, 201, 201, 201, -1, 404 }, "M124JJD", false, true, 0, "M124J" },
      /* no room for it */
      { 25, "\"v1\"", { 201, 507 }, "M1", false, false, 0, "M124J" },
      /* nothing of the kind, for all of the sync */
      { 25, "\"v1\"", { 403, 201 }, "MW", true, false, 0, NULL },
      /* sent whole, it was cut off */
      { 10, "\"v1\"", { -1, 201 }, "WM12J", true, false, 0, NULL }
   };
   webdav_state_t      *webdav_st = webdav_state_get_ptr();
   char                 dir[96], md5[33];
   char                *note;
   char                *data = (char*)malloc(25 << 20);
   unsigned             i, turn;
   cloud_sync_version_t v;

   for (i = 0; i < (25u << 20); i++)
      data[i] = (char)((i * 31) >> 5);
   snprintf(dir, sizeof(dir), "%s_notes", tmp);
   path_mkdir(dir);
   strlcpy(webdav_st->notes, dir, sizeof(webdav_st->notes));
   strlcpy(webdav_st->url, NC, sizeof(webdav_st->url));
   note = cloud_sync_note_path(dir, WEBDAV_NOTE_PREFIX, webdav_st->url, "a.state");
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      MD5_CTX       ctx;
      unsigned char digest[16];
      size_t        len = (size_t)c[i].len << 20;
      filestream_write_file(tmp, data, (int64_t)len);
      MD5_Init(&ctx);
      MD5_Update(&ctx, data, (unsigned long)len);
      MD5_Final(digest, &ctx);
      cloud_sync_md5_hex(md5, digest);
      for (turn = 0; turn < (c[i].next ? 2u : 1u); turn++)
      {
         run_t       run;
         char        asked[32];
         size_t      pos   = 0;
         unsigned    k     = 0;
         RFILE      *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE);
         start_fresh(&run, true);
         webdav_st->no_chunks    = false;
         webdav_st->guess_missed = false;
         memset(&v, 0, sizeof(v));
         strlcpy(v.have, md5, sizeof(v.have));
         if (c[i].etag)
         {
            v.known = true;
            strlcpy(v.etag, c[i].etag, sizeof(v.etag));
         }
         webdav_update("a.state", rfile, &v, on_done, &run);
         while (stub_has_pending && pos + 1 < sizeof(asked))
         {
            http_transfer_data_t resp;
            stub_request_t req  = stub_pending;
            const char    *name = strncmp(req.url, UP, sizeof(UP) - 1) ? NULL
               : req.url + sizeof(UP) - 1 + 24;
            int            said = turn ? (c[i].then && !k ? c[i].then : 201) : c[i].said[k];
            stub_has_pending = false;
            if (!strstr(req.url, "/uploads/") && !strcmp(req.method, "MKCOL"))
            {
               memset(&resp, 0, sizeof(resp));
               resp.status = 201;
               req.cb(NULL, &resp, req.user_data, NULL);
               continue;
            }
            if (k < 9 && c[i].said[k + 1])
               k++;
            else if (turn)
               k = 1;
            asked[pos++] = !strcmp(req.url, NC "a.state") ? 'W' : !name ? '?'
               : !strcmp(req.method, "MKCOL") && !*name  ? 'M'
               : !strcmp(req.method, "DELETE") && !*name ? 'D'
               : !strcmp(req.method, "MOVE") && !strcmp(name, "/.file") ? 'J'
               : !strcmp(req.method, "PUT") && !strncmp(name, "/0000", 5) ? name[5] : '?';
            if (name)
            {
               CHECK(strstr(req.headers, "Destination: " NC "a.state\r\n") != NULL,
                     "pieces %u: %s says where to", i, req.method);
               CHECK(strncmp(req.headers, "Authorization: Basic ", 21) == 0, "pieces %u: and who", i);
            }
            if (asked[pos - 1] == 'J')
               CHECK(     !c[i].etag ? !strstr(req.headers, "If: ") && !strstr(req.headers, "Overwrite")
                     : *c[i].etag ? strstr(req.headers, "\r\nIf: <" NC "a.state> ([\"v1\"])\r\n") != NULL
                     : strstr(req.headers, "\r\nOverwrite: F\r\n") != NULL,
                     "pieces %u: joined over that version, got %s", i, req.headers);
            memset(&resp, 0, sizeof(resp));
            resp.status  = said;
            resp.headers = "ETag: \"v2\"\0";
            req.cb(NULL, &resp, req.user_data, NULL);
         }
         asked[pos] = '\0';
         CHECK(!strcmp(asked, turn ? c[i].next : c[i].asked), "pieces %u.%u: asked %s, wanted %s",
               i, turn, asked, turn ? c[i].next : c[i].asked);
         CHECK(run.calls == 1 && run.success == (turn || c[i].ok), "pieces %u.%u: %u reports, %d",
               i, turn, run.calls, run.success);
         CHECK(v.refused == (!turn && c[i].refused), "pieces %u.%u: refused %d", i, turn, v.refused);
         if (run.success)
            CHECK(v.known && !strcmp(v.etag, "\"v2\"") && !strcmp(v.md5, md5)
                  && !path_is_valid(note), "pieces %u.%u: it is there: %s %s", i, turn, v.etag, v.md5);
         filestream_close(rfile);
      }
      filestream_delete(note);
   }
   free(note);
   free(data);
   rmdir(dir);
   webdav_st->notes[0] = '\0';
   strlcpy(webdav_st->url, BASE, sizeof(webdav_st->url));
   filestream_write_file(tmp, "SAVEDATA", 8);
#undef NC
#undef UP
}

/* Other servers: Apache writes a part of a file where it belongs, which goes
 * into one in "deleted/" that is moved then. What says no, or yes and does
 * something else, gets the file whole. Two bytes to try it, 1 and 2, Look,
 * a piece's number from a, Join, Whole, and the directory. */
static void test_ranges(const char *tmp)
{
#define TMP BASE "deleted/retroarch-"
   enum { APACHE = 0, GO, REFUSES, NO_LARGE, NO_MOVE, NO_DIR, NO_LOOK, OTHERS };
   static const struct
   {
      int         server;
      const char *etag;
      int64_t     len;
      unsigned    lost;       /* this request and all after it get no answer */
      const char *asked;
      bool        ok, refused;
      unsigned    forgotten;
      const char *next;       /* in the next sync, and with the file gone first */
      const char *gone;
   } c[] = {
      { APACHE,   "\"v1\"", 25, 0, "d12LabdLJ", true, false, 0, NULL, NULL },
      { APACHE,   "",       25, 0, "d12LabdLJ", true, false, 0, NULL, NULL },
      { APACHE,   NULL,     25, 0, "d12LabdLJ", true, false, 0, NULL, NULL },
      { APACHE,   "\"v1\"", 10, 0, "W",         true, false, 0, NULL, NULL },
      { APACHE,   "\"v1\"", 25, 6, "d12Labbb",  false, false, 0, "LbceLJ", "Ld12LabdLJ" },
      { APACHE,   "\"v1\"", 25, 5, "d12Laaa",   false, false, 0, "d12LabdLJ", NULL },
      { APACHE,   "\"v1\"", 25, 9, "d12LabdLJJJ", false, false, 0, "LJ", "Ld12LabdLJ" },
      { GO,       "\"v1\"", 25, 0, "d12LW",     true, false, 1, NULL, NULL },
      { REFUSES,  "\"v1\"", 25, 0, "d12W",      true, false, 1, NULL, NULL },
      { NO_LARGE, "\"v1\"", 25, 0, "d12LabW",   true, false, 1, NULL, NULL },
      { NO_MOVE,  "\"v1\"", 25, 0, "d12LabdLJW", true, false, 1, NULL, NULL },
      { NO_DIR,   "\"v1\"", 25, 0, "dW",        true, false, 1, NULL, NULL },
      { NO_LOOK,  "\"v1\"", 25, 0, "d12LW",     true, false, 1, NULL, NULL },
      { OTHERS,   "\"v1\"", 25, 0, "d12LabdLJ", false, true, 1, NULL, NULL }
   };
   extern unsigned      stub_forgotten;
   extern size_t        stub_put_len;
   webdav_state_t      *webdav_st = webdav_state_get_ptr();
   char                 dir[96], md5[33];
   char                *note;
   char                *data = (char*)malloc(25 << 20);
   unsigned             i, turn;

   for (i = 0; i < (25u << 20); i++)
      data[i] = (char)((i * 31) >> 5);
   snprintf(dir, sizeof(dir), "%s_notes", tmp);
   path_mkdir(dir);
   strlcpy(webdav_st->notes, dir, sizeof(webdav_st->notes));
   note = cloud_sync_note_path(dir, WEBDAV_NOTE_PREFIX, webdav_st->url, "a.state");
   for (i = 0; i < 2 * sizeof(c) / sizeof(c[0]); i++)
   {
      /* the second time round, with the file gone by the next sync */
      unsigned      n     = i / 2;
      bool          gone  = (i & 1) != 0;
      const char   *next  = gone ? c[n].gone : c[n].next;
      int64_t       size  = -1;
      size_t        len   = (size_t)c[n].len << 20;
      MD5_CTX       ctx;
      unsigned char digest[16];
      if (gone && !next)
         continue;
      filestream_write_file(tmp, data, (int64_t)len);
      MD5_Init(&ctx);
      MD5_Update(&ctx, data, (unsigned long)len);
      MD5_Final(digest, &ctx);
      cloud_sync_md5_hex(md5, digest);
      stub_forgotten = 0;
      for (turn = 0; turn < (next ? 2u : 1u); turn++)
      {
         run_t                run;
         cloud_sync_version_t v;
         char                 asked[32];
         size_t               pos   = 0;
         const char          *want  = turn ? next : c[n].asked;
         RFILE               *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE);
         start_fresh(&run, true);
         webdav_st->no_chunks    = false;
         webdav_st->ranges       = false;
         webdav_st->guess_missed = false;
         if (turn && gone)
            size = -1;
         memset(&v, 0, sizeof(v));
         strlcpy(v.have, md5, sizeof(v.have));
         if (c[n].etag)
         {
            v.known = true;
            strlcpy(v.etag, c[n].etag, sizeof(v.etag));
         }
         webdav_update("a.state", rfile, &v, on_done, &run);
         while (stub_has_pending && pos + 1 < sizeof(asked))
         {
            http_transfer_data_t resp;
            char           length[64];
            long           from = 0, to = 0, all = 0;
            int            said = 201;
            stub_request_t req  = stub_pending;
            const char    *cr   = strstr(req.headers, "\r\nContent-Range: bytes ");
            bool           ours = !strncmp(req.url, TMP, sizeof(TMP) - 1);
            stub_has_pending = false;
            memset(length, 0, sizeof(length));
            if (cr)
               CHECK(sscanf(cr, "\r\nContent-Range: bytes %ld-%ld/%ld", &from, &to, &all) == 3
                     && all == (long)len && from <= to && to < all, "ranges %u: %s", i, cr);
            if (!strcmp(req.method, "MKCOL"))
            {
               asked[pos++] = 'd';
               if (c[n].server == NO_DIR)
                  said = 403;
            }
            else if (!ours)
               asked[pos++] = !strcmp(req.url, BASE "a.state") && !strcmp(req.method, "PUT")
                  && !cr ? 'W' : '?';
            else if (!strcmp(req.method, "HEAD"))
            {
               asked[pos++] = 'L';
               said = size < 0 ? 404 : c[n].server == NO_LOOK ? 405 : 200;
               snprintf(length, sizeof(length), "Content-Length: %ld", (long)size);
            }
            else if (!strcmp(req.method, "MOVE"))
            {
               asked[pos++] = 'J';
               said = c[n].server == NO_MOVE ? 403 : c[n].server == OTHERS ? 412 : 204;
               CHECK(size == (int64_t)len, "ranges %u: joined at %ld", i, (long)size);
               CHECK(strstr(req.headers, "Destination: " BASE "a.state\r\n") != NULL,
                     "ranges %u: to where", i);
               CHECK(     !c[n].etag ? !strstr(req.headers, "If: ") && !strstr(req.headers, "Overwrite")
                     : *c[n].etag ? strstr(req.headers, "\r\nIf: <" BASE "a.state> ([\"v1\"])\r\n") != NULL
                     : strstr(req.headers, "\r\nOverwrite: F\r\n") != NULL,
                     "ranges %u: over that version, got %s", i, req.headers);
            }
            else
            {
               asked[pos++] = stub_put_len == 1 ? (from ? '2' : '1')
                  : (char)('a' + from / (5 << 20));
               CHECK(!cr || (size_t)(to - from + 1) == stub_put_len,
                     "ranges %u: %lu bytes for %s", i, (unsigned long)stub_put_len, cr);
               CHECK(!strstr(req.headers, "Destination"), "ranges %u: not said of a piece", i);
               if (cr && (c[n].server == REFUSES || (c[n].server == NO_LARGE && from > 1)))
                  said = c[n].server == REFUSES ? 501 : 413;
               else if (c[n].server == GO)
                  size = (int64_t)stub_put_len;
               else if (cr)
                  size = to + 1 > size ? to + 1 : size;
               else
                  size = (int64_t)stub_put_len;
            }
            CHECK(strncmp(req.headers, "Authorization: Basic ", 21) == 0, "ranges %u: and who", i);
            memset(&resp, 0, sizeof(resp));
            resp.status  = !turn && c[n].lost && pos >= c[n].lost ? -1 : said;
            resp.headers = *length ? length : (char*)"X: y\0";
            req.cb(NULL, &resp, req.user_data, NULL);
         }
         asked[pos] = '\0';
         CHECK(!strcmp(asked, want), "ranges %u.%u: asked %s, wanted %s", i, turn, asked, want);
         CHECK(run.calls == 1 && run.success == (turn || c[n].ok), "ranges %u.%u: %u reports, %d",
               i, turn, run.calls, run.success);
         CHECK(v.refused == (!turn && c[n].refused), "ranges %u.%u: refused %d", i, turn, v.refused);
         if (run.success)
            CHECK(!strcmp(v.md5, md5) && !path_is_valid(note), "ranges %u.%u: it is there: %s",
                  i, turn, v.md5);
         filestream_close(rfile);
      }
      CHECK(stub_forgotten == c[n].forgotten, "ranges %u: %u removed", i, stub_forgotten);
      filestream_delete(note);
   }
   free(note);
   free(data);
   rmdir(dir);
   webdav_st->notes[0] = '\0';
   filestream_write_file(tmp, "SAVEDATA", 8);
#undef TMP
}

int main(void)
{
   settings_t     *settings  = config_get_ptr();
   webdav_state_t *webdav_st = webdav_state_get_ptr();
   char tmp[64];
   FILE *f;

   snprintf(tmp, sizeof(tmp), "/tmp/webdav_backup_%ld", (long)getpid());
   if ((f = fopen(tmp, "wb")))
   {
      fputs("SAVEDATA", f);
      fclose(f);
   }

   strlcpy(settings->arrays.webdav_username, "user",
         sizeof(settings->arrays.webdav_username));
   strlcpy(settings->arrays.webdav_password, "pass",
         sizeof(settings->arrays.webdav_password));
   capture();
   strlcpy(webdav_st->url, BASE, sizeof(webdav_st->url));
   webdav_st->dav_verified = true;


   test_collection_cache();
   test_backup_then_put(tmp);
   test_nothing_to_back_up(tmp);
   test_backup_fails(tmp);
   test_destructive(tmp);
   test_manifest(tmp);
   test_each_request_reauths(tmp);
   test_delete_already_gone();
   test_move_forbidden();
   test_guess(tmp);
   test_new_files(tmp);
   test_new_is_there(tmp);
   test_condition_out_of_memory(tmp);
   test_backup_name_taken(tmp);
   test_version_condition(tmp);
   test_list(tmp);
   test_pieces(tmp);
   test_ranges(tmp);
   test_side_by_side(tmp, 0, false);
   test_side_by_side(tmp, 0, true);
   test_side_by_side(tmp, 1, false);
   test_side_by_side(tmp, 5, false);
   test_requests_that_cannot_start(tmp);
   test_read_hashes(tmp);

   webdav_dirs_free(webdav_st);
   webdav_cleanup_digest();
   test_no_options(tmp); /* leaves another server */
   remove(tmp);

   if (failures)
   {
      printf("\n%u check(s) failed\n", failures);
      return 1;
   }
   printf("\nall WebDAV upload backup checks passed\n");
   return 0;
}
