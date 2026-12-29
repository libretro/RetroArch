/* Harness for the Google Drive driver's uploads under non-destructive
 * sync.
 *
 * With destructive sync off, a Google Drive delete keeps the server's
 * copy, renamed in place to <name>-<yymmdd-hhmmss>, but an upload
 * replaced the file's content outright: the setting protected against
 * deletes and not against overwrites.  An upload to an existing file
 * now first asks Drive to copy it (files.copy) to that name in the same
 * folder, then PATCHes the new content.  The test plays the Drive API
 * and checks, request by request:
 *
 * - the copy comes before the PATCH, is made from the right file, into
 *   the same folder, under <name>-<yymmdd-hhmmss>;
 * - a failed copy stops the upload, reported once, with no PATCH;
 * - a 401 on the copy refreshes the token and goes round again, and the
 *   PATCH after a successful copy still has its own 401 retry;
 * - destructive sync, a file that does not exist yet (created, nothing
 *   to keep) and the server manifest skip the copy.
 *
 * Includes the driver's translation unit so it is tested as shipped.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>

#include <boolean.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>

#include "../../../network/cloud_sync/google_drive.c"

#include "stubs_retroarch.h"

#define MAX_STEPS 24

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

typedef enum { REQ_OTHER, REQ_SEARCH, REQ_COPY, REQ_PATCH, REQ_CREATE, REQ_TOKEN } req_kind_t;

typedef struct
{
   bool exists;          /* search finds the file */
   int  copy_status[4];  /* consumed in order; 0 = 200 */
   int  patch_status[4];
} script_t;

typedef struct
{
   stub_request_t req[MAX_STEPS];
   req_kind_t     kind[MAX_STEPS];
   unsigned       steps;
   unsigned       calls;
   bool           success;
} run_t;

static void on_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   run_t *run = (run_t*)user_data;
   (void)path; (void)file;
   run->calls++;
   run->success = success;
}

static req_kind_t classify(const stub_request_t *req)
{
   if (strstr(req->url, "oauth2.googleapis.com/token"))
      return REQ_TOKEN;
   if (strstr(req->url, "/files?q="))
      return REQ_SEARCH;
   if (strstr(req->url, "/copy"))
      return REQ_COPY;
   if (!strcmp(req->method, "PATCH") && strstr(req->url, "uploadType=media"))
      return REQ_PATCH;
   /* a folder, and a file with its content */
   if (!strcmp(req->method, "POST") && (   !strcmp(req->url, GDRIVE_API_BASE "/files")
            || !strcmp(req->url, GDRIVE_UPLOAD_BASE
               "/files?uploadType=multipart&fields=id,md5Checksum")))
      return REQ_CREATE;
   return REQ_OTHER;
}

static void run_update(const char *path, bool destructive,
      const script_t *script, run_t *run, const char *tmp)
{
   static char found[]   = "{\"files\":[{\"id\":\"FILE1\"}]}";
   static char none[]    = "{\"files\":[]}";
   static char copied[]  = "{\"id\":\"COPY1\"}";
   static char created[] = "{\"id\":\"NEW1\"}";
   static char token[]   = "{\"access_token\":\"token-2\",\"expires_in\":3599}";
   static char empty[]   = "{}";
   unsigned ncopy = 0, npatch = 0;
   RFILE *rfile;

   memset(run, 0, sizeof(*run));
   config_get_ptr()->bools.cloud_sync_destructive = destructive;
   strlcpy(gdrive_st.access_token, "token-1", sizeof(gdrive_st.access_token));
   stub_has_pending        = false;
   stub_pending.overlapped = false;

   rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(gdrive_update(path, rfile, NULL, on_done, run), "%s: update must start", path);

   while (stub_has_pending && run->steps < MAX_STEPS)
   {
      http_transfer_data_t resp;
      stub_request_t req = stub_pending;
      req_kind_t kind    = classify(&req);

      stub_has_pending = false;
      run->kind[run->steps]  = kind;
      run->req[run->steps++] = req;

      memset(&resp, 0, sizeof(resp));
      resp.status = 200;
      resp.data   = empty;
      switch (kind)
      {
         case REQ_SEARCH: resp.data = script->exists ? found : none; break;
         case REQ_COPY:
            if (ncopy < 4 && script->copy_status[ncopy])
               resp.status = script->copy_status[ncopy];
            ncopy++;
            resp.data = copied;
            break;
         case REQ_PATCH:
            if (npatch < 4 && script->patch_status[npatch])
               resp.status = script->patch_status[npatch];
            npatch++;
            break;
         case REQ_CREATE: resp.data = created; break;
         case REQ_TOKEN:  resp.data = token;   break;
         default: break;
      }
      resp.len = strlen(resp.data);
      req.cb(NULL, &resp, req.user_data, NULL);
   }

   CHECK(!stub_pending.overlapped, "%s: requests overlapped", path);
   filestream_close(rfile);
}

static int find(const run_t *run, req_kind_t kind, unsigned from)
{
   unsigned i;
   for (i = from; i < run->steps; i++)
      if (run->kind[i] == kind)
         return (int)i;
   return -1;
}

static unsigned count(const run_t *run, req_kind_t kind)
{
   unsigned i, n = 0;
   for (i = 0; i < run->steps; i++)
      n += (run->kind[i] == kind);
   return n;
}

/* {"name":"a.srm-yymmdd-hhmmss","parents":["F_SAVES"]} */
static bool copy_body_ok(const char *body)
{
   static const char want[] = "{\"name\":\"a.srm-";
   const char *p = body + sizeof(want) - 1;
   int i;
   if (strncmp(body, want, sizeof(want) - 1))
      return false;
   for (i = 0; i < 13; i++)
      if (i == 6 ? p[i] != '-' : !isdigit((unsigned char)p[i]))
         return false;
   return !strcmp(p + 13, "\",\"parents\":[\"F_SAVES\"]}");
}

static void test_copy_then_patch(const char *tmp)
{
   script_t script = {true, {0}, {0}};
   run_t    run;
   int      copy, patch;

   run_update("saves/a.srm", false, &script, &run, tmp);
   copy  = find(&run, REQ_COPY, 0);
   patch = find(&run, REQ_PATCH, 0);

   CHECK(copy >= 0, "non-destructive upload must copy the existing file first");
   CHECK(patch >= 0, "non-destructive upload must still upload");
   CHECK(copy < 0 || patch < 0 || copy < patch, "the copy must come before the PATCH");
   if (copy >= 0)
   {
      CHECK(!strcmp(run.req[copy].url, GDRIVE_API_BASE "/files/FILE1/copy?fields=id,md5Checksum"),
            "the copy must be made from the file being replaced, got %s",
            run.req[copy].url);
      CHECK(copy_body_ok(run.req[copy].body),
            "the copy must be named a.srm-<yymmdd-hhmmss> in the same folder, got %s",
            run.req[copy].body);
   }
   if (patch >= 0)
   {
      CHECK(run.req[patch].streamed && run.req[patch].rewound,
            "the upload body must be pulled from the open file and restart");
      CHECK(run.req[patch].body_len == 8
            && !strcmp(run.req[patch].body, "SAVEDATA"),
            "the upload must carry the whole file, got %u bytes \"%s\"",
            (unsigned)run.req[patch].body_len, run.req[patch].body);
   }
   CHECK(run.calls == 1 && run.success, "non-destructive upload must succeed once");
}

static void test_copy_fails(const char *tmp)
{
   script_t script = {true, {500}, {0}};
   run_t    run;

   run_update("saves/a.srm", false, &script, &run, tmp);
   CHECK(!count(&run, REQ_PATCH), "a failed copy must stop the upload");
   CHECK(run.calls == 1 && !run.success, "a failed copy must report failure once");
}

static void test_token_refresh(const char *tmp)
{
   script_t script = {true, {401}, {401}};
   run_t    run;

   run_update("saves/a.srm", false, &script, &run, tmp);
   CHECK(count(&run, REQ_TOKEN) == 2,
         "a 401 on the copy and a 401 on the PATCH must each refresh the token, saw %u",
         count(&run, REQ_TOKEN));
   CHECK(count(&run, REQ_COPY) == 2 && count(&run, REQ_PATCH) == 2,
         "copy and PATCH must each be retried once after the refresh");
   CHECK(run.calls == 1 && run.success, "one 401 each must still succeed, once");
   {
      int first = find(&run, REQ_PATCH, 0);
      int again = first >= 0 ? find(&run, REQ_PATCH, (unsigned)first + 1) : -1;
      CHECK(again >= 0, "the PATCH must be sent a second time");
      if (again >= 0)
      {
         CHECK(!strcmp(run.req[again].body, "SAVEDATA"),
               "the retried PATCH must carry the whole file again, got \"%s\"",
               run.req[again].body);
         CHECK(strstr(run.req[again].headers, "Bearer token-2\r\n") != NULL,
               "the retried PATCH must carry the refreshed token, got %s",
               run.req[again].headers);
      }
   }
   CHECK(!strcmp(gdrive_st.access_token, "token-2"),
         "the refreshed token must be the one held, got %s",
         gdrive_st.access_token);
}

static void test_no_backup_wanted(const char *tmp)
{
   script_t exists  = {true, {0}, {0}};
   script_t missing = {false, {0}, {0}};
   run_t    run;

   run_update("saves/a.srm", true, &exists, &run, tmp);
   CHECK(!count(&run, REQ_COPY) && count(&run, REQ_PATCH) == 1
         && run.calls == 1 && run.success,
         "destructive upload must PATCH without a copy");

   run_update("saves/a.srm", false, &missing, &run, tmp);
   CHECK(!count(&run, REQ_COPY) && count(&run, REQ_CREATE) == 1
         && !count(&run, REQ_PATCH) && run.calls == 1 && run.success,
         "a file that does not exist yet has nothing to keep, and is sent at once");

   run_update(CLOUD_SYNC_SERVER_MANIFEST, false, &exists, &run, tmp);
   CHECK(!count(&run, REQ_COPY) && count(&run, REQ_PATCH) == 1
         && run.calls == 1 && run.success,
         "the server manifest must be replaced without a copy");
}

/* Only a whole list says that a file is not there: taken from anything
 * else, a read would call the server empty, an upload would make a second
 * file of the same name and a delete would be called done. */
static void test_answer_without_a_list(const char *tmp)
{
   static const struct { const char *body; bool ok; } c[] = {
      { "{\"files\":[]}", true },
      { "{\"incompleteSearch\":false,\"files\":[]}", true },
      { "", false },
      { "{}", false },
      { "{\"files\":[", false },
      { "{\"files\":[{\"id\":\"FI", false },
      { "<html>Sign in</html>", false }
   };
   unsigned i, op;

   config_get_ptr()->bools.cloud_sync_destructive = true;
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
      for (op = 0; op < 4; op++)
      {
         http_transfer_data_t resp;
         stub_request_t       req;
         run_t                run;
         RFILE               *rfile = NULL;

         memset(&run, 0, sizeof(run));
         stub_has_pending = false;
         if (op == 0)
            gdrive_read("saves/a.srm", tmp, NULL, on_done, &run);
         else if (op == 1)
            gdrive_delete("saves/a.srm", NULL, on_done, &run);
         else
         {
            rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE);
            gdrive_update(op == 2 ? "saves/a.srm" : "newdir/a.srm",
                  rfile, NULL, on_done, &run);
         }
         req = stub_pending;
         CHECK(stub_has_pending && classify(&req) == REQ_SEARCH, "a search comes first");
         stub_has_pending = false;
         memset(&resp, 0, sizeof(resp));
         resp.status = 200;
         resp.data   = (char*)c[i].body;
         resp.len    = strlen(c[i].body);
         req.cb(NULL, &resp, req.user_data, NULL);

         if (!c[i].ok)
            CHECK(run.calls == 1 && !run.success && !stub_has_pending,
                  "op %u, \"%s\": must fail and send nothing more", op, c[i].body);
         else if (op < 2)
            CHECK(run.calls == 1 && run.success && !stub_has_pending,
                  "op %u, \"%s\": no such file is no failure", op, c[i].body);
         else
         {
            CHECK(!run.calls && stub_has_pending
                  && classify(&stub_pending) == REQ_CREATE,
                  "op %u, \"%s\": must go on to create it", op, c[i].body);
            /* let it end */
            req              = stub_pending;
            stub_has_pending = false;
            req.cb(NULL, NULL, req.user_data, NULL);
            CHECK(run.calls == 1 && !run.success, "a failed create is reported");
         }
         if (rfile)
            filestream_close(rfile);
      }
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

static void on_read(void *user_data, const char *path, bool success,
      RFILE *file)
{
   run_t *run = (run_t*)user_data;
   (void)path;
   run->calls++;
   run->success = success;
   if (file)
      filestream_close(file);
}

/* A file read comes with the MD5 of what was received: hashed as it came,
 * so nobody reads the file back for it.  Only of a file that is handed
 * over, and of nothing an earlier request or attempt received: a download
 * refused for its token is asked for again, and hashed again. */
static void test_read_hashes(const char *tmp)
{
   static char found[]  = "{\"files\":[{\"id\":\"FILE1\"}]}";
   static char token[]  = "{\"access_token\":\"token-2\",\"expires_in\":3599}";
   static char framed[] = "Content-Length: 5\0";
   static const struct { const char *plan; int status; char *headers;
      bool file; const char *again; const char *want; } c[] = {
      { "hel|lo",      200, framed, true,  NULL,    "5d41402abc4b2a76b9719d911017c592" },
      { "junk<hello",  200, framed, true,  NULL,    "5d41402abc4b2a76b9719d911017c592" },
      { "junk<he|llo", 200, framed, true,  NULL,    "5d41402abc4b2a76b9719d911017c592" },
      { "",            200, framed, true,  NULL,    "d41d8cd98f00b204e9800998ecf8427e" },
      { "junk<",       200, framed, true,  NULL,    "d41d8cd98f00b204e9800998ecf8427e" },
      { "hello",       500, NULL,   true,  NULL,    "" },
      { "hello",       200, NULL,   true,  NULL,    "" },
      { "hello",       200, framed, false, NULL,    "" },
      { "Unauthorized", 401, NULL,  true,  "hello", "5d41402abc4b2a76b9719d911017c592" }
   };
   unsigned i;

   CHECK((cloud_sync_google_drive.flags & CLOUD_SYNC_DRIVER_FLG_HASHES) != 0,
         "the driver says it hashes what it reads");
   for (i = 0; i <= sizeof(c) / sizeof(c[0]); i++)
   {
      /* the last time round, with nobody to tell */
      bool                 told  = i < sizeof(c) / sizeof(c[0]);
      unsigned             k     = told ? i : 0;
      const char          *plan  = c[k].plan;
      int                  status = c[k].status;
      unsigned             gets  = 0, steps = 0;
      cloud_sync_version_t v;
      run_t                run;

      memset(&run, 0, sizeof(run));
      memset(&v, 0, sizeof(v));
      remove(tmp);
      if (c[k].file)
         filestream_write_file(tmp, "hello", 5);
      strlcpy(gdrive_st.access_token, "token-1", sizeof(gdrive_st.access_token));
      stub_has_pending = false;
      stub_tap         = NULL;
      CHECK(gdrive_read("saves/a.srm", tmp, told ? &v : NULL, on_read, &run),
            "read %u must start", i);
      while (stub_has_pending && steps++ < MAX_STEPS)
      {
         http_transfer_data_t resp;
         stub_request_t       req = stub_pending;
         req_kind_t           kind = classify(&req);

         stub_has_pending = false;
         memset(&resp, 0, sizeof(resp));
         resp.status = 200;
         resp.data   = (char*)"{}";
         if (kind == REQ_SEARCH)
            resp.data = found;
         else if (kind == REQ_TOKEN)
            resp.data = token;
         else if (strstr(req.url, "alt=media"))
         {
            CHECK(stub_tap && stub_tap_data == req.user_data,
                  "read %u: the download is tapped, for its own request", i);
            if (!stub_tap)
               break;
            feed(plan);
            stub_tap     = NULL;
            resp.status  = status;
            resp.headers = status == 200 ? c[k].headers : NULL;
            resp.data    = NULL;
            gets++;
            /* asked again, it is sent */
            if (c[k].again)
            {
               plan   = c[k].again;
               status = 200;
               if (gets == 2)
                  resp.headers = framed;
            }
         }
         resp.len = resp.data ? strlen(resp.data) : 0;
         req.cb(NULL, &resp, req.user_data, NULL);
      }
      CHECK(run.calls == 1 && gets == (c[k].again ? 2u : 1u),
            "read %u: %u reports after %u downloads", i, run.calls, gets);
      CHECK(v.known == (*v.md5 != 0) && !strcmp(v.etag, v.md5),
            "read %u: and that is its version, %d \"%s\"", i, v.known, v.etag);
      CHECK(!strcmp(v.md5, told ? c[k].want : ""),
            "read %u (\"%s\", %d): MD5 \"%s\", wanted \"%s\"",
            i, c[k].plan, c[k].status, v.md5, c[k].want);
   }
   /* One that goes on from what an earlier sync left, or was put together:
    * the caller sees to it, and the version is what Drive says it is */
   for (i = 0; i < 4; i++)
   {
      static const char theirs[] = "5d41402abc4b2a76b9719d911017c592";
      extern unsigned      stub_partials;
      http_transfer_data_t resp;
      stub_request_t       req;
      cloud_sync_version_t v;
      run_t                run;
      char                 body[200];

      memset(&run, 0, sizeof(run));
      memset(&v, 0, sizeof(v));
      v.keep = true;
      remove(tmp);
      if (i != 1)
         filestream_write_file(tmp, "hello", 5);
      stub_has_pending = false;
      stub_partials    = 0;
      gdrive_read("saves/a.srm", tmp, &v, on_read, &run);
      snprintf(body, sizeof(body), "{\"files\":[{\"id\":\"FILE1\",\"md5Checksum\":\"%s\"}]}", theirs);
      while (stub_has_pending && classify(&stub_pending) == REQ_SEARCH)
      {
         req              = stub_pending;
         stub_has_pending = false;
         memset(&resp, 0, sizeof(resp));
         resp.status      = 200;
         resp.data        = body;
         resp.len         = strlen(body);
         req.cb(NULL, &resp, req.user_data, NULL);
      }
      CHECK(stub_has_pending && stub_partials == 1, "kept %u: what there is goes on", i);
      req              = stub_pending;
      stub_has_pending = false;
      /* 3: all of it came */
      if (i == 3)
         stub_tap(stub_tap_data, NULL, 0);
      if (i == 1)
         filestream_write_file(tmp, "hello", 5);
      stub_tap(stub_tap_data, i == 1 || i == 3 ? "hello" : "lo", i == 1 || i == 3 ? 5 : 2);
      memset(&resp, 0, sizeof(resp));
      resp.status  = 200;
      resp.headers = framed;
      resp.pieced  = i == 2;
      req.cb(NULL, &resp, req.user_data, NULL);
      CHECK(run.calls == 1 && v.known && !strcmp(v.etag, theirs), "kept %u: version \"%s\"", i, v.etag);
      CHECK(v.resumed == (i == 0 || i == 2), "kept %u: resumed %d", i, v.resumed);
      CHECK(!strcmp(v.md5, i == 1 || i == 3 ? theirs : ""), "kept %u: MD5 \"%s\"", i, v.md5);
   }
   filestream_write_file(tmp, "SAVEDATA", 8);
}

/* What a list handed over, and how */
static char listed[16384];
static bool listed_file;
static void on_list(void *user_data, const char *path, bool success, RFILE *file)
{
   run_t  *run = (run_t*)user_data;
   int64_t n   = file ? filestream_read(file, listed, sizeof(listed) - 1) : 0;
   (void)path;
   listed[n > 0 ? n : 0] = '\0';
   listed_file           = file != NULL;
   run->calls++;
   run->success          = success;
   if (file)
      filestream_close(file);
}

static void answer(int status, const char *body)
{
   http_transfer_data_t resp;
   stub_request_t       req = stub_pending;
   char                *own = NULL;
   CHECK(stub_has_pending, "a request must be pending");
   if (!stub_has_pending)
      return;
   stub_has_pending = false;
   memset(&resp, 0, sizeof(resp));
   resp.status = status;
   resp.len    = strlen(body);
   /* sized to the body: a read past it is an ASan report */
   if (resp.len && (own = (char*)malloc(resp.len)))
      memcpy(own, body, resp.len);
   resp.data   = own;
   req.cb(NULL, &resp, req.user_data, NULL);
   free(own);
}

static void list_start(run_t *run, const char *tmp)
{
   memset(run, 0, sizeof(*run));
   gdrive_sync_end(on_list, run);
   memset(run, 0, sizeof(*run));
   strlcpy(gdrive_st.access_token, "token-1", sizeof(gdrive_st.access_token));
   strlcpy(gdrive_st.folder_id, "ROOT", sizeof(gdrive_st.folder_id));
   stub_has_pending        = false;
   stub_pending.overlapped = false;
   strlcpy(listed, "unanswered", sizeof(listed));
   CHECK(cloud_sync_google_drive.cloud_sync_list(tmp, on_list, run),
         "the list must start");
}

/* All the sync made is asked for, and what is under its folder told by
 * walking down from it. */
static void test_list(const char *tmp)
{
#define M1 "0123456789abcdef0123456789abcdef"
#define M2 "ffffffffffffffffffffffffffffffff"
#define F(id, name, parent, md5) "{\"id\":\"" id "\",\"name\":\"" name "\"," \
      "\"mimeType\":\"application/octet-stream\",\"parents\":[\"" parent "\"]," \
      "\"md5Checksum\":\"" md5 "\"}"
#define D(id, name, parent) "{\"parents\":[\"" parent "\"],\"id\":\"" id "\"," \
      "\"mimeType\":\"application/vnd.google-apps.folder\",\"name\":\"" name "\"}"
#define ONE "{\"files\":[" F("a", "a.srm", "ROOT", M1) "]"
   static const char base[] = GDRIVE_API_BASE "/files?q=trashed=false"
      "&fields=nextPageToken,incompleteSearch,"
      "files(id,name,parents,mimeType,md5Checksum)&pageSize=1000";
   /* files before the folders they are in, and those before theirs */
   static const char page1[] = "{\"kind\":\"drive#fileList\",\"incompleteSearch\":false,"
      "\"files\":["
      F("f1", "it's a \\\"#1\\\" \\u00e9.srm", "SUB", M1) ","
      F("f2", "manifest.server", "ROOT", M1) ","
      F("f3", "manifest.server", "SAVES", M1) ","
      F("f4", "a.srm-261225-000000", "SAVES", M1) ","
      F("f5", "x.srm", "ELSEWHERE", M1) ","
      F("f6", "twice.srm", "SAVES", M1) ","
      F("f7", "two.srm", "SAVES", M1) ","
      F("f8", "two.srm", "SAVES", M2) ","
      F("f9", "sla/sh.srm", "SAVES", M1) ","
      F("fa", "ta\\tb.srm", "SAVES", M1) ","
      F("fb", "..", "SAVES", M1) ","
      F("fc", "short.srm", "SAVES", "0123") ","
      F("fg", "long.srm", "SAVES", M1 "-3") ","
      F("fd", "UP.srm", "SAVES", "0123456789ABCDEF0123456789abcdef") ","
      "{\"id\":\"fe\",\"name\":\"shared.srm\"},"
      "{\"id\":\"ff\",\"name\":\"nested.srm\",\"parents\":[\"SAVES\",\"ELSEWHERE\"],"
      "\"owner\":{\"name\":\"me\",\"id\":\"9\",\"tags\":[\"t\"]}}"
      "],\"nextPageToken\":\"~!!~/ x=+&\"}";
   static const char page2[] = "{\"nextPageToken\":\"2\",\"files\":["
      F("f6", "twice.srm", "SAVES", M1) ","
      D("ROOT", "RetroArch", "MYDRIVE") ","
      D("SUB", "sub dir", "SAVES") ","
      D("LOOP1", "loop", "LOOP2") "," D("LOOP2", "loop", "LOOP1") "],"
      "\"other\":[" F("fz", "other.srm", "SAVES", M1) "]}";
   static const char page3[] = "{\"files\":["
      F("g3", "saves", "ROOT", M1) ","
      D("SAVES", "saves", "ROOT") "," D("SAVES2", "saves", "ROOT") ","
      F("g1", "hidden.srm", "SAVES2", M1) ","
      F("g2", "saves", "ROOT", M2) ","
      D("EMPTY", "states", "ROOT") "]}";
   static const char *bad[] = {
      "", "{}", "[]", "{\"files\":{}}", "{\"files\":{\"x\":[]}}", "{\"files\":[", ONE,
      ONE ",\"incompleteSearch\":true}",
      "{\"a\":{\"files\":[]}}",
      "<html>Sign in</html>",
      "{\"error\":{\"code\":403}}" };
   run_t    run;
   unsigned i;

   list_start(&run, tmp);
   CHECK(!strcmp(stub_pending.url, base) && !strcmp(stub_pending.method, "GET"),
         "the first page, got %s", stub_pending.url);
   CHECK(!strcmp(stub_pending.headers, "Authorization: Bearer token-1\r\n"),
         "with the token, got %s", stub_pending.headers);
   answer(200, page1);
   CHECK(!run.calls && stub_has_pending
         && !strncmp(stub_pending.url, base, sizeof(base) - 1)
         && !strcmp(stub_pending.url + sizeof(base) - 1,
            "&pageToken=%7E%21%21%7E/%20x%3D%2B%26"),
         "the next from where it ended, got %s", stub_pending.url);
   /* The token has run out: that page again, with the next one */
   answer(401, "{}");
   CHECK(!run.calls && classify(&stub_pending) == REQ_TOKEN, "the token is refreshed");
   answer(200, "{\"access_token\":\"token-2\",\"expires_in\":3599}");
   CHECK(strstr(stub_pending.url, "x%3D") && strstr(stub_pending.headers, "token-2"),
         "and that page asked for again, got %s", stub_pending.url);
   answer(200, page2);
   CHECK(strstr(stub_pending.url, "&pageToken=2"), "the third, got %s", stub_pending.url);
   /* Each page may be the one to find it so */
   answer(401, "{}");
   answer(200, "{\"access_token\":\"token-3\",\"expires_in\":3599}");
   answer(200, page3);
   CHECK(!stub_has_pending && run.calls == 1 && run.success && listed_file
         && !stub_pending.overlapped, "and that is all");
   CHECK(!strcmp(listed,
            "saves\n"
            "saves/UP.srm\nsaves/long.srm\nsaves/manifest.server\t" M1 "\t" M1 "\nsaves/nested.srm\n"
            "saves/short.srm\nsaves/twice.srm\t" M1 "\t" M1 "\nsaves/two.srm\n"
            "saves/sub dir/it's a \"#1\" \xc3\xa9.srm\t" M1 "\t" M1 "\n"),
         "the sync's files, with an MD5 where it can be told: got \"%s\"", listed);

   /* The folders are known now: a read goes straight to the one listed */
   gdrive_read("saves/sub dir/b.srm", tmp, NULL, on_read, &run);
   CHECK(classify(&stub_pending) == REQ_SEARCH
         && strstr(stub_pending.url, "'SUB'+in+parents"),
         "no search for a folder listed, got %s", stub_pending.url);
   answer(200, "{\"files\":[]}");
   gdrive_read("saves/b.srm", tmp, NULL, on_read, &run);
   CHECK(strstr(stub_pending.url, "'SAVES'+in+parents") != NULL,
         "nor for one there are two of, got %s", stub_pending.url);
   answer(200, "{\"files\":[]}");

   /* Nor is a file listed: it is read by its ID, that once */
#define BY_ID(id) (stub_has_pending && !strcmp(stub_pending.url, \
         GDRIVE_API_BASE "/files/" id "?alt=media"))
#define SEARCHED(name) (stub_has_pending && strstr(stub_pending.url, "q=name='" name "'"))
#define READ(path) do { memset(&run, 0, sizeof(run)); \
         gdrive_read(path, tmp, NULL, on_read, &run); } while (0)
   READ("saves/twice.srm");
   CHECK(BY_ID("f6"), "read by the ID listed, got %s", stub_pending.url);
   answer(500, "");
   CHECK(run.calls == 1 && !run.success && !stub_has_pending, "failed, that is all");
   READ("saves/twice.srm");
   CHECK(SEARCHED("twice.srm"), "then searched for again, got %s", stub_pending.url);
   answer(200, "{\"files\":[]}");
   READ("saves");
   CHECK(SEARCHED("saves"), "two files of a name are searched for, got %s", stub_pending.url);
   answer(200, "{\"files\":[]}");
   READ("saves/nested.sr");
   CHECK(SEARCHED("nested.sr"), "as is one not listed, got %s", stub_pending.url);
   answer(200, "{\"files\":[]}");
   /* Gone since: there may be another by its name */
   READ("saves/long.srm");
   CHECK(BY_ID("fg"), "by its ID, got %s", stub_pending.url);
   answer(404, "{}");
   CHECK(!run.calls && SEARCHED("long.srm"), "gone: searched for, got %s", stub_pending.url);
   answer(200, "{\"files\":[{\"id\":\"NEWER\"}]}");
   CHECK(BY_ID("NEWER"), "and read, got %s", stub_pending.url);
   answer(404, "{}");
   CHECK(run.calls == 1 && !run.success && !stub_has_pending, "a searched one is not searched for twice");
   /* The token runs out */
   READ("saves/short.srm");
   CHECK(BY_ID("fc"), "by its ID, got %s", stub_pending.url);
   answer(401, "{}");
   answer(200, "{\"access_token\":\"token-4\",\"expires_in\":3599}");
   CHECK(!run.calls && SEARCHED("short.srm"), "asked for again, got %s", stub_pending.url);
   answer(200, "{\"files\":[]}");
   CHECK(run.calls == 1 && run.success, "and answered");
   /* Deleted: its ID may be that of the copy kept */
   gdrive_delete("saves/UP.srm", NULL, on_read, &run);
   CHECK(SEARCHED("UP.srm"), "a delete searches, got %s", stub_pending.url);
   answer(200, "{\"files\":[]}");
   READ("saves/UP.srm");
   CHECK(SEARCHED("UP.srm"), "and so does a read after it, got %s", stub_pending.url);
   answer(200, "{\"files\":[]}");
   /* Replaced: as much */
   {
      RFILE *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      gdrive_update("saves/nested.srm", rfile, NULL, on_done, &run);
      answer(500, "");
      if (rfile)
         filestream_close(rfile);
   }
   READ("saves/nested.srm");
   CHECK(SEARCHED("nested.srm"), "and one after an upload, got %s", stub_pending.url);
   answer(200, "{\"files\":[]}");
   /* Not kept past the sync */
   gdrive_sync_end(on_list, &run);
   strlcpy(gdrive_st.folder_id, "ROOT", sizeof(gdrive_st.folder_id));
   READ("saves/nested.srm");
   CHECK(SEARCHED("saves"), "another sync looks for itself, got %s", stub_pending.url);
   answer(500, "");
#undef BY_ID
#undef SEARCHED
#undef READ

   /* More folders than are remembered */
   {
      char  *many = (char*)malloc(65536);
      char  *line;
      size_t pos  = strlcpy(many, "{\"files\":[", 65536);
      for (i = 0; i < GDRIVE_MAX_FOLDERS + 20; i++)
         pos += snprintf(many + pos, 65536 - pos, "%s" D("D%u", "d%03u", "ROOT")
               "," F("X%u", "%u", "D%u", M1), i ? "," : "", i, i, i, i, i);
      strlcpy(many + pos, "]}", 65536 - pos);
      list_start(&run, tmp);
      answer(200, many);
      for (i = 0, line = listed; (line = strchr(line, '\n')); line++)
         i++;
      CHECK(run.success && i == GDRIVE_MAX_FOLDERS + 20, "%u files listed", i);
      /* a folder of each is known for as long as the sync lasts */
      for (i = 0; i < GDRIVE_MAX_FOLDERS + 20; i++)
      {
         char path[32], want[32];
         snprintf(path, sizeof(path), "d%03u/new.srm", i);
         snprintf(want, sizeof(want), "'D%u'+in+parents", i);
         gdrive_read(path, tmp, NULL, on_read, &run);
         CHECK(classify(&stub_pending) == REQ_SEARCH && strstr(stub_pending.url, want),
               "folder %u is not searched for, got %s", i, stub_pending.url);
         answer(200, "{\"files\":[]}");
      }
      free(many);
   }

   /* A folder inside itself is gone through, and that ends */
   list_start(&run, tmp);
   answer(200, "{\"files\":[" D("A", "a", "ROOT") "," D("A", "b", "A") ","
         F("1", "x", "A", M1) "]}");
   CHECK(run.calls == 1 && run.success && !strcmp(listed, "a/x\t" M1 "\t" M1 "\na/b/x\t" M1 "\t" M1 "\n"),
         "a folder in itself: got \"%s\"", listed);

   /* Nothing there is an empty list, and no file */
   list_start(&run, tmp);
   answer(200, "{\"files\":[]}");
   CHECK(run.calls == 1 && run.success && !listed_file && access(tmp, F_OK) != 0,
         "no files: an empty list");
   list_start(&run, tmp);
   answer(200, "{\"files\":[" F("m", "manifest.server", "ROOT", M1) "]}");
   CHECK(run.calls == 1 && run.success && !listed_file && access(tmp, F_OK) != 0,
         "none of the sync's: an empty list");

   /* One that cannot be whole is none */
   for (i = 0; i < sizeof(bad) / sizeof(bad[0]) + 5; i++)
   {
      unsigned n = sizeof(bad) / sizeof(bad[0]);
      list_start(&run, tmp);
      if (i < n)
         answer(200, bad[i]);
      else if (i == n)
         answer(403, "{}");
      else if (i == n + 1)
      {
         answer(200, page1);
         answer(500, "");
      }
      else if (i == n + 2)
      {
         answer(401, "{}");
         answer(400, "{\"error\":\"invalid_grant\"}");
      }
      else if (i == n + 3)
      {
         answer(401, "{}");
         answer(200, "{\"access_token\":\"token-2\"}");
         answer(401, "{}");
      }
      else
      {
         stub_fail_next_push = true;
         answer(200, page1);
      }
      CHECK(run.calls == 1 && !run.success && !stub_has_pending && !listed_file
            && access(tmp, F_OK) != 0,
            "bad list %u: %u reports, success %d", i, run.calls, run.success);
   }
   /* A server that never comes to an end */
   list_start(&run, tmp);
   for (i = 0; stub_has_pending && i < GDRIVE_LIST_PAGES + 5; i++)
      answer(200, "{\"files\":[],\"nextPageToken\":\"again\"}");
   CHECK(run.calls == 1 && !run.success && i == GDRIVE_LIST_PAGES,
         "given up after %u pages", i);
   /* A key too long to tell */
   {
      char name[1500], *deep = (char*)malloc(16384);
      memset(name, 'n', sizeof(name) - 1);
      name[sizeof(name) - 1] = '\0';
      snprintf(deep, 16384, "{\"files\":[" D("1", "%s", "ROOT") "," D("2", "%s", "1") ","
            F("3", "%s", "2", M1) "]}", name, name, name);
      list_start(&run, tmp);
      answer(200, deep);
      CHECK(run.calls == 1 && !run.success && access(tmp, F_OK) != 0,
            "a file that cannot be named: no list");
      free(deep);
   }
   /* Nowhere to write it */
   list_start(&run, "/nonexistent-dir/list");
   answer(200, ONE "}");
   CHECK(run.calls == 1 && !run.success, "no list file: a failure");

   /* A read that names the file Drive has is not sent it */
   {
      static const struct { const char *have, *body; bool same; } c[] = {
         { M1, "{\"files\":[{\"id\":\"FILE1\",\"md5Checksum\":\"" M1 "\"}]}", true  },
         { M2, "{\"files\":[{\"id\":\"FILE1\",\"md5Checksum\":\"" M1 "\"}]}", false },
         { "", "{\"files\":[{\"id\":\"FILE1\"}]}",                            false },
         { M1, "{\"files\":[{\"id\":\"FILE1\"}]}",                            false } };
      cloud_sync_version_t v;
      for (i = 0; i < 4; i++)
      {
         memset(&run, 0, sizeof(run));
         memset(&v, 0, sizeof(v));
         strlcpy(v.have, c[i].have, sizeof(v.have));
         gdrive_read("a.srm", tmp, &v, on_read, &run);
         CHECK(strstr(stub_pending.url, "&fields=files(id,md5Checksum)&") != NULL,
               "asked for the MD5, got %s", stub_pending.url);
         answer(200, c[i].body);
         if (c[i].same)
            CHECK(run.calls == 1 && run.success && v.same && !stub_has_pending,
                  "read %u: not sent", i);
         else
         {
            CHECK(!run.calls && !v.same && strstr(stub_pending.url, "alt=media"),
                  "read %u: sent", i);
            answer(500, "");
         }
      }
      memset(&run, 0, sizeof(run));
      gdrive_read("a.srm", tmp, NULL, on_read, &run);
      answer(200, c[0].body);
      CHECK(stub_has_pending && strstr(stub_pending.url, "alt=media"), "nor held to one not named");
      answer(500, "");
   }
   filestream_write_file(tmp, "SAVEDATA", 8);
#undef M1
#undef M2
#undef F
#undef D
#undef ONE
}

/* The same for the folder everything is in: a second one would hide all
 * that the first holds. */
static void test_root_search_without_a_list(void)
{
   static const struct { const char *body; bool create; } c[] = {
      { "{\"files\":[]}", true },
      { "{}", false },
      { "{\"files\":[{\"id\":\"FI", false }
   };
   unsigned i;

   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      http_transfer_data_t resp;
      stub_request_t       req;
      run_t                run;
      gdrive_begin_ctx_t  *ctx = (gdrive_begin_ctx_t*)calloc(1, sizeof(*ctx));

      memset(&run, 0, sizeof(run));
      stub_has_pending = false;
      ctx->cb          = on_done;
      ctx->user_data   = &run;
      gdrive_find_folder(ctx);
      req              = stub_pending;
      stub_has_pending = false;
      memset(&resp, 0, sizeof(resp));
      resp.status = 200;
      resp.data   = (char*)c[i].body;
      resp.len    = strlen(c[i].body);
      req.cb(NULL, &resp, req.user_data, NULL);
      if (c[i].create)
      {
         CHECK(stub_has_pending && !run.calls, "no folder yet: must create it");
         req              = stub_pending;
         stub_has_pending = false;
         req.cb(NULL, NULL, req.user_data, NULL);
      }
      CHECK(run.calls == 1 && !run.success && !stub_has_pending
            && !gdrive_st.folder_id[0],
            "root search, \"%s\": must fail and create nothing", c[i].body);
   }
   strlcpy(gdrive_st.folder_id, "ROOT", sizeof(gdrive_st.folder_id));
}

/* ---- concurrent folder resolution regression ---- */

typedef struct
{
   unsigned calls;
   bool     success;
   char     parent_id[256];
} resolve_result_t;

static void resolve_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   resolve_result_t *result = (resolve_result_t*)user_data;
   (void)path; (void)file;
   result->calls++;
   result->success = success;
}

static void parent_resolved(gdrive_cb_state_t *cb_st)
{
   resolve_result_t *result = (resolve_result_t*)cb_st->user_data;
   strlcpy(result->parent_id, cb_st->parent_id, sizeof(result->parent_id));
   gdrive_cb_state_finish(cb_st, true);
}

static gdrive_cb_state_t *new_resolve_state(resolve_result_t *result,
      const char *path)
{
   gdrive_cb_state_t *cb_st =
      (gdrive_cb_state_t*)calloc(1, sizeof(*cb_st));
   if (!cb_st)
      return NULL;
   strlcpy(cb_st->path, path, sizeof(cb_st->path));
   cb_st->cb        = resolve_done;
   cb_st->user_data = result;
   return cb_st;
}

static unsigned multi_count_kind(req_kind_t kind)
{
   unsigned i, count = 0;
   for (i = 0; i < stub_multi_count; i++)
      if (!stub_multi_requests[i].completed
            && classify(&stub_multi_requests[i]) == kind)
         count++;
   return count;
}

static int multi_find_kind(req_kind_t kind, unsigned occurrence)
{
   unsigned i, found = 0;
   for (i = 0; i < stub_multi_count; i++)
      if (!stub_multi_requests[i].completed
            && classify(&stub_multi_requests[i]) == kind)
      {
         if (found++ == occurrence)
            return (int)i;
      }
   return -1;
}

static void test_concurrent_folder_resolution(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created_a[]  = "{\"id\":\"F_CORE1_A\"}";
   resolve_result_t a, b;
   gdrive_cb_state_t *a_st, *b_st;
   int create_a;
   int folders_before = gdrive_st.folder_count;

   printf("[concurrent folder resolution]\n");
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   stub_multi_reset();
   stub_multi_mode = true;
   strlcpy(gdrive_st.access_token, "test-token",
         sizeof(gdrive_st.access_token));

   a_st = new_resolve_state(&a, "saves/core1/a.srm");
   b_st = new_resolve_state(&b, "saves/core1/b.srm");
   CHECK(a_st && b_st, "allocate both folder-resolution contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   CHECK(stub_multi_count == 1 && multi_count_kind(REQ_SEARCH) == 1
         && !a.calls && !b.calls,
         "both resolutions should wait for one search: another is refused");

   stub_multi_complete(0, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "the search should queue one create");

   create_a = multi_find_kind(REQ_CREATE, 0);
   if (create_a >= 0)
      stub_multi_complete((unsigned)create_a, 200, created_a);

   CHECK(a.calls == 1 && a.success,
         "first waiting operation completes successfully exactly once");
   CHECK(b.calls == 1 && b.success,
         "second waiting operation completes successfully exactly once");
   CHECK(a.parent_id[0] && !strcmp(a.parent_id, b.parent_id),
         "both operations must receive the same canonical folder ID");
   CHECK(gdrive_st.folder_count == folders_before + 1,
         "shared waiters should add only one completed-folder cache entry");

   stub_multi_mode = false;
}


#define STRESS_WAITER_COUNT 32

static void test_concurrent_folder_stress(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created[]    = "{\"id\":\"F_STRESS_SHARED\"}";
   resolve_result_t results[STRESS_WAITER_COUNT];
   gdrive_cb_state_t *states[STRESS_WAITER_COUNT];
   char paths[STRESS_WAITER_COUNT][64];
   unsigned i;
   int create_index;
   int folders_before = gdrive_st.folder_count;

   printf("[concurrent folder stress: %u waiters]\n",
         (unsigned)STRESS_WAITER_COUNT);
   memset(results, 0, sizeof(results));
   memset(states, 0, sizeof(states));
   stub_multi_reset();
   stub_multi_mode = true;
   strlcpy(gdrive_st.access_token, "stress-test-token",
         sizeof(gdrive_st.access_token));

   for (i = 0; i < STRESS_WAITER_COUNT; i++)
   {
      snprintf(paths[i], sizeof(paths[i]),
            "saves/stress_shared/file_%02u.srm", i);
      states[i] = new_resolve_state(&results[i], paths[i]);
      CHECK(states[i] != NULL,
            "allocate stress waiter %u", i);
      if (!states[i])
         break;
   }

   if (i != STRESS_WAITER_COUNT)
   {
      unsigned j;
      for (j = 0; j < i; j++)
         free(states[j]);
      stub_multi_mode = false;
      return;
   }

   /* All of them before the search is answered. */
   for (i = 0; i < STRESS_WAITER_COUNT; i++)
      gdrive_resolve_parent(states[i]->path, parent_resolved, states[i]);

   CHECK(stub_multi_count == 1,
         "%u simultaneous lookups should share one search, got %u",
         (unsigned)STRESS_WAITER_COUNT, stub_multi_count);
   stub_multi_complete(0, 200, no_folders);

   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "%u simultaneous misses for one key must queue exactly one create",
         (unsigned)STRESS_WAITER_COUNT);
   CHECK(multi_count_kind(REQ_SEARCH) == 0,
         "all stress searches should have completed");

   create_index = multi_find_kind(REQ_CREATE, 0);
   if (create_index >= 0)
   {
      CHECK(stub_multi_requests[create_index].body_len > 0,
            "the shared create request should include a request body");
      stub_multi_complete((unsigned)create_index, 200, created);
   }

   for (i = 0; i < STRESS_WAITER_COUNT; i++)
   {
      CHECK(results[i].calls == 1 && results[i].success,
            "stress waiter %u must complete successfully exactly once", i);
      CHECK(results[i].parent_id[0]
            && !strcmp(results[i].parent_id, "F_STRESS_SHARED"),
            "stress waiter %u must receive the shared folder ID", i);
   }

   CHECK(gdrive_st.folder_count == folders_before + 1,
         "32 waiters must add exactly one completed-folder cache entry");
   CHECK(multi_count_kind(REQ_CREATE) == 0,
         "no duplicate create request should remain pending");
   stub_multi_mode = false;
}

static void test_create_failure_and_retry(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created[] = "{\"id\":\"F_CORE4_RETRY\"}";
   resolve_result_t a, b, retry;
   gdrive_cb_state_t *a_st, *b_st, *retry_st;
   int create_index;

   printf("[create failure and retry]\n");
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   memset(&retry, 0, sizeof(retry));
   stub_multi_reset();
   stub_multi_mode = true;

   a_st = new_resolve_state(&a, "saves/core4/a.srm");
   b_st = new_resolve_state(&b, "saves/core4/b.srm");
   CHECK(a_st && b_st, "allocate failure-path contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   stub_multi_complete(0, 200, no_folders);
   create_index = multi_find_kind(REQ_CREATE, 0);
   CHECK(create_index >= 0, "one shared create should be pending before failure");
   if (create_index >= 0)
      stub_multi_complete((unsigned)create_index, 500, "{}");

   CHECK(a.calls == 1 && !a.success, "first waiter must fail exactly once");
   CHECK(b.calls == 1 && !b.success, "second waiter must fail exactly once");
   CHECK(gdrive_st.pending_folders == NULL,
         "failed create must remove its pending registry entry");

   retry_st = new_resolve_state(&retry, "saves/core4/c.srm");
   CHECK(retry_st != NULL, "allocate retry context");
   if (retry_st)
   {
      gdrive_resolve_parent(retry_st->path, parent_resolved, retry_st);
      CHECK(stub_multi_count == 3,
            "a later operation must start a fresh search after failure");
      stub_multi_complete(2, 200, no_folders);
      create_index = multi_find_kind(REQ_CREATE, 0);
      CHECK(create_index >= 0, "retry must be allowed to create the folder");
      if (create_index >= 0)
         stub_multi_complete((unsigned)create_index, 200, created);
      CHECK(retry.calls == 1 && retry.success
            && !strcmp(retry.parent_id, "F_CORE4_RETRY"),
            "retry must complete successfully with the new folder ID");
   }
   stub_multi_mode = false;
}

static void test_malformed_create_response(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   resolve_result_t result;
   gdrive_cb_state_t *state;
   int create_index;

   printf("[malformed create response]\n");
   memset(&result, 0, sizeof(result));
   stub_multi_reset();
   stub_multi_mode = true;
   state = new_resolve_state(&result, "saves/core2/a.srm");
   CHECK(state != NULL, "allocate malformed-response context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   stub_multi_complete(0, 200, no_folders);
   create_index = multi_find_kind(REQ_CREATE, 0);
   CHECK(create_index >= 0, "malformed-response test should queue create");
   if (create_index >= 0)
      stub_multi_complete((unsigned)create_index, 200, "{}");
   CHECK(result.calls == 1 && !result.success,
         "missing folder ID must fail the operation exactly once");
   CHECK(gdrive_st.pending_folders == NULL,
         "malformed response must clear pending registry state");
   stub_multi_mode = false;
}

static void test_immediate_create_push_failure(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   resolve_result_t result;
   gdrive_cb_state_t *state;

   printf("[immediate create push failure]\n");
   memset(&result, 0, sizeof(result));
   stub_multi_reset();
   stub_multi_mode = true;
   state = new_resolve_state(&result, "saves/core3/a.srm");
   CHECK(state != NULL, "allocate immediate-push-failure context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   stub_fail_next_push = true;
   stub_multi_complete(0, 200, no_folders);
   CHECK(result.calls == 1 && !result.success,
         "failed POST enqueue must fail the operation exactly once");
   CHECK(gdrive_st.pending_folders == NULL,
         "failed POST enqueue must remove pending registry state");
   CHECK(multi_count_kind(REQ_CREATE) == 0,
         "a rejected POST must not be recorded as an active request");
   stub_multi_mode = false;
}

static void test_search_after_cache_fill(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created[] = "{\"id\":\"F_CORE7\"}";
   resolve_result_t a, b;
   gdrive_cb_state_t *a_st, *b_st;

   printf("[search after cache fill]\n");
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   stub_multi_reset();
   stub_multi_mode = true;
   a_st = new_resolve_state(&a, "saves/core7/a.srm");
   b_st = new_resolve_state(&b, "saves/core7/b.srm");
   CHECK(a_st && b_st, "allocate cache-race contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   stub_multi_complete(0, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "first empty search should start one create");
   /* Comes while the create is under way */
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   CHECK(stub_multi_count == 2 && !b.calls,
         "late operation must not issue another create or search");
   stub_multi_complete(1, 200, created);
   CHECK(a.calls == 1 && a.success, "first operation should resolve from create");
   CHECK(b.calls == 1 && b.success && !strcmp(a.parent_id, b.parent_id),
         "late operation should resolve to the same folder");
   CHECK(stub_multi_count == 2, "with nothing more asked");
   stub_multi_mode = false;
}

static void test_existing_folder_resolution(void)
{
   static const char existing[] = "{\"files\":[{\"id\":\"F_EXISTING_CORE8\"}]}";
   resolve_result_t result;
   gdrive_cb_state_t *state;

   printf("[existing folder resolution]\n");
   memset(&result, 0, sizeof(result));
   stub_multi_reset();
   stub_multi_mode = true;
   state = new_resolve_state(&result, "saves/core8/a.srm");
   CHECK(state != NULL, "allocate existing-folder context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   stub_multi_complete(0, 200, existing);
   CHECK(result.calls == 1 && result.success,
         "an existing folder search result should resolve successfully");
   CHECK(!strcmp(result.parent_id, "F_EXISTING_CORE8"),
         "existing folder ID should be passed to the operation");
   CHECK(stub_multi_count == 1,
         "existing folder resolution must not issue a create request");
   stub_multi_mode = false;
}

/* The one search failing fails all that wait for it, once, whether it is
 * refused, answered with an error, or with no list; the next asks again. */
static void test_shared_search_fails(void)
{
   unsigned how;

   printf("[shared search fails]\n");
   for (how = 0; how < 3; how++)
   {
      resolve_result_t   r[3];
      gdrive_cb_state_t *st[3];
      unsigned           i;

      memset(r, 0, sizeof(r));
      stub_multi_reset();
      stub_multi_mode     = true;
      stub_fail_next_push = how == 2;
      for (i = 0; i < 2; i++)
      {
         st[i] = new_resolve_state(&r[i], i ? "saves/nope/b.srm" : "saves/nope/a.srm");
         if (st[i] && (how != 2 || !i))
            gdrive_resolve_parent(st[i]->path, parent_resolved, st[i]);
      }
      if (how == 2)
      {
         CHECK(r[0].calls == 1 && !r[0].success, "a search refused is a failure");
         free(st[1]);
      }
      else
      {
         CHECK(stub_multi_count == 1, "one search for both");
         stub_multi_complete(0, how ? 200 : 500, "{}");
         CHECK(r[0].calls == 1 && !r[0].success && r[1].calls == 1 && !r[1].success,
               "case %u: both must fail, once each", how);
      }
      CHECK(!gdrive_st.pending_folders && !multi_count_kind(REQ_CREATE),
            "case %u: nothing left pending, nor created", how);
      stub_multi_reset();
      if ((st[2] = new_resolve_state(&r[2], "saves/nope/c.srm")))
         gdrive_resolve_parent(st[2]->path, parent_resolved, st[2]);
      CHECK(stub_multi_count == 1, "case %u: asked again", how);
      stub_multi_complete(0, 200, "{\"files\":[{\"id\":\"F_NOPE\"}]}");
      CHECK(r[2].success && !strcmp(r[2].parent_id, "F_NOPE"), "and found");
      gdrive_st.folder_count--;   /* not remembered for the next case */
      stub_multi_mode = false;
   }
}

/* A file is replaced, or removed, only as its caller last saw it. Which
 * that is Drive tells by the MD5 a search, the file itself or the copy
 * kept of it is answered with, and a version is that. */
static void test_version_condition(const char *tmp)
{
#define M1 "0123456789abcdef0123456789abcdef"
#define M2 "ffffffffffffffffffffffffffffffff"
#define M0 "d41d8cd98f00b204e9800998ecf8427e"
#define FOUND(m) "{\"files\":[{\"id\":\"FILE1\",\"md5Checksum\":\"" m "\"}]}"
#define NONE "{\"files\":[]}"
#define META(n, t, m) "{\"name\":\"" n "\",\"trashed\":" t ",\"md5Checksum\":\"" m "\"}"
#define IDM(m) "{\"id\":\"FILE1\",\"md5Checksum\":\"" m "\"}"
   enum { UP, KEEP, DEL, ASIDE };  /* uploads over, and with a copy kept */
   enum { OK, FAIL, REFUSED };
   /* What is asked, by letter, and answered, status first: S the search,
    * M the file, C its copy, N a new file, P the upload, D a delete, R a
    * rename, T a new token. */
   static const struct { int op; const char *etag; int ret; const char *left;
      const char *asked; const char *said[8]; } c[] = {
      /* the one meant */
      { UP,   M1, OK, M2, "SMP",  { "200" FOUND(M1), "200" META("a.srm", "false", M1), "200" IDM(M2) } },
      { KEEP, M1, OK, M2, "SCP",  { "200" FOUND(M1), "200" IDM(M1), "200" IDM(M2) } },
      { DEL,  M1, OK, NULL, "SMD", { "200" FOUND(M1), "200" META("a.srm", "false", M1), "204" } },
      { ASIDE, M1, OK, NULL, "SMR", { "200" FOUND(M1), "200" META("a.srm", "false", M1), "200{}" } },
      /* a search that is behind: it is the one after all */
      { KEEP, M1, OK, M2, "SMCP", { "200" FOUND(M2), "200" META("a.srm", "false", M1), "200" IDM(M1), "200" IDM(M2) } },
      /* and is not */
      { UP,   M1, REFUSED, "", "SM", { "200" FOUND(M1), "200" META("a.srm", "false", M2) } },
      { KEEP, M1, REFUSED, "", "SC", { "200" FOUND(M1), "200" IDM(M2) } },
      { DEL,  M1, REFUSED, "", "SM", { "200" FOUND(M1), "200" META("a.srm", "false", M2) } },
      { ASIDE, M1, REFUSED, "", "SM", { "200" FOUND(M1), "200" META("a.srm", "false", M2) } },
      /* another's */
      { KEEP, M1, REFUSED, "", "SM", { "200" FOUND(M2), "200" META("a.srm", "false", M2) } },
      /* removed: not brought back, and as removed as asked */
      { UP,   M1, REFUSED, "", "S",  { "200" NONE } },
      { UP,   M1, REFUSED, "", "SM", { "200" FOUND(M1), "404{}" } },
      { UP,   M1, REFUSED, "", "SM", { "200" FOUND(M1), "200" META("a.srm", "true", M1) } },
      { UP,   M1, REFUSED, "", "SM", { "200" FOUND(M1), "200" META("a.srm-261225-000000", "false", M1) } },
      { DEL,  M1, OK, NULL, "S",  { "200" NONE } },
      { DEL,  M1, OK, NULL, "SM", { "200" FOUND(M1), "404{}" } },
      { ASIDE, M1, OK, NULL, "SM", { "200" FOUND(M1), "200" META("a.srm-261225-000000", "false", M1) } },
      /* there was none, and is none, or one with nothing in it yet */
      { UP,   "", OK, M2, "SN",   { "200" NONE, "200" IDM(M2) } },
      { UP,   "", OK, M2, "SMN",  { "200" FOUND(M1), "200" META("other", "false", M1), "200" IDM(M2) } },
      { UP,   "", OK, M2, "SMP",  { "200" FOUND(M0), "200" META("a.srm", "false", M0), "200" IDM(M2) } },
      { KEEP, "", OK, M2, "SMCP", { "200" FOUND(M0), "200{\"name\":\"a.srm\"}", "200" IDM(M0), "200" IDM(M2) } },
      { UP,   "", REFUSED, "", "SM", { "200" FOUND(M0), "200" META("a.srm", "false", M1) } },
      { KEEP, "", REFUSED, "", "SM", { "200" FOUND(M1), "200" META("a.srm", "false", M1) } },
      /* not known: whatever is there */
      { UP,   NULL, OK, M2, "SP",  { "200" FOUND(M1), "200" IDM(M2) } },
      { KEEP, NULL, OK, "", "SCP", { "200" FOUND(M1), "200" IDM(M1), "200{}" } },
      { DEL,  NULL, OK, NULL, "SD", { "200" FOUND(M1), "204" } },
      { DEL,  "",   OK, NULL, "SD", { "200" FOUND(M1), "204" } },
      /* no answer is no leave */
      { UP,   M1, FAIL, NULL, "SM", { "200" FOUND(M1), "500" } },
      { UP,   "", FAIL, NULL, "SN", { "200" NONE, "500" } },
      { DEL,  M1, FAIL, NULL, "SM", { "200" FOUND(M1), "200{}" } },
      { UP,   M1, FAIL, NULL, "SMTSM", { "200" FOUND(M1), "401{}", "200{\"access_token\":\"t\"}", "200" FOUND(M1), "401{}" } },
      { UP,   M1, OK, M2, "SMTSMP", { "200" FOUND(M1), "401{}", "200{\"access_token\":\"t\"}", "200" FOUND(M1), "200" META("a.srm", "false", M1), "200" IDM(M2) } },
      { DEL,  M1, OK, NULL, "SMTSMD", { "200" FOUND(M1), "401{}", "200{\"access_token\":\"t\"}", "200" FOUND(M1), "200" META("a.srm", "false", M1), "204" } }
   };
   unsigned i, told;

   CHECK((cloud_sync_google_drive.flags & CLOUD_SYNC_DRIVER_FLG_VERSIONS) != 0,
         "the driver says it keeps versions");
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
      /* without a place for a version, as with one not known */
      for (told = c[i].etag ? 1 : 0; told < 2; told++)
      {
         cloud_sync_version_t v;
         run_t                run;
         char                 asked[16];
         unsigned             n  = 0;
         bool                 up = c[i].op == UP || c[i].op == KEEP;
         RFILE               *rfile = up ? filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE) : NULL;

         memset(&run, 0, sizeof(run));
         memset(&v, 0, sizeof(v));
         v.known = c[i].etag != NULL;
         /* one not known is not gone by, whatever is left there */
         strlcpy(v.etag, c[i].etag ? c[i].etag : M2, sizeof(v.etag));
         config_get_ptr()->bools.cloud_sync_destructive = c[i].op == UP || c[i].op == DEL;
         stub_has_pending = false;
         if (up)
            gdrive_update("a.srm", rfile, told ? &v : NULL, on_done, &run);
         else
            gdrive_delete("a.srm", told ? &v : NULL, on_done, &run);
         while (stub_has_pending && n < 8 && c[i].said[n])
         {
            char body[512];
            const char *u  = stub_pending.url;
            const char *m  = stub_pending.method;
            asked[n] = strstr(u, "/token") ? 'T' : strstr(u, "?q=") ? 'S'
               : !strcmp(u, GDRIVE_API_BASE "/files/FILE1/copy?fields=id,md5Checksum") ? 'C'
               : !strcmp(u, GDRIVE_UPLOAD_BASE "/files/FILE1?uploadType=media&fields=id,md5Checksum") ? 'P'
               : !strcmp(u, GDRIVE_UPLOAD_BASE "/files?uploadType=multipart&fields=id,md5Checksum") ? 'N'
               : !strcmp(u, GDRIVE_API_BASE "/files/FILE1?fields=name,trashed,md5Checksum") ? 'M'
               : strcmp(u, GDRIVE_API_BASE "/files/FILE1") ? '?'
               : !strcmp(m, "DELETE") ? 'D' : !strcmp(m, "PATCH") ? 'R' : '?';
            strlcpy(body, c[i].said[n] + 3, sizeof(body));
            answer((c[i].said[n][0] - '0') * 100 + atoi(c[i].said[n] + 1), body);
            n++;
         }
         asked[n] = '\0';
         CHECK(!stub_has_pending && !strcmp(asked, c[i].asked),
               "case %u: asked %s, wanted %s", i, asked, c[i].asked);
         CHECK(run.calls == 1 && run.success == (c[i].ret == OK)
               && v.refused == (c[i].ret == REFUSED),
               "case %u: %u reports, success %d, refused %d", i, run.calls, run.success, v.refused);
         if (told && c[i].left)
            CHECK(!strcmp(v.etag, c[i].left) && v.known == (*c[i].left != 0),
                  "case %u: left %d \"%s\"", i, v.known, v.etag);
         if (told && up)
            CHECK(!strcmp(v.md5, c[i].ret == OK ? c[i].left : ""),
                  "case %u: stored with MD5 \"%s\"", i, v.md5);
         if (rfile)
            filestream_close(rfile);
      }
   config_get_ptr()->bools.cloud_sync_destructive = false;

#define TRASHED(s) gdrive_json_true(s, strlen(s), "trashed")
   CHECK(TRASHED("{\"name\":\"trashed\",\"trashed\":true}"), "in the trash");
   CHECK(   !TRASHED("{\"name\":\"trashed\",\"starred\":true,\"trashed\":false}")
         && !TRASHED("{\"trashed\":false,\"starred\":true}")
         && !TRASHED("{\"trashed\":{\"by\":true},\"name\":\"a\"}")
         && !TRASHED("{\"me\":{\"trashed\":true}}")
         && !TRASHED("{}") && !TRASHED(""), "not in the trash");
#undef TRASHED

   /* A read leaves what it read */
   {
      static const char *said[] = { NONE, FOUND(M1), "500" };
      for (i = 0; i < 3; i++)
      {
         cloud_sync_version_t v;
         run_t                run;
         memset(&run, 0, sizeof(run));
         memset(&v, 0, sizeof(v));
         strlcpy(v.have, M1, sizeof(v.have));
         stub_has_pending = false;
         gdrive_read("a.srm", tmp, &v, on_read, &run);
         answer(i == 2 ? 500 : 200, said[i]);
         CHECK(run.calls == 1 && v.known == (i < 2) && !strcmp(v.etag, i == 1 ? M1 : ""),
               "read %u: %d \"%s\"", i, v.known, v.etag);
      }
   }
#undef M1
#undef M2
#undef M0
#undef FOUND
#undef NONE
#undef META
#undef IDM
}

/* A new file is one request: what it is called and where, then what is in
 * it, whichever way the bytes are taken, and again when it is begun anew. It
 * is not one for net_http to send again: the first may have arrived. */
static void test_create_body(const char *tmp)
{
   static const size_t sizes[] = { 0, 1, 5000 };
   static const size_t runs[]  = { 1, 7, 300, 8192 };
   static char         data[5000], got[8192];
   char                want[512], bound[80];
   run_t               run;
   RFILE              *rfile;
   unsigned            i, r, again;

   for (i = 0; i < sizeof(data); i++)
      data[i] = (char)(i * 7);
   for (i = 0; i < 3; i++)
   {
      size_t head, len = sizes[i];
      const char *b;
      filestream_write_file(tmp, data, (int64_t)len);
      rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      filestream_seek(rfile, 0, SEEK_END);
      memset(&run, 0, sizeof(run));
      stub_has_pending = false;
      gdrive_update("it's \"1\".srm", rfile, NULL, on_done, &run);
      answer(200, "{\"files\":[]}");
      CHECK(classify(&stub_pending) == REQ_CREATE && !stub_pending.rewound,
            "one that is not replayed, got %s", stub_pending.url);
      gdrive_create_rewind(stub_pending.user_data);
      b = !strncmp(stub_pending.type, "multipart/related; boundary=", 28)
         ? stub_pending.type + 28 : "";
      CHECK(strlen(b) > 20 && strlen(b) <= 70 && !strpbrk(b, " \"()<>@,;:/[]?="),
            "its type names the boundary, got %s", stub_pending.type);
      strlcpy(bound, b, sizeof(bound));
      head = snprintf(want, sizeof(want),
            "--%s\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n"
            "{\"name\":\"it's \\\"1\\\".srm\",\"parents\":[\"%s\"]}\r\n--%s\r\n"
            "Content-Type: application/octet-stream\r\n\r\n",
            bound, gdrive_st.folder_id, bound);
      snprintf(want + head, sizeof(want) - head, "\r\n--%s--\r\n", bound);
      CHECK(stub_pending.body_len == strlen(want) + len, "%u bytes said, %u there",
            (unsigned)stub_pending.body_len, (unsigned)(strlen(want) + len));
      /* what went out first, with the file handed over at its end */
      r = len < sizeof(stub_pending.body) - 1 - head
         ? (unsigned)len : (unsigned)(sizeof(stub_pending.body) - 1 - head);
      CHECK(!memcmp(stub_pending.body, want, head)
            && !memcmp(stub_pending.body + head, data, r), "%u bytes, first time", (unsigned)len);
      /* No more of a file than was said, should it have grown */
      if (len == 1)
         filestream_write_file(tmp, data, 9);
      for (r = 0; r < 4; r++)
         for (again = 0; again < 2; again++)
         {
            void   *st  = stub_pending.user_data;
            size_t  n   = 0;
            int64_t did = 1;
            while (n < stub_pending.body_len && did > 0)
            {
               size_t left = stub_pending.body_len - n;
               did = gdrive_create_source(st, got + n, runs[r] < left ? runs[r] : left);
               n  += did > 0 ? (size_t)did : 0;
            }
            CHECK(n == stub_pending.body_len && !memcmp(got, want, head)
                  && !memcmp(got + head, data, len)
                  && !memcmp(got + head + len, want + head, n - head - len),
                  "%u bytes by %u: %u taken", (unsigned)len, (unsigned)runs[r], (unsigned)n);
            CHECK(gdrive_create_rewind(st), "and over again");
         }
      answer(200, "{\"id\":\"NEW\"}");
      CHECK(run.calls == 1 && run.success && !stub_has_pending, "that is all");
      /* A file cut short since is not made up for */
      if (len > 1)
      {
         gdrive_update("cut.srm", rfile, NULL, on_done, &run);
         answer(200, "{\"files\":[]}");
         filestream_write_file(tmp, data, 1);
         for (r = 0; r < 9 && gdrive_create_source(stub_pending.user_data,
                  got, sizeof(got)) > 0; r++);
         CHECK(r < 9, "the end of a file cut short is its end");
         answer(500, "");
      }
      filestream_close(rfile);
   }
   /* Not to be asked for: told, once, and nothing is kept */
   filestream_write_file(tmp, "SAVEDATA", 8);
   rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   memset(&run, 0, sizeof(run));
   gdrive_update("a.srm", rfile, NULL, on_done, &run);
   stub_fail_next_push = true;
   answer(200, "{\"files\":[]}");
   CHECK(run.calls == 1 && !run.success && !stub_has_pending, "a create refused is a failure");
   filestream_close(rfile);
}

/* A request that got no answer goes again, once, where that does no harm,
 * and what may have been created is looked for before it is again. */
static void test_lost(const char *tmp)
{
#define TOK  "200{\"access_token\":\"t\"}"
#define ONE  "200{\"files\":[{\"id\":\"F1\"}]}"
#define NONE "200{\"files\":[]}"
#define ID   "200{\"id\":\"NEW\"}"
#define L    "-1"     /* no answer */
#define N    "-0"     /* no connection */
#define Q    "-2"     /* nor anything else from the server for long */
   /* Of the requests: S a search, C the copy, P the content over a file,
    * M a name, N a new file, F a new folder, T a token, G a file's MD5. Of what is done: u
    * an upload, U one by a device that knows of no file there, d a delete,
    * b the begin, with + for non-destructive sync. */
   static const struct { const char *op; int ok; const char *asked; const char *said[12]; } c[] = {
      { "ua.srm",    1, "SPP",     { ONE, L, "200" } },
      { "ua.srm",    0, "SPP",     { ONE, L, L } },
      { "ua.srm",    0, "SP",      { ONE, N } },
      { "ua.srm",    0, "SP",      { ONE, "500" } },
      { "+ua.srm",   1, "SCCP",    { ONE, L, ID, "200" } },
      { "+ua.srm",   1, "SCCPP",   { ONE, L, ID, L, "200" } },
      { "+ua.srm",   0, "SCC",     { ONE, L, L } },
      { "ua.srm",    1, "SPTTP",   { ONE, "401", L, TOK, "200" } },
      { "ua.srm",    0, "SPTT",    { ONE, "401", L, L } },
      { "ua.srm",    0, "SPT",     { ONE, "401", N } },
      /* a new one: there or not */
      { "ua.srm",    1, "SNSN",    { NONE, L, NONE, ID } },
      { "ua.srm",    0, "SNSN",    { NONE, L, NONE, L } },
      { "ua.srm",    0, "SN",      { NONE, N } },
      { "ua.srm",    1, "SNSP",    { NONE, L, ONE, "200" } },
      { "Ua.srm",    2, "SNSG",    { NONE, L, ONE, "200{\"name\":\"a.srm\","
         "\"md5Checksum\":\"ffffffffffffffffffffffffffffffff\"}" } },
      { "Ua.srm",    1, "SNSN",    { NONE, L, NONE, ID } },
      { "+da.srm",   1, "SMM",     { ONE, L, "200" } },
      { "+da.srm",   0, "SMM",     { ONE, L, L } },
      { "+da.srm",   0, "SM",      { ONE, N } },
      /* a folder on the way */
      { "un/a.srm", 1, "SFSSN",   { NONE, L, ONE, NONE, ID } },
      { "un/a.srm", 0, "SFSF",    { NONE, L, NONE, L } },
      { "un/a.srm", 0, "SF",      { NONE, N } },
      { "un/a.srm", 1, "STTSSN",  { "401", L, TOK, ONE, NONE, ID } },
      /* and the first */
      { "b",         1, "TTS",     { L, TOK, ONE } },
      { "b",         0, "TT",      { L, L } },
      { "b",         0, "T",       { N } },
      { "b",         0, "T",       { Q } },
      { "b",         0, "TS",      { TOK, Q } },
      { "ua.srm",    0, "S",       { Q } },
      { "+ua.srm",   0, "SC",      { ONE, Q } },
      { "ua.srm",    0, "SP",      { ONE, Q } },
      { "ua.srm",    0, "SN",      { NONE, Q } },
      { "un/a.srm",  0, "S",       { Q } },
      { "+da.srm",   0, "SM",      { ONE, Q } },
      { "b",         1, "TTSFS", { L, TOK, NONE, L, ONE } },
      { "b",         0, "TSFSF",   { TOK, NONE, L, NONE, L } }
   };
   unsigned i, k, silent, heard;
   char     asked[32];
   run_t    run;

   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      cloud_sync_version_t v;
      const char *op    = c[i].op;
      RFILE      *rfile = NULL;

      gdrive_sync_end(on_done, &run);
      memset(&run, 0, sizeof(run));
      memset(&v, 0, sizeof(v));
      strlcpy(gdrive_st.access_token, "token-1", sizeof(gdrive_st.access_token));
      strlcpy(gdrive_st.folder_id, "ROOT", sizeof(gdrive_st.folder_id));
      stub_has_pending        = false;
      stub_pending.overlapped = false;
      stub_silences           = silent = heard = 0;
      stub_heards             = 0;
      config_get_ptr()->bools.cloud_sync_destructive = *op != '+';
      if (*op == '+')
         op++;
      if (*op == 'u' || *op == 'U')
      {
         rfile   = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE);
         v.known = *op == 'U';
         gdrive_update(op + 1, rfile, *op == 'U' ? &v : NULL, on_done, &run);
      }
      else if (*op == 'd')
         gdrive_delete(op + 1, NULL, on_done, &run);
      else
      {
         strlcpy(config_get_ptr()->arrays.google_drive_refresh_token, "R",
               sizeof(config_get_ptr()->arrays.google_drive_refresh_token));
         gdrive_sync_begin(on_done, &run);
      }
      for (k = 0; stub_has_pending && k < sizeof(asked) - 1; k++)
      {
         http_transfer_data_t resp;
         stub_request_t       req  = stub_pending;
         req_kind_t           kind = classify(&req);
         const char          *said = k < 12 ? c[i].said[k] : NULL;

         asked[k] = kind == REQ_SEARCH ? 'S' : kind == REQ_COPY ? 'C'
            : kind == REQ_PATCH ? 'P' : kind == REQ_TOKEN ? 'T'
            : kind == REQ_CREATE ? (strstr(req.url, "/upload/") ? 'N' : 'F')
            : !strcmp(req.method, "PATCH") ? 'M'
            : strstr(req.url, "?fields=name") ? 'G' : '?';
         CHECK(kind != REQ_CREATE || !req.rewound, "%u: %s is not for net_http to replay", i, req.url);
         stub_has_pending = false;
         memset(&resp, 0, sizeof(resp));
         resp.status = 500;
         if (said && *said == '-')
         {
            resp.status = -1;
            resp.lost   = said[1] == '1';
            resp.silent = said[1] == '2';
            silent     += resp.silent;
         }
         else if (said)
         {
            resp.status = atoi(said);
            /* a token to begin with is an answer too */
            heard      += resp.status == 500
               || (*op == 'b' && kind == REQ_TOKEN && resp.status == 200);
            resp.data   = (char*)said + 3;
            resp.len    = strlen(resp.data);
         }
         req.cb(NULL, &resp, req.user_data, NULL);
      }
      asked[k] = '\0';
      CHECK(!strcmp(asked, c[i].asked), "%u: %s asked, not %s", i, asked, c[i].asked);
      CHECK(run.calls == 1 && run.success == (c[i].ok == 1)
            && v.refused == (c[i].ok == 2) && !stub_pending.overlapped,
            "%u: told %u times, %d, refused %d", i, run.calls, run.success, v.refused);
      CHECK(stub_heards == heard, "%u: failed by the server %u times, told %u", i, heard, stub_heards);
      CHECK(stub_silences == silent, "%u: silent %u times, told %u", i, silent, stub_silences);
      if (rfile)
         filestream_close(rfile);
   }
   gdrive_sync_end(on_done, &run);
   strlcpy(gdrive_st.folder_id, "ROOT", sizeof(gdrive_st.folder_id));
   gdrive_folder_cache_add("saves", 5, "F_SAVES");
#undef TOK
#undef ONE
#undef NONE
#undef ID
#undef L
#undef N
#undef Q
}

/* Answers with @headers, lines each with its NUL */
static void answer_with(int status, const char *headers, const char *body)
{
   http_transfer_data_t resp;
   stub_request_t       req = stub_pending;
   CHECK(stub_has_pending, "a request must be pending");
   if (!stub_has_pending)
      return;
   stub_has_pending = false;
   memset(&resp, 0, sizeof(resp));
   resp.status  = status;
   resp.headers = (char*)headers;
   resp.data    = (char*)body;
   resp.len     = body ? strlen(body) : 0;
   req.cb(NULL, &resp, req.user_data, NULL);
}

/* A file too large for one request goes by a session: begun, then sent,
 * and gone on with from what has arrived when that breaks off. */
static void test_session(const char *tmp)
{
#define BIG (GDRIVE_REQUEST_MAX + 1)
#define SESSION "https://up.example/s?upload_id=1"
#define M2 "ffffffffffffffffffffffffffffffff"
#define TOK "200{\"access_token\":\"t\"}"
   /* What is asked: B a session for a new file, O one over a file, U the
    * bytes from the number that comes with it, A how much has arrived, T a
    * token, S a search. Answered with a status, then "~N", N bytes having
    * arrived, or a body. */
   static const struct { bool create; bool ok; const char *asked; const char *said[24]; } c[] = {
      { true,  true,  "SBU0",       { "200{\"files\":[]}", "200", "200{\"md5Checksum\":\"" M2 "\"}" } },
      { false, true,  "SOU0",       { "200", "200", "201{\"md5Checksum\":\"" M2 "\"}" } },
      /* broken off: gone on with, or whole after all */
      { true,  true,  "SBU0AU1000", { "200{\"files\":[]}", "200", "503", "308~1000", "200{\"md5Checksum\":\"" M2 "\"}" } },
      { true,  true,  "SBU0AU0",    { "200{\"files\":[]}", "200", "-01", "308", "200{\"md5Checksum\":\"" M2 "\"}" } },
      { false, true,  "SOU0A",      { "200", "200", "000", "200{\"md5Checksum\":\"" M2 "\"}" } },
      { true,  true,  "SBU0U70000", { "200{\"files\":[]}", "200", "308~70000", "200{\"md5Checksum\":\"" M2 "\"}" } },
      { true,  true,  "SBU0AAU5",   { "200{\"files\":[]}", "200", "500", "500", "308~5", "200{\"md5Checksum\":\"" M2 "\"}" } },
      /* the token */
      { true,  true,  "SBTBU0TAU9TAU12", { "200{\"files\":[]}", "401", TOK, "200", "401", TOK, "308~9",
         "401", TOK, "308~12", "200{\"md5Checksum\":\"" M2 "\"}" } },
      { true,  false, "SBTB",       { "200{\"files\":[]}", "401", TOK, "401" } },
      { true,  false, "SBU0TAU0",   { "200{\"files\":[]}", "200", "401", TOK, "308", "401" } },
      { true,  false, "SBU0T",      { "200{\"files\":[]}", "200", "401", "400" } },
      /* the session is no more: another, from the start */
      { true,  true,  "SBU0AU7BU0", { "200{\"files\":[]}", "200", "500", "308~7", "404", "200", "200{\"md5Checksum\":\"" M2 "\"}" } },
      { false, true,  "SOU0OU0",    { "200", "200", "410", "200", "200{\"md5Checksum\":\"" M2 "\"}" } },
      /* refused */
      { true,  false, "SB",         { "200{\"files\":[]}", "500" } },
      { true,  false, "SBU0",       { "200{\"files\":[]}", "200", "403" } },
      { true,  false, "SBU0A",      { "200{\"files\":[]}", "200", "500", "400" } },
      /* more than there is */
      { true,  false, "SBU0A",      { "200{\"files\":[]}", "200", "500", "308~5000001" } },
      /* no end to it: given up, whatever it is that goes round */
      { true,  false, "SBU0AAAA",   { "200{\"files\":[]}", "200", "500", "500", "500", "500", "500" } },
      { true,  false, "SBU0U0U0U0U0", { "200{\"files\":[]}", "200", "308", "308", "308", "308", "308" } },
      { true,  false, "SBU0AU3U3U3U3U3", { "200{\"files\":[]}", "200", "500", "308~3", "308~3", "308~3", "308~3", "308~3", "308~3" } },
      { true,  false, "SBU0U4BU0U4BU0U4", { "200{\"files\":[]}", "200", "308~4", "404",
         "200", "308~4", "404", "200", "308~4", "404" } }
   };
   static char data[BIG];
   unsigned    i, k;
   RFILE      *rfile;

   for (i = 0; i < BIG; i++)
      data[i] = (char)((i * 31) >> 3);
   filestream_write_file(tmp, data, BIG);
   config_get_ptr()->bools.cloud_sync_destructive = true;
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      cloud_sync_version_t v;
      run_t                run;
      char                 asked[128];
      size_t               pos = 0;

      rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      memset(&run, 0, sizeof(run));
      memset(&v, 0, sizeof(v));
      stub_has_pending = false;
      gdrive_update("big.srm", rfile, &v, on_done, &run);
      asked[0] = '\0';
      for (k = 0; stub_has_pending && k < 24 && c[i].said[k] && pos < 100; k++)
      {
         const char *u     = stub_pending.url;
         const char *h     = stub_pending.headers;
         const char *said  = c[i].said[k];
         int         st    = (said[0] == '-') ? -1 : atoi(said);
         char        what  = '?';
         long long   from  = 0, to = 0, of = 0;
         const char *range = strstr(h, "\r\nContent-Range: bytes ");
         char        hdr[80];

         memset(hdr, 0, sizeof(hdr));
         if (strstr(u, "/token"))
            what = 'T';
         else if (strstr(u, "?q="))
            what = 'S';
         else if (   (   !strcmp(u, GDRIVE_UPLOAD_BASE "/files?uploadType=resumable&fields=id,md5Checksum")
                      && !strcmp(stub_pending.method, "POST")
                      && !strcmp(stub_pending.body, "{\"name\":\"big.srm\",\"parents\":[\"ROOT\"]}"))
                  || (   !strcmp(u, GDRIVE_UPLOAD_BASE "/files/FILE1?uploadType=resumable&fields=id,md5Checksum")
                      && !strcmp(stub_pending.method, "PATCH")
                      && !strcmp(stub_pending.body, "{}")))
         {
            if (   strstr(h, "\r\nX-Upload-Content-Length: 5000001\r\n")
                && strstr(h, "\r\nX-Upload-Content-Type: application/octet-stream\r\n")
                && !strcmp(stub_pending.type, "application/json; charset=UTF-8"))
               what = c[i].create ? 'B' : 'O';
            if (st == 200)
               memcpy(hdr, "Location: " SESSION, sizeof("Location: " SESSION));
         }
         else if (strcmp(u, SESSION) || strcmp(stub_pending.method, "PUT")
               || !strstr(h, "Authorization: Bearer "));
         else if (range && !strcmp(range, "\r\nContent-Range: bytes */5000001\r\n"))
            what = stub_pending.body_len ? '?' : 'A';
         else if (!range || sscanf(range, "\r\nContent-Range: bytes %lld-%lld/%lld", &from, &to, &of) == 3)
         {
            static char got[4096];
            size_t      n    = sizeof(stub_pending.body) - 1; /* taken when it was asked */
            int64_t     did;
            bool        same = true;
            if (stub_pending.body_len == (size_t)(BIG - from)
                  && (!range || (to == BIG - 1 && of == BIG && from)))
               what = 'U';
            /* the bytes themselves, up to the end of the file */
            CHECK(!memcmp(stub_pending.body, data + from, n), "case %u: from %lld", i, from);
            while ((did = gdrive_session_source(stub_pending.user_data, got, sizeof(got))) > 0)
            {
               same = same && n + did <= (size_t)(BIG - from) && !memcmp(got, data + from + n, (size_t)did);
               n   += (size_t)did;
            }
            CHECK(same && n == (size_t)(BIG - from), "case %u: %u bytes from %lld", i, (unsigned)n, from);
         }
         asked[pos++] = what;
         asked[pos]   = '\0';
         if (what == 'U')
            CHECK(!stub_pending.rewound, "case %u: not to be replayed: some may have arrived", i);
         if (what == 'U')
            pos += snprintf(asked + pos, sizeof(asked) - pos, "%lld", from);
         if (said[3] == '~')
            snprintf(hdr, sizeof(hdr) - 1, "Range: bytes=0-%lld", atoll(said + 4) - 1);
         answer_with(st, hdr, what == 'S' && !c[i].create
               ? "{\"files\":[{\"id\":\"FILE1\"}]}" : said[3] == '~' ? "" : said + 3);
      }
      CHECK(!stub_has_pending && !strcmp(asked, c[i].asked),
            "case %u: asked %s, wanted %s", i, asked, c[i].asked);
      CHECK(run.calls == 1 && run.success == c[i].ok, "case %u: %u reports, %d", i, run.calls, run.success);
      if (c[i].ok)
         CHECK(v.known && !strcmp(v.etag, M2), "case %u: left %d %s", i, v.known, v.etag);
      filestream_close(rfile);
   }

   /* Another name's by now: a new file, not that one's content */
   {
      cloud_sync_version_t v;
      run_t                run;
      rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      memset(&run, 0, sizeof(run));
      memset(&v, 0, sizeof(v));
      v.known = true;
      gdrive_update("big.srm", rfile, &v, on_done, &run);
      answer(200, "{\"files\":[{\"id\":\"FILE1\"}]}");
      answer(200, "{\"name\":\"big.srm-261225-000000\"}");
      CHECK(!strcmp(stub_pending.method, "POST") && !strstr(stub_pending.url, "FILE1"),
            "a new file, got %s", stub_pending.url);
      answer(500, "");
      filestream_close(rfile);
   }

   /* No place to send it to, no answer at all, or nothing to ask with */
   for (i = 0; i < 5; i++)
   {
      run_t run;
      rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      memset(&run, 0, sizeof(run));
      gdrive_update("big.srm", rfile, NULL, on_done, &run);
      stub_fail_next_push = i == 1;
      answer(200, "{\"files\":[]}");
      if (i != 1)
      {
         stub_fail_next_push = i == 2;
         answer_with(200, i ? "Location: " SESSION "\0" : "X: y\0", "");
      }
      if (i > 2)
      {
         stub_request_t req = stub_pending;
         stub_fail_next_push = i == 3;
         stub_has_pending    = false;
         if (i == 3)
         {
            stub_has_pending = true;
            answer(500, "");
         }
         else
            req.cb(NULL, NULL, req.user_data, "Task cancelled.");
      }
      CHECK(run.calls == 1 && !run.success && !stub_has_pending, "failure %u: %u reports", i, run.calls);
      filestream_close(rfile);
   }

   /* Cut off for good, the next sync goes on with it */
   {
#define NOTED "https://www.googleapis.com/upload/drive/v3/files?upload_id=2"
#define MINE  "0123456789abcdef0123456789abcdef"
      char  dir[96];
      char *note;
      snprintf(dir, sizeof(dir), "%s_notes", tmp);
      path_mkdir(dir);
      strlcpy(gdrive_st.notes, dir, sizeof(gdrive_st.notes));
      note = cloud_sync_note_path(dir, GDRIVE_NOTE_PREFIX, "", "big.srm");
      for (i = 0; i < 5; i++)
      {
         cloud_sync_version_t v;
         run_t                run;
         unsigned             n;
         /* 4 over a file, 3 is another file by now */
         const char *found = i == 4 ? "{\"files\":[{\"id\":\"FILE1\"}]}" : "{\"files\":[]}";
         for (n = 0; n < 2; n++)
         {
            rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
            memset(&run, 0, sizeof(run));
            memset(&v, 0, sizeof(v));
            strlcpy(v.have, n && i == 3 ? M2 : MINE, sizeof(v.have));
            gdrive_update("big.srm", rfile, &v, on_done, &run);
            answer(200, found);
            if (!n)
            {
               answer_with(200, "Location: " NOTED "\0", "");
               CHECK(path_is_valid(note), "noted %u: while it is under way", i);
               while (stub_has_pending)
                  answer(-1, "");
               CHECK(run.calls == 1 && !run.success && path_is_valid(note),
                     "noted %u: and after it was cut off", i);
               filestream_close(rfile);
               continue;
            }
            if (i == 3)
            {
               CHECK(strstr(stub_pending.url, "uploadType=resumable"), "noted 3: another file, another session");
               answer(403, "");
               filestream_close(rfile);
               continue;
            }
            CHECK(!strcmp(stub_pending.url, NOTED) && !stub_pending.body_len
                  && strstr(stub_pending.headers, "\r\nContent-Range: bytes */"),
                  "noted %u: asks how much is there, got %s", i, stub_pending.url);
            if (i == 1)
            {
               /* it is no more */
               answer(404, "");
               CHECK(strstr(stub_pending.url, "uploadType=resumable"), "noted 1: another session");
               answer_with(200, "Location: " NOTED "\0", "");
               CHECK(stub_pending.body_len == BIG, "noted 1: from its start");
            }
            else
            {
               answer_with(308, "Range: bytes=0-999999\0", "");
               CHECK(stub_pending.body_len == BIG - 1000000, "noted %u: the rest, %u bytes",
                     i, (unsigned)stub_pending.body_len);
            }
            if (i == 2)
            {
               /* put together of two files */
               answer(200, "{\"id\":\"FILE2\",\"md5Checksum\":\"" M2 "\"}");
               CHECK(!run.calls && !strcmp(stub_pending.method, "PATCH")
                     && strstr(stub_pending.url, "/files/FILE2?uploadType=resumable"),
                     "noted 2: all of it again over that, got %s", stub_pending.url);
               answer_with(200, "Location: " NOTED "\0", "");
               CHECK(stub_pending.body_len == BIG, "noted 2: from its start");
            }
            answer(200, "{\"id\":\"FILE1\",\"md5Checksum\":\"" MINE "\"}");
            CHECK(run.calls == 1 && run.success && !strcmp(v.md5, MINE), "noted %u: it is there", i);
            CHECK(!path_is_valid(note), "noted %u: and no note", i);
            filestream_close(rfile);
         }
      }
      filestream_delete(note);
      free(note);
      gdrive_st.notes[0] = '\0';
      retro_vfs_rmdir_impl(dir);
#undef NOTED
#undef MINE
   }

   /* The largest that one request is for */
   {
      run_t run;
      filestream_write_file(tmp, data, GDRIVE_REQUEST_MAX);
      for (i = 0; i < 2; i++)
      {
         rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
         memset(&run, 0, sizeof(run));
         gdrive_update("big.srm", rfile, NULL, on_done, &run);
         answer(200, i ? "{\"files\":[{\"id\":\"FILE1\"}]}" : "{\"files\":[]}");
         CHECK(classify(&stub_pending) == (i ? REQ_PATCH : REQ_CREATE), "in one, got %s", stub_pending.url);
         answer(200, "{}");
         CHECK(run.success, "and done");
         filestream_close(rfile);
      }
   }
   config_get_ptr()->bools.cloud_sync_destructive = false;
   filestream_write_file(tmp, "SAVEDATA", 8);
#undef BIG
#undef SESSION
#undef M2
#undef TOK
}

/* The token running out during the look for a folder, or the create of one
 * or of a file, is no failure: a new one is asked for, once. */
static void test_folder_token_refresh(const char *tmp)
{
   static const char none[]    = "{\"files\":[]}";
   static const char token[]   = "{\"access_token\":\"token-new\",\"expires_in\":3599}";
   static const char created[] = "{\"id\":\"F_TOK\"}";
   unsigned how;

   printf("[folder token refresh]\n");
   /* 0: the search, 1: the create, 2: again after it, 3: no new token,
    * 4: it cannot be asked for */
   for (how = 0; how < 5; how++)
   {
      resolve_result_t   r[2];
      gdrive_cb_state_t *st;
      unsigned           i, n = 0;
      bool               fine = how < 2;

      memset(r, 0, sizeof(r));
      stub_multi_reset();
      stub_multi_mode = true;
      strlcpy(gdrive_st.access_token, "token-old", sizeof(gdrive_st.access_token));
      for (i = 0; i < 2; i++)
         if ((st = new_resolve_state(&r[i], i ? "saves/tok/b.srm" : "saves/tok/a.srm")))
            gdrive_resolve_parent(st->path, parent_resolved, st);
      if (how == 1)
         stub_multi_complete(n++, 200, none);
      stub_fail_next_push = how == 4;
      stub_multi_complete(n++, 401, "{}");
      if (how != 4)
      {
         CHECK(!r[0].calls && !r[1].calls && multi_find_kind(REQ_TOKEN, 0) == (int)n,
               "case %u: a new token is asked for", how);
         stub_multi_complete(n++, how == 3 ? 400 : 200, token);
      }
      if (how < 3)
      {
         CHECK(multi_find_kind(REQ_SEARCH, 0) == (int)n
               && strstr(stub_multi_requests[n].headers, "token-new"),
               "case %u: searched for again, with it", how);
         stub_multi_complete(n++, how == 2 ? 401 : 200, how == 2 ? "{}" : none);
      }
      if (fine)
      {
         CHECK(multi_find_kind(REQ_CREATE, 0) == (int)n, "case %u: and created", how);
         stub_multi_complete(n++, 200, created);
         gdrive_st.folder_count--;
      }
      for (i = 0; i < 2; i++)
         CHECK(r[i].calls == 1 && r[i].success == fine, "case %u: %u is told %u times, %d",
               how, i, r[i].calls, r[i].success);
      CHECK(stub_multi_count == n && !gdrive_st.pending_folders,
            "case %u: and that is all, %u asked", how, stub_multi_count);
      stub_multi_mode = false;
   }

   /* A file's */
   for (how = 0; how < 2; how++)
   {
      run_t  run;
      RFILE *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      memset(&run, 0, sizeof(run));
      stub_has_pending = false;
      gdrive_update("tok.srm", rfile, NULL, on_done, &run);
      answer(200, none);
      CHECK(classify(&stub_pending) == REQ_CREATE, "a file to create");
      answer(401, "{}");
      CHECK(!run.calls && classify(&stub_pending) == REQ_TOKEN, "a new token is asked for");
      answer(200, token);
      answer(200, none);
      CHECK(classify(&stub_pending) == REQ_CREATE, "and it is created again");
      answer(how ? 401 : 200, how ? "{}" : created);
      CHECK(run.calls == 1 && run.success == !how && !stub_has_pending,
            "file, case %u: %u reports, %d", how, run.calls, run.success);
      filestream_close(rfile);
   }
}

static void test_distinct_pending_keys(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char left_created[] = "{\"id\":\"F_CORE9\"}";
   static const char right_created[] = "{\"id\":\"F_CORE10\"}";
   resolve_result_t left, right;
   gdrive_cb_state_t *left_st, *right_st;

   printf("[distinct pending keys]\n");
   memset(&left, 0, sizeof(left));
   memset(&right, 0, sizeof(right));
   stub_multi_reset();
   stub_multi_mode = true;
   left_st = new_resolve_state(&left, "saves/core9/a.srm");
   right_st = new_resolve_state(&right, "saves/core10/b.srm");
   CHECK(left_st && right_st, "allocate distinct-key contexts");
   if (!left_st || !right_st)
   {
      free(left_st);
      free(right_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(left_st->path, parent_resolved, left_st);
   gdrive_resolve_parent(right_st->path, parent_resolved, right_st);
   stub_multi_complete(0, 200, no_folders);
   stub_multi_complete(1, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 2,
         "different child names must keep independent create requests");
   stub_multi_complete(2, 200, left_created);
   stub_multi_complete(3, 200, right_created);
   CHECK(left.calls == 1 && left.success
         && right.calls == 1 && right.success,
         "both distinct-key operations should complete successfully");
   CHECK(strcmp(left.parent_id, right.parent_id) != 0,
         "different child folders should retain their separate IDs");
   stub_multi_mode = false;
}

static void test_nested_folder_waiters(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char core_created[] = "{\"id\":\"F_CORE11\"}";
   static const char roms_created[] = "{\"id\":\"F_ROMS11\"}";
   resolve_result_t a, b;
   gdrive_cb_state_t *a_st, *b_st;
   int folders_before = gdrive_st.folder_count;

   printf("[nested folder waiters]\n");
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   stub_multi_reset();
   stub_multi_mode = true;
   a_st = new_resolve_state(&a, "saves/core11/roms/a.srm");
   b_st = new_resolve_state(&b, "saves/core11/roms/b.srm");
   CHECK(a_st && b_st, "allocate nested-path contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   stub_multi_complete(0, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "both walks should share the first nested folder create");
   stub_multi_complete(1, 200, core_created);
   CHECK(stub_multi_count == 3 && multi_count_kind(REQ_SEARCH) == 1,
         "both should go on to one search for the next level");
   stub_multi_complete(2, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "the second nested folder should also have one shared create");
   stub_multi_complete(3, 200, roms_created);
   CHECK(a.calls == 1 && a.success && b.calls == 1 && b.success,
         "both nested operations should complete once");
   CHECK(!strcmp(a.parent_id, "F_ROMS11")
         && !strcmp(a.parent_id, b.parent_id),
         "both nested walks should resolve to the shared nested parent ID");
   CHECK(gdrive_st.folder_count == folders_before + 2,
         "nested shared waiters should cache each folder path only once");
   stub_multi_mode = false;
}


static void test_overlong_folder_segment(void)
{
   resolve_result_t result;
   gdrive_cb_state_t *state;
   char path[320];

   printf("[overlong folder segment]\n");
   memset(&result, 0, sizeof(result));
   memset(path, 'x', 256);
   memcpy(path + 256, "/file.srm", sizeof("/file.srm"));
   stub_multi_reset();
   stub_multi_mode = true;
   state = new_resolve_state(&result, path);
   CHECK(state != NULL, "allocate overlong-segment context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   CHECK(result.calls == 1 && !result.success,
         "overlong folder segment should fail cleanly");
   CHECK(stub_multi_count == 0,
         "overlong folder segment must not issue a truncated search/create");
   stub_multi_mode = false;
}

static void test_folder_name_json_escaping(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char expected[] =
      "{\"name\":\"core\\u000912\","
      "\"mimeType\":\"application/vnd.google-apps.folder\","
      "\"parents\":[\"F_SAVES\"]}";
   resolve_result_t result;
   gdrive_cb_state_t *state;

   printf("[folder name JSON escaping]\n");
   memset(&result, 0, sizeof(result));
   stub_multi_reset();
   stub_multi_mode = true;
   state = new_resolve_state(&result, "saves/core\t12/a.srm");
   CHECK(state != NULL, "allocate JSON-escaping context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   stub_multi_complete(0, 200, no_folders);
   CHECK(stub_multi_count == 2 && classify(&stub_multi_requests[1]) == REQ_CREATE,
         "missing folder should queue one create request");
   if (stub_multi_count > 1)
      CHECK(!strcmp(stub_multi_requests[1].body, expected),
            "folder create JSON must escape control characters, got %s",
            stub_multi_requests[1].body);
   stub_multi_complete(1, 200, "{\"id\":\"F_CORE_TAB\"}");
   CHECK(result.calls == 1 && result.success,
         "control-character folder name should resolve after create");
   stub_multi_mode = false;
}

static void test_full_cache_keeps_new_folder(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created[]    = "{\"id\":\"F_FULL\"}";
   resolve_result_t a, b;
   gdrive_cb_state_t *a_st, *b_st;
   char path[32];
   unsigned i;

   printf("[full cache keeps a new folder]\n");
   for (i = 0; gdrive_st.folder_count < GDRIVE_MAX_FOLDERS; i++)
   {
      snprintf(path, sizeof(path), "filler/%u", i);
      gdrive_folder_cache_add(path, strlen(path), "F_FILLER");
   }

   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   stub_multi_reset();
   stub_multi_mode = true;
   a_st = new_resolve_state(&a, "full/a.srm");
   b_st = new_resolve_state(&b, "full/b.srm");
   CHECK(a_st && b_st, "allocate full-cache contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   stub_multi_complete(0, 200, no_folders);
   stub_multi_complete(1, 200, created);
   CHECK(stub_multi_count == 2, "one search and one create");
   CHECK(a.calls == 1 && a.success && b.calls == 1 && b.success
         && !strcmp(a.parent_id, "F_FULL") && !strcmp(b.parent_id, "F_FULL"),
         "both operations must resolve to the one created folder");
   CHECK(gdrive_st.folder_count == GDRIVE_MAX_FOLDERS,
         "a full cache must stay at its capacity");
   memset(&a, 0, sizeof(a));
   if ((a_st = new_resolve_state(&a, "full/c.srm")))
      gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   CHECK(stub_multi_count == 2 && a.calls == 1 && !strcmp(a.parent_id, "F_FULL"),
         "a folder just created must be remembered");
   stub_multi_mode = false;
}

static void test_folder_search_url_encoding(void)
{
   static const char expected[] =
      GDRIVE_API_BASE "/files?"
      "q=name='it%5C%27s%20a%5C%5Cb%C3%A9_1.x'+and+'F_SAVES'+in+parents"
      "+and+mimeType='application/vnd.google-apps.folder'"
      "+and+trashed=false"
      "&fields=files(id)&pageSize=1";
   resolve_result_t result;
   gdrive_cb_state_t *state;

   printf("[folder search URL encoding]\n");
   memset(&result, 0, sizeof(result));
   stub_multi_reset();
   stub_multi_mode = true;
   strlcpy(gdrive_st.access_token, "test-token",
         sizeof(gdrive_st.access_token));
   state = new_resolve_state(&result, "saves/it's a\\b\xC3\xA9_1.x/a.srm");
   CHECK(state != NULL, "allocate URL-encoding context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   CHECK(stub_multi_count == 1,
         "an uncached folder should queue one search");
   if (stub_multi_count > 0)
   {
      CHECK(!strcmp(stub_multi_requests[0].url, expected),
            "folder search URL must escape and encode the name, got %s",
            stub_multi_requests[0].url);
      CHECK(!strcmp(stub_multi_requests[0].headers,
               "Authorization: Bearer test-token\r\n"),
            "folder search must carry the bearer token alone");
      stub_multi_complete(0, 200, "{\"files\":[{\"id\":\"F_QUOTED\"}]}");
   }
   CHECK(result.calls == 1 && result.success
         && !strcmp(result.parent_id, "F_QUOTED"),
         "quoted folder name should resolve to the found folder");
   stub_multi_mode = false;
}

static void test_cached_prefix_resolution(void)
{
   resolve_result_t whole, deeper;
   gdrive_cb_state_t *whole_st, *deeper_st;

   printf("[cached prefix resolution]\n");
   memset(&whole, 0, sizeof(whole));
   memset(&deeper, 0, sizeof(deeper));
   stub_multi_reset();
   stub_multi_mode = true;
   whole_st  = new_resolve_state(&whole, "saves/core11/roms/c.srm");
   deeper_st = new_resolve_state(&deeper, "saves/core11/roms/sub/d.srm");
   CHECK(whole_st && deeper_st, "allocate cached-prefix contexts");
   if (!whole_st || !deeper_st)
   {
      free(whole_st);
      free(deeper_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(whole_st->path, parent_resolved, whole_st);
   CHECK(whole.calls == 1 && whole.success
         && !strcmp(whole.parent_id, "F_ROMS11") && stub_multi_count == 0,
         "a cached directory should resolve without a request");

   gdrive_resolve_parent(deeper_st->path, parent_resolved, deeper_st);
   CHECK(stub_multi_count == 1,
         "a cached prefix should leave one search for the last level");
   if (stub_multi_count > 0)
   {
      CHECK(strstr(stub_multi_requests[0].url,
               "q=name='sub'+and+'F_ROMS11'+in+parents") != NULL,
            "the search should start below the longest cached prefix, got %s",
            stub_multi_requests[0].url);
      stub_multi_complete(0, 200, "{\"files\":[{\"id\":\"F_SUB11\"}]}");
   }
   CHECK(deeper.calls == 1 && deeper.success
         && !strcmp(deeper.parent_id, "F_SUB11"),
         "the remaining level should resolve from its search");
   stub_multi_mode = false;
}

/* ---- OAuth device flow ---- */

static unsigned oauth_calls;
static bool     oauth_success;

static void oauth_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   (void)user_data; (void)path; (void)file;
   oauth_calls++;
   oauth_success = success;
}

static void oauth_reply_status(int status, const char *json)
{
   static char body[256];
   http_transfer_data_t resp;
   stub_request_t req = stub_pending;

   stub_has_pending = false;
   strlcpy(body, json, sizeof(body));
   memset(&resp, 0, sizeof(resp));
   resp.status = status;
   resp.data   = body;
   resp.len    = strlen(body);
   req.cb(NULL, &resp, req.user_data, NULL);
}

static void oauth_reply(const char *json)
{
   oauth_reply_status(200, json);
}

/* A refresh token Google no longer honours is let go of and the sign-in
 * starts over; any other failure keeps it. */
static void test_refresh_token_revoked(void)
{
   static const struct { int status; const char *body; bool revoked; } c[] = {
      { 400, "{\"error\":\"invalid_grant\",\"error_description\":\"Token has been expired or revoked.\"}", true },
      { 401, "{\"error\":\"invalid_client\"}", false },
      { 503, "<html>busy</html>", false },
      { -1,  "", false }
   };
   char    *token = config_get_ptr()->arrays.google_drive_refresh_token;
   unsigned i;

   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      strlcpy(token, "refresh-1", sizeof(config_get_ptr()->arrays.google_drive_refresh_token));
      oauth_calls      = 0;
      stub_has_pending = false;
      CHECK(gdrive_sync_begin(oauth_done, NULL) && stub_has_pending
            && !strcmp(stub_pending.url, GDRIVE_TOKEN_URL),
            "begin must ask for an access token");
      oauth_reply_status(c[i].status, c[i].body);
      if (c[i].revoked)
      {
         CHECK(!*token, "a revoked token must be let go of");
         CHECK(!oauth_calls && stub_has_pending
               && !strcmp(stub_pending.url, GDRIVE_DEVICE_URL),
               "and the sign-in must start over");
         if (stub_has_pending)
            oauth_reply_status(500, "");
         CHECK(oauth_calls == 1 && !oauth_success, "its failure is reported once");
      }
      else
         CHECK(!strcmp(token, "refresh-1") && !stub_has_pending
               && oauth_calls == 1 && !oauth_success,
               "%d \"%s\": the token must be kept and the failure reported",
               c[i].status, c[i].body);
   }
   *token = '\0';
}

/* While a token poll is in flight the polling task parks, and does not
 * end - cancelled or not - since the poll's callback writes into its
 * context.  A pending reply leaves it to its interval; an outcome wakes
 * it, and a cancel with nothing in flight ends it. */
static void test_oauth_poll(void)
{
   retro_task_t        task;
   gdrive_oauth_ctx_t *ctx = (gdrive_oauth_ctx_t*)calloc(1, sizeof(*ctx));
   unsigned            had = failures;

   printf("[oauth poll]\n");
   memset(&task, 0, sizeof(task));
   ctx->cb         = oauth_done;
   ctx->interval   = 5;
   ctx->max_polls  = 10;
   ctx->task_ident = 42;
   retro_atomic_int_init(&ctx->poll_pending, 0);
   retro_atomic_int_init(&ctx->auth_done, 0);
   task.user_data  = ctx;
   task.ident      = 42;
   oauth_calls     = 0;
   stub_parks      = 0;
   stub_wakes      = 0;
   stub_has_pending = false;

   gdrive_oauth_task_handler(&task);
   CHECK(stub_has_pending && classify(&stub_pending) == REQ_TOKEN,
         "the first pass posts a token poll");
   CHECK(task.when > 0, "the next poll is an interval away");

   gdrive_oauth_task_handler(&task);
   CHECK(stub_parks == 1, "a pass with the poll in flight parks");
   CHECK(!(task.flags & RETRO_TASK_FLG_FINISHED), "and does not finish");

   task.flags |= RETRO_TASK_FLG_CANCELLED;
   gdrive_oauth_task_handler(&task);
   CHECK(!(task.flags & RETRO_TASK_FLG_FINISHED) && oauth_calls == 0,
         "a cancel waits for the poll in flight");

   oauth_reply("{\"error\":\"authorization_pending\"}");
   CHECK(stub_wakes == 0, "a pending reply does not wake the task");

   gdrive_oauth_task_handler(&task);
   CHECK((task.flags & RETRO_TASK_FLG_FINISHED) && oauth_calls == 1
         && !oauth_success, "the cancel ends it once the poll is in");
   CHECK(!stub_has_pending, "and no further poll is posted");

   /* A poll without an answer is not one: the next is still sent */
   {
      static const int status[] = { 0, -1, 429, 500, 503 };
      unsigned i;
      memset(&task, 0, sizeof(task));
      retro_atomic_int_init(&ctx->poll_pending, 0);
      retro_atomic_int_init(&ctx->auth_done, 0);
      ctx->polls     = 0;
      task.user_data = ctx;
      task.ident     = 42;
      oauth_calls    = 0;
      stub_wakes     = 0;
      for (i = 0; i < sizeof(status) / sizeof(status[0]); i++)
      {
         gdrive_oauth_task_handler(&task);
         CHECK(stub_has_pending, "poll %u must be sent", i);
         if (!stub_has_pending)
            break;
         if (status[i])
            oauth_reply_status(status[i], "");
         else
         {
            stub_has_pending = false;
            stub_pending.cb(NULL, NULL, stub_pending.user_data, NULL);
         }
      }
      CHECK(!stub_wakes && !oauth_calls && !(task.flags & RETRO_TASK_FLG_FINISHED),
            "polls without an answer must not end the sign-in");
   }

   /* An outcome wakes it. */
   memset(&task, 0, sizeof(task));
   retro_atomic_int_init(&ctx->poll_pending, 0);
   retro_atomic_int_init(&ctx->auth_done, 0);
   ctx->polls     = 0;
   task.user_data = ctx;
   task.ident     = 42;
   oauth_calls    = 0;
   gdrive_oauth_task_handler(&task);
   oauth_reply("{\"error\":\"access_denied\"}");
   CHECK(stub_wakes == 1 && stub_woken_ident == 42,
         "a final reply wakes the polling task");
   gdrive_oauth_task_handler(&task);
   CHECK((task.flags & RETRO_TASK_FLG_FINISHED) && oauth_calls == 1
         && !oauth_success, "which ends with the failure");

   free(ctx);
   if (failures == had)
      printf("  ok   oauth poll\n");
}

int main(void)
{
   run_t ended;
   char  tmp[64];
   FILE *f;

   snprintf(tmp, sizeof(tmp), "/tmp/gdrive_backup_%ld", (long)getpid());
   if ((f = fopen(tmp, "wb")))
   {
      fputs("SAVEDATA", f);
      fclose(f);
   }

   strlcpy(gdrive_st.folder_id, "ROOT", sizeof(gdrive_st.folder_id));
   gdrive_folder_cache_add("saves", 5, "F_SAVES");

   test_copy_then_patch(tmp);
   test_copy_fails(tmp);
   test_token_refresh(tmp);
   test_no_backup_wanted(tmp);
   test_answer_without_a_list(tmp);
   test_read_hashes(tmp);
   test_list(tmp);
   gdrive_sync_end(on_list, &ended);
   strlcpy(gdrive_st.folder_id, "ROOT", sizeof(gdrive_st.folder_id));
   gdrive_folder_cache_add("saves", 5, "F_SAVES");
   test_root_search_without_a_list();
   test_concurrent_folder_resolution();
   test_concurrent_folder_stress();
   test_create_failure_and_retry();
   test_malformed_create_response();
   test_immediate_create_push_failure();
   test_search_after_cache_fill();
   test_existing_folder_resolution();
   test_shared_search_fails();
   test_folder_token_refresh(tmp);
   test_version_condition(tmp);
   test_create_body(tmp);
   test_session(tmp);
   test_lost(tmp);
   test_distinct_pending_keys();
   test_nested_folder_waiters();
   test_overlong_folder_segment();
   test_folder_name_json_escaping();
   test_folder_search_url_encoding();
   test_cached_prefix_resolution();
   test_full_cache_keeps_new_folder();
   test_oauth_poll();
   test_refresh_token_revoked();

   free(gdrive_st.folders);
   gdrive_st.folders = NULL;
   remove(tmp);

   if (failures)
   {
      printf("\n%u check(s) failed\n", failures);
      return 1;
   }
   printf("\nall Google Drive regression checks passed\n");
   return 0;
}
