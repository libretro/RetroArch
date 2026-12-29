/* Resume of an interrupted download to a file (task_push_http_download_file).
 *
 * Drives the real task_http.c, net_http.c and task_queue.c against a
 * scripted loopback server.  The first response advertises byte ranges
 * and a strong ETag, then drops the connection part way through the
 * body; what the task must do next depends on what the server says to
 * the resume request:
 *
 *   206 from the right offset   -> the file continues, the task succeeds
 *                                  with status 200 and the whole file;
 *   200 (resource changed)      -> the file starts over with the new body;
 *   206 from the wrong offset   -> failure, partial file removed;
 *   no Accept-Ranges/validator  -> the whole file is asked for again, once;
 *   drops again and again       -> at most three resumes, then failure.
 *
 * Before resume existed, every interrupted download failed outright and
 * the partial file was deleted.
 *
 * A file already at the path is replaced only by a download that
 * succeeds: a 404, a dropped or refused connection and a cancel
 * leave it as it was, and no temporary file behind.  A storage that
 * cannot rename over it (Android SAF) has the finished download copied
 * over it. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <net/net_http.h>
#include <net/net_compat.h>
#include <queues/task_queue.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>

#include "../../../tasks/tasks_internal.h"
#include "../../../tasks/task_file_transfer.h"
#include "../../../tasks/task_http_thumbnail.h"

#define BODY_LEN (1024u * 1024u)

static int failures;
static int checks;

#define CHECK(cond, ...) \
   do { \
      checks++; \
      if (!(cond)) \
      { \
         printf("    FAIL: "); printf(__VA_ARGS__); printf("\n"); \
         failures++; \
      } \
   } while (0)

const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return "msg"; }
void task_window_progress_cb(retro_task_t *task) { (void)task; }

static unsigned char pat(size_t i, int seed)
{
   return (unsigned char)((i * 7u + (unsigned)seed * 13u) & 0xff);
}

/* ---- scripted server ---- */

enum step_kind
{
   S_FULL_DROP = 0,     /* 200 + ranges + ETag "v1", body cut at .cut */
   S_FULL_DROP_BARE,    /* same, no Accept-Ranges and no validator */
   S_PARTIAL,           /* 206 from the requested offset to the end */
   S_PARTIAL_DROP,      /* 206 from the requested offset, cut at .cut */
   S_PARTIAL_WRONG,     /* 206 claiming to start 7 bytes later */
   S_FULL_NEW,          /* 200, the whole resource, changed (seed 2) */
   S_CHUNKED,           /* 200, fixed .cut bytes per chunk, or mixed if zero */
   S_EMPTY,
   S_NOT_FOUND,         /* 404 */
   S_HOLD               /* 200, body up to .cut, then waits for g_release */
};

struct step { enum step_kind kind; size_t cut; };

#define MAX_REQS 8
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static const struct step *g_script;
static int    g_nsteps;
static int    g_nreqs;
static char   g_range[MAX_REQS][64];
static char   g_ifrange[MAX_REQS][1024];
static char   g_auth[MAX_REQS][64];
static const char *g_etag = "\"v1\"";
static char   g_accenc[MAX_REQS][64];
static int    g_listen_fd = -1, g_port;
static int    g_stop;
static int    g_held, g_release;
static pthread_t g_th;

static void send_all(int fd, const void *p, size_t n)
{
   const char *c = (const char*)p;
   while (n)
   {
      ssize_t w = send(fd, c, n, MSG_NOSIGNAL);
      if (w <= 0)
         return;
      c += w;
      n -= (size_t)w;
   }
}

static void send_body(int fd, size_t from, size_t to, int seed)
{
   static unsigned char blk[65536];
   while (from < to)
   {
      size_t i, n = to - from;
      if (n > sizeof(blk))
         n = sizeof(blk);
      for (i = 0; i < n; i++)
         blk[i] = pat(from + i, seed);
      send_all(fd, blk, n);
      from += n;
   }
}

static void header_value(const char *req, const char *name, char *out, size_t size)
{
   const char *p = req;
   size_t      n = strlen(name);
   out[0] = '\0';
   while ((p = strstr(p, "\r\n")))
   {
      p += 2;
      if (!strncasecmp(p, name, n) && p[n] == ':')
      {
         const char *v = p + n + 1, *e;
         while (*v == ' ')
            v++;
         e = strstr(v, "\r\n");
         if (e && (size_t)(e - v) < size)
         {
            memcpy(out, v, (size_t)(e - v));
            out[e - v] = '\0';
         }
         return;
      }
   }
}

static void serve_one(int cs)
{
   char   req[4096];
   char   head[2048];
   size_t got = 0, from = 0;
   const struct step *st = NULL;
   int    idx;

   while (got < sizeof(req) - 1)
   {
      ssize_t r = recv(cs, req + got, sizeof(req) - 1 - got, 0);
      if (r <= 0)
         return;
      got += (size_t)r;
      req[got] = '\0';
      if (strstr(req, "\r\n\r\n"))
         break;
   }

   pthread_mutex_lock(&g_lock);
   idx = g_nreqs++;
   if (idx < MAX_REQS)
   {
      header_value(req, "Range", g_range[idx], sizeof(g_range[idx]));
      header_value(req, "If-Range", g_ifrange[idx], sizeof(g_ifrange[idx]));
      header_value(req, "Authorization", g_auth[idx], sizeof(g_auth[idx]));
      header_value(req, "Accept-Encoding", g_accenc[idx], sizeof(g_accenc[idx]));
      if (!strncmp(g_range[idx], "bytes=", 6))
         from = strtoul(g_range[idx] + 6, NULL, 10);
   }
   if (idx < g_nsteps)
      st = &g_script[idx];
   pthread_mutex_unlock(&g_lock);

   if (!st)
      return;

   switch (st->kind)
   {
      case S_FULL_DROP:
      case S_FULL_DROP_BARE:
         snprintf(head, sizeof(head),
               "HTTP/1.1 200 OK\r\nContent-Length: %u\r\n%s%s%s"
               "Connection: close\r\n\r\n", BODY_LEN,
               st->kind == S_FULL_DROP
               ? "Accept-Ranges: bytes\r\nETag: " : "",
               st->kind == S_FULL_DROP ? g_etag : "",
               st->kind == S_FULL_DROP ? "\r\n" : "");
         send_all(cs, head, strlen(head));
         send_body(cs, 0, st->cut, 1);
         break;
      case S_PARTIAL:
      case S_PARTIAL_DROP:
      case S_PARTIAL_WRONG:
      {
         size_t claim = from + (st->kind == S_PARTIAL_WRONG ? 7 : 0);
         snprintf(head, sizeof(head),
               "HTTP/1.1 206 Partial Content\r\nContent-Length: %lu\r\n"
               "Content-Range: bytes %lu-%u/%u\r\nAccept-Ranges: bytes\r\n"
               "ETag: %s\r\nConnection: close\r\n\r\n",
               (unsigned long)(BODY_LEN - claim), (unsigned long)claim,
               BODY_LEN - 1, BODY_LEN, g_etag);
         send_all(cs, head, strlen(head));
         send_body(cs, claim, st->kind == S_PARTIAL_DROP ? st->cut : BODY_LEN, 1);
         break;
      }
      case S_CHUNKED:
      {
         static const char header[] = "HTTP/1.1 200 OK\r\n"
            "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
         static const size_t sizes[] = { 1, 16383, 16384, 32769, 131073 };
         size_t off = 0;
         unsigned i = 0;
         send_all(cs, header, sizeof(header) - 1);
         while (off < BODY_LEN)
         {
            char line[32];
            size_t n = st->cut ? st->cut
               : sizes[i++ % (sizeof(sizes) / sizeof(sizes[0]))];
            if (n > BODY_LEN - off)
               n = BODY_LEN - off;
            snprintf(line, sizeof(line), "%lx\r\n", (unsigned long)n);
            send_all(cs, line, strlen(line));
            send_body(cs, off, off + n, 2);
            send_all(cs, "\r\n", 2);
            off += n;
         }
         send_all(cs, "0\r\n\r\n", 5);
         break;
      }
      case S_FULL_NEW:
         snprintf(head, sizeof(head),
               "HTTP/1.1 200 OK\r\nContent-Length: %u\r\nAccept-Ranges: bytes\r\n"
               "ETag: \"v2\"\r\nConnection: close\r\n\r\n", BODY_LEN);
         send_all(cs, head, strlen(head));
         send_body(cs, 0, st->cut ? st->cut : BODY_LEN, 2);
         break;
      case S_EMPTY:
         snprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\n"
               "Content-Length: 0\r\nConnection: close\r\n\r\n");
         send_all(cs, head, strlen(head));
         break;
      case S_NOT_FOUND:
         snprintf(head, sizeof(head), "HTTP/1.1 404 Not Found\r\n"
               "Content-Length: 9\r\nConnection: close\r\n\r\nnot found");
         send_all(cs, head, strlen(head));
         break;
      case S_HOLD:
         snprintf(head, sizeof(head),
               "HTTP/1.1 200 OK\r\nContent-Length: %u\r\n"
               "Connection: close\r\n\r\n", BODY_LEN);
         send_all(cs, head, strlen(head));
         send_body(cs, 0, st->cut, 1);
         pthread_mutex_lock(&g_lock);
         g_held = 1;
         while (!g_release)
         {
            pthread_mutex_unlock(&g_lock);
            usleep(1000);
            pthread_mutex_lock(&g_lock);
         }
         pthread_mutex_unlock(&g_lock);
         break;
   }
}

static void *srv_main(void *a)
{
   (void)a;
   for (;;)
   {
      int cs, stop;
      pthread_mutex_lock(&g_lock);
      stop = g_stop;
      pthread_mutex_unlock(&g_lock);
      if (stop)
         break;
      if ((cs = accept(g_listen_fd, NULL, NULL)) < 0)
         continue;
      serve_one(cs);
      close(cs);
   }
   return NULL;
}

static int srv_start(void)
{
   struct sockaddr_in a;
   socklen_t al = sizeof(a);
   int one = 1;
   struct timeval tv = { 0, 100000 };

   g_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
   setsockopt(g_listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
   /* accept() wakes every 100 ms so shutdown is noticed */
   setsockopt(g_listen_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
   memset(&a, 0, sizeof(a));
   a.sin_family      = AF_INET;
   a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   if (   bind(g_listen_fd, (struct sockaddr*)&a, sizeof(a))
       || listen(g_listen_fd, 8)
       || getsockname(g_listen_fd, (struct sockaddr*)&a, &al))
      return 0;
   g_port = ntohs(a.sin_port);
   return pthread_create(&g_th, NULL, srv_main, NULL) == 0;
}

/* ---- task side ---- */

struct obs { int fired; int pieced; int had_error; int status; char err[128];
   size_t body_len; char body[32]; };
static struct obs g_obs;
static char g_path[128];
static char g_temp[160];
static const char g_seed[] = "art the user already had\n";

static void done_cb(retro_task_t *task, void *task_data, void *user_data,
      const char *err)
{
   http_transfer_data_t *data = (http_transfer_data_t*)task_data;
   (void)task; (void)user_data;
   pthread_mutex_lock(&g_lock);
   g_obs.fired     = 1;
   g_obs.had_error = (err && *err);
   g_obs.status    = data ? data->status : 0;
   g_obs.pieced    = data && data->pieced;
   snprintf(g_obs.err, sizeof(g_obs.err), "%s", err ? err : "");
   g_obs.body_len  = (data && data->data) ? data->len : 0;
   if (g_obs.body_len)
      memcpy(g_obs.body, data->data, g_obs.body_len < sizeof(g_obs.body)
            ? g_obs.body_len : sizeof(g_obs.body));
   pthread_mutex_unlock(&g_lock);
}

/* Bytes of the file at g_path, or -1 if it does not exist; checks the
 * content against pattern @seed. */
static long file_matches(int seed, int *ok)
{
   FILE *f = fopen(g_path, "rb");
   long  n = 0;
   int   c;
   *ok = 1;
   if (!f)
      return -1;
   while ((c = fgetc(f)) != EOF)
   {
      if ((unsigned char)c != pat((size_t)n, seed))
         *ok = 0;
      n++;
   }
   fclose(f);
   return n;
}

/* Pushed as a caller's staging file (task_push_http_download_staged_file) */
static int g_staged;
/* or on top of what is there (task_push_http_download_partial_file),
 * which is of this version, "" when that is not known */
static const char *g_partial;
static int g_thumbnail;

/* What a tap on the download was handed */
static int g_tap;
static struct
{
   unsigned char *buf;       /* BODY_LEN bytes */
   size_t    len;
   int       restarts;
   int       over;           /* handed more than the body holds */
   int       late;           /* called once the callback had run */
   int       threads;        /* called from more than one thread */
   int       calls;
   pthread_t thread;
} g_tapped;

static void tap_cb(void *tap_data, const void *data, size_t len)
{
   pthread_t self = pthread_self();
   (void)tap_data;
   pthread_mutex_lock(&g_lock);
   if (g_obs.fired)
      g_tapped.late = 1;
   if (g_tapped.calls++ && !pthread_equal(g_tapped.thread, self))
      g_tapped.threads = 1;
   g_tapped.thread = self;
   if (!data)
   {
      g_tapped.restarts++;
      g_tapped.len = 0;
   }
   else if (len > BODY_LEN - g_tapped.len)
      g_tapped.over = 1;
   else
   {
      memcpy(g_tapped.buf + g_tapped.len, data, len);
      g_tapped.len += len;
   }
   pthread_mutex_unlock(&g_lock);
}

/* Whether the tap was handed the body of pattern @seed, whole and in order */
static int tapped_matches(int seed)
{
   size_t i;
   if (g_tapped.len != BODY_LEN || g_tapped.over)
      return 0;
   for (i = 0; i < BODY_LEN; i++)
      if (g_tapped.buf[i] != pat(i, seed))
         return 0;
   return 1;
}
/* The caller's own request headers */
static const char *g_headers;

static void *push(const char *label, const struct step *script, int n,
      int port)
{
   char  url[128];
   void *t;

   printf("  %s\n", label);
   pthread_mutex_lock(&g_lock);
   g_script = script;
   g_nsteps = n;
   g_nreqs  = 0;
   memset(g_range, 0, sizeof(g_range));
   memset(g_ifrange, 0, sizeof(g_ifrange));
   memset(g_auth, 0, sizeof(g_auth));
   memset(g_accenc, 0, sizeof(g_accenc));
   memset(&g_obs, 0, sizeof(g_obs));
   g_tapped.len      = 0;
   g_tapped.restarts = g_tapped.over  = g_tapped.late = 0;
   g_tapped.threads  = g_tapped.calls = 0;
   pthread_mutex_unlock(&g_lock);

   net_http_deinit();
   net_http_init();
   snprintf(url, sizeof(url), "http://127.0.0.1:%d/file.bin", port);
   if (g_thumbnail)
      return task_push_http_thumbnail(url, g_path, done_cb, NULL);
   if (!(t = g_partial
         ? task_push_http_download_partial_file(url, g_path, true, NULL,
               g_headers, g_partial, g_tap ? tap_cb : NULL, NULL, done_cb, NULL)
         : g_staged
         ? task_push_http_download_staged_file(url, g_path, true, NULL,
               g_headers, g_tap ? tap_cb : NULL, NULL, done_cb, NULL)
         : task_push_http_download_file_with_headers(url, g_path, true, NULL,
               g_headers, done_cb, NULL)))
      CHECK(0, "%s: push refused", label);
   return t;
}

static void wait_done(const char *label)
{
   int spins = 0;
   while (spins++ < 100000)
   {
      int fired;
      task_queue_check();
      pthread_mutex_lock(&g_lock);
      fired = g_obs.fired;
      pthread_mutex_unlock(&g_lock);
      if (fired)
         break;
      usleep(200);
   }
   task_queue_wait(NULL, NULL);
   task_queue_check();
   CHECK(g_obs.fired, "%s: callback never ran", label);
}

static void run(const char *label, const struct step *script, int n)
{
   if (push(label, script, n, g_port))
      wait_done(label);
}

static void seed_target(void)
{
   FILE *f = fopen(g_path, "wb");
   if (f)
   {
      fwrite(g_seed, 1, sizeof(g_seed) - 1, f);
      fclose(f);
   }
}

/* g_path holds exactly the bytes seed_target() wrote */
static int seed_intact(void)
{
   char   buf[sizeof(g_seed)];
   size_t n;
   FILE  *f = fopen(g_path, "rb");
   if (!f)
      return 0;
   n = fread(buf, 1, sizeof(buf), f);
   fclose(f);
   return n == sizeof(g_seed) - 1 && !memcmp(buf, g_seed, n);
}

/* A failed download over an existing file: the file is unchanged right
 * after the push and after the failure. */
static void run_seeded_fail(const char *label, const struct step *script,
      int n, int port)
{
   int ok;
   seed_target();
   if (!push(label, script, n, port))
      return;
   CHECK(seed_intact(), "%s: existing file is %ld bytes after the push",
         label, file_matches(0, &ok));
   wait_done(label);
   CHECK(g_obs.had_error, "%s: no error reported", label);
   CHECK(seed_intact() && !path_is_valid(g_temp),
         "%s: existing file %s, temporary file %s", label,
         seed_intact() ? "kept" : "lost",
         path_is_valid(g_temp) ? "left behind" : "removed");
   remove(g_path);
}

/* The first @n bytes of the body of pattern @seed at g_path */
static void part_target(size_t n, int seed)
{
   size_t i;
   FILE  *f = fopen(g_path, "wb");
   for (i = 0; f && i < n; i++)
      fputc(pat(i, seed), f);
   if (f)
      fclose(f);
}

static int g_renames;

static int RETRO_CALLCONV refuse_rename(const char *old_path,
      const char *new_path)
{
   (void)old_path;
   (void)new_path;
   g_renames++;
   return -1;
}

/* A refused frontend rename is retried after removing the file;
 * refusing that too leaves the file in place, as a refused built-in
 * rename does (Android SAF). */
static int RETRO_CALLCONV keep_target(const char *path)
{
   if (!strcmp(path, g_path))
      return -1;
   return remove(path) == 0 ? 0 : -1;
}

/* Writes to g_path stop short */
static int64_t RETRO_CALLCONV short_write(struct retro_vfs_file_handle *stream,
      const void *s, uint64_t len)
{
   libretro_vfs_implementation_file *f =
      (libretro_vfs_implementation_file*)stream;
   const char *path = retro_vfs_file_get_path_impl(f);
   if (path && !strcmp(path, g_path) && len > 1000)
      len = 1000;
   return retro_vfs_file_write_impl(f, s, len);
}

/* A positive short write can be completed by the copy loop.
 * Fail the next write to exercise partial destination cleanup. */
static int64_t RETRO_CALLCONV fail_copy_write(struct retro_vfs_file_handle *stream,
      const void *s, uint64_t len)
{
   libretro_vfs_implementation_file *f =
      (libretro_vfs_implementation_file*)stream;
   const char *path = retro_vfs_file_get_path_impl(f);
   if (path && !strcmp(path, g_path) && retro_vfs_file_tell_impl(f) > 0)
      return -1;
   return short_write(stream, s, len);
}

/* Bytes written to any file */
static long g_written;
static int64_t RETRO_CALLCONV count_write(struct retro_vfs_file_handle *stream,
      const void *s, uint64_t len)
{
   pthread_mutex_lock(&g_lock);
   g_written += (long)len;
   pthread_mutex_unlock(&g_lock);
   return retro_vfs_file_write_impl(
         (libretro_vfs_implementation_file*)stream, s, len);
}

static void set_vfs(struct retro_vfs_interface *vfs)
{
   struct retro_vfs_interface_info info;
   info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   info.iface                      = vfs;
   filestream_vfs_init(&info);
}

static int nreqs(void)
{
   int n;
   pthread_mutex_lock(&g_lock);
   n = g_nreqs;
   pthread_mutex_unlock(&g_lock);
   return n;
}

int main(void)
{
   int ok;
   long len;
   static const struct step s_resume[] = {
      { S_FULL_DROP, 300000 }, { S_PARTIAL, 0 } };
   static const struct step s_twice[] = {
      { S_FULL_DROP, 200000 }, { S_PARTIAL_DROP, 600000 }, { S_PARTIAL, 0 } };
   static const struct step s_changed[] = {
      { S_FULL_DROP, 300000 }, { S_FULL_NEW, 0 } };
   static const struct step s_wrong[] = {
      { S_FULL_DROP, 300000 }, { S_PARTIAL_WRONG, 0 } };
   static const struct step s_bare[] = {
      { S_FULL_DROP_BARE, 300000 }, { S_FULL_NEW, 0 } };
   static const struct step s_bare_twice[] = {
      { S_FULL_DROP_BARE, 300000 }, { S_FULL_DROP_BARE, 200000 },
      { S_FULL_NEW, 0 } };
   static const struct step s_flaky[] = {
      { S_FULL_DROP, 100000 }, { S_PARTIAL_DROP, 200000 },
      { S_PARTIAL_DROP, 300000 }, { S_PARTIAL_DROP, 400000 },
      { S_PARTIAL, 0 } };
   static const struct step s_mixed[]     = { { S_CHUNKED, 0 } };
   static const struct step s_chunked[]   = { { S_CHUNKED, 16384 } };
   static const struct step s_full[]      = { { S_FULL_NEW, 0 } };
   static const struct step s_empty[] = { { S_EMPTY, 0 } };
   static const struct step s_not_found[] = { { S_NOT_FOUND, 0 } };
   static const struct step s_hold[]      = { { S_HOLD, 200000 } };
   struct retro_vfs_interface      vfs;
   struct sockaddr_in a;
   socklen_t al = sizeof(a);
   int   dead_fd, dead_port = 0;
   void *t;
   FILE *f;

   printf("task_http download resume\n\n");
   snprintf(g_path, sizeof(g_path), "/tmp/http_resume_test_%ld.bin", (long)getpid());
   filestream_atomic_temp_name(g_temp, sizeof(g_temp), g_path);
   network_init();
   net_http_init();
   if (!srv_start())
   {
      printf("cannot start loopback server\n");
      return 1;
   }
   task_queue_init(true, NULL);
   if (!(g_tapped.buf = (unsigned char*)malloc(BODY_LEN)))
      return 1;

   run("chunked body across multiple span batches", s_chunked, 1);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok,
         "chunked: err=%d len=%ld ok=%d", g_obs.had_error, len, ok);

   run("mixed chunk sizes across receive windows", s_mixed, 1);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok,
         "mixed: err=%d len=%ld ok=%d", g_obs.had_error, len, ok);
   remove(g_path);

   run("dropped at 300000, resumed with a 206", s_resume, 2);
   len = file_matches(1, &ok);
   CHECK(!g_obs.had_error && g_obs.status == 200,
         "resume: err=%d status=%d, expected success with 200",
         g_obs.had_error, g_obs.status);
   CHECK(len == (long)BODY_LEN && ok, "resume: file is %ld bytes, %s",
         len, ok ? "content ok" : "content wrong");
   CHECK(nreqs() == 2 && !strcmp(g_range[1], "bytes=300000-")
         && !strcmp(g_ifrange[1], "\"v1\""),
         "resume: second request Range '%s' If-Range '%s'",
         g_range[1], g_ifrange[1]);
   /* The body is written as received, so no content coding may be
    * accepted on either the first request or the resumed one. */
   CHECK(!strcmp(g_accenc[0], "identity") && !strcmp(g_accenc[1], "identity"),
         "resume: Accept-Encoding '%s' then '%s', expected identity",
         g_accenc[0], g_accenc[1]);
   remove(g_path);

   run("dropped twice, resumed twice", s_twice, 3);
   CHECK(!strcmp(g_ifrange[1], "\"v1\"") && !strcmp(g_ifrange[2], "\"v1\""),
         "two resumes: If-Range values %s and %s", g_ifrange[1], g_ifrange[2]);
   len = file_matches(1, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && nreqs() == 3
         && !strcmp(g_range[1], "bytes=200000-")
         && !strcmp(g_range[2], "bytes=600000-"),
         "two resumes: err=%d len=%ld ok=%d requests=%d ranges '%s' '%s'",
         g_obs.had_error, len, ok, nreqs(), g_range[1], g_range[2]);
   remove(g_path);

   /* Whatever the validator's length, it and the caller's headers go
    * with every resumed request, and none runs into the next. */
   for (g_staged = 0; g_staged < 2; g_staged++)
   {
      int i;
      static char etag[602];
      memset(etag, 'e', sizeof(etag) - 1);
      etag[0] = etag[sizeof(etag) - 2] = '"';
      g_etag    = etag;
      g_headers = "Authorization: Bearer abc\r\n";
      run(g_staged ? "long ETag and headers, staged file"
            : "long ETag and headers", s_twice, 3);
      len = file_matches(1, &ok);
      CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && nreqs() == 3,
            "long ETag: err=%d len=%ld ok=%d requests=%d",
            g_obs.had_error, len, ok, nreqs());
      for (i = 0; i < 3; i++)
      {
         CHECK(!strcmp(g_auth[i], "Bearer abc"),
               "request %d: Authorization '%s'", i, g_auth[i]);
         CHECK(!strcmp(g_ifrange[i], i ? etag : ""),
               "request %d: If-Range of %u bytes", i,
               (unsigned)strlen(g_ifrange[i]));
         CHECK(!strcmp(g_accenc[i], "identity"),
               "request %d: Accept-Encoding '%s'", i, g_accenc[i]);
      }
      remove(g_path);
   }
   g_staged  = 0;
   g_etag    = "\"v1\"";
   g_headers = NULL;

   run("resource changed: 200 to the resume", s_changed, 2);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && g_obs.status == 200 && len == (long)BODY_LEN && ok,
         "changed resource: err=%d status=%d len=%ld ok=%d (file must be the "
         "new body alone, not spliced)", g_obs.had_error, g_obs.status, len, ok);
   remove(g_path);

   {
      static const struct step s_changed_drop[] = {
         { S_FULL_DROP, 300000 }, { S_FULL_NEW, 300000 }, { S_FULL_NEW, 0 } };
      run("resource changed, and dropped again", s_changed_drop, 3);
      len = file_matches(2, &ok);
      CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok
            && !strcmp(g_ifrange[1], "\"v1\"") && !strcmp(g_ifrange[2], "\"v2\""),
            "changed, dropped: err=%d len=%ld ok=%d, asked for the rest of %s",
            g_obs.had_error, len, ok, g_ifrange[2]);
      remove(g_path);
   }

   run("206 from the wrong offset", s_wrong, 2);
   CHECK(g_obs.had_error && file_matches(1, &ok) < 0 && !path_is_valid(g_temp),
         "wrong Content-Range: err=%d, partial file %s", g_obs.had_error,
         file_matches(1, &ok) < 0 && !path_is_valid(g_temp)
         ? "removed" : "left behind");

   for (g_staged = 0; g_staged < 2; g_staged++)
   {
      g_headers = "Authorization: Bearer abc\r\n";
      run("no Accept-Ranges, no validator", s_bare, 2);
      len = file_matches(2, &ok);
      CHECK(!g_obs.had_error && g_obs.status == 200 && nreqs() == 2
            && len == (long)BODY_LEN && ok && !g_range[1][0] && !g_ifrange[1][0]
            && !strcmp(g_auth[1], "Bearer abc"),
            "no validator: err=%d requests=%d len=%ld ok=%d range '%s' (all of "
            "it again)", g_obs.had_error, nreqs(), len, ok, g_range[1]);
      remove(g_path);
      run("no Accept-Ranges, dropped twice", s_bare_twice, 3);
      CHECK(g_obs.had_error && nreqs() == 2 && file_matches(2, &ok) < 0
            && !path_is_valid(g_temp),
            "no validator, twice: err=%d requests=%d", g_obs.had_error, nreqs());
   }
   g_staged  = 0;
   g_headers = NULL;

   /* A file that an earlier download left */
   {
      static const struct step s_rest[]      = { { S_PARTIAL, 0 } };
      static const struct step s_rest_drop[] = {
         { S_PARTIAL_DROP, 400000 }, { S_PARTIAL, 0 } };
      static const struct step s_drops[]     = {
         { S_FULL_DROP, 100000 }, { S_PARTIAL_DROP, 200000 },
         { S_PARTIAL_DROP, 300000 }, { S_PARTIAL_DROP, 400000 } };
      static const struct step s_other[]     = { { S_FULL_NEW, 0 } };
      static const struct step s_off[]       = { { S_PARTIAL_WRONG, 0 } };
      int known;

      g_tap = 1;
      for (known = 0; known < 2; known++)
      {
         g_partial = known ? "\"v1\"" : "";
         part_target(300000 + 4096, 1);
         run("partial file: the rest is asked for", s_rest, 1);
         len = file_matches(1, &ok);
         CHECK(!g_obs.had_error && g_obs.status == 200 && nreqs() == 1
               && len == (long)BODY_LEN && ok
               && !strcmp(g_range[0], "bytes=300000-")
               && !strcmp(g_ifrange[0], g_partial),
               "partial: err=%d status=%d len=%ld ok=%d range '%s' if '%s'",
               g_obs.had_error, g_obs.status, len, ok, g_range[0], g_ifrange[0]);
         CHECK(g_tapped.len == BODY_LEN - 300000 && !g_tapped.restarts,
               "partial: tap got %u bytes, %d restarts",
               (unsigned)g_tapped.len, g_tapped.restarts);
         remove(g_path);
      }

      part_target(300000 + 4096, 1);
      run("partial file: dropped again, resumed", s_rest_drop, 2);
      len = file_matches(1, &ok);
      CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok
            && !strcmp(g_range[1], "bytes=400000-")
            && !strcmp(g_ifrange[1], "\"v1\""),
            "partial, dropped: err=%d len=%ld ok=%d range '%s'",
            g_obs.had_error, len, ok, g_range[1]);
      remove(g_path);

      part_target(300000 + 4096, 1);
      run("partial file: the server has another", s_other, 1);
      len = file_matches(2, &ok);
      CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok
            && g_tapped.restarts == 1 && tapped_matches(2),
            "partial, other: err=%d len=%ld ok=%d", g_obs.had_error, len, ok);
      remove(g_path);

      part_target(300000 + 4096, 1);
      run("partial file: 206 from the wrong offset", s_off, 1);
      CHECK(g_obs.had_error && file_matches(1, &ok) < 0,
            "partial, wrong offset: err=%d", g_obs.had_error);

      part_target(300000 + 4096, 1);
      run("partial file: gone from the server", s_not_found, 1);
      CHECK(g_obs.status == 404 && file_matches(1, &ok) < 0,
            "partial, 404: status=%d", g_obs.status);

      run("no file, dropped for good: what came is kept", s_drops, 4);
      len = file_matches(1, &ok);
      CHECK(g_obs.had_error && len == 400000 && ok,
            "kept: err=%d len=%ld ok=%d", g_obs.had_error, len, ok);
      remove(g_path);

      /* With no validator the rest is asked for all the same, which only
       * the caller can tell to be of the same file; not over and over when
       * all of it comes each time */
      {
         static const struct step s_bare_rest[] = {
            { S_FULL_DROP_BARE, 300000 }, { S_PARTIAL_DROP, 600000 }, { S_PARTIAL, 0 } };
         static const struct step s_bare_all[]  = {
            { S_FULL_DROP_BARE, 300000 }, { S_FULL_NEW, 0 } };
         static const struct step s_bare_drops[] = {
            { S_FULL_DROP_BARE, 300000 }, { S_FULL_DROP_BARE, 300000 },
            { S_FULL_DROP_BARE, 300000 }, { S_FULL_DROP_BARE, 300000 },
            { S_FULL_DROP_BARE, 300000 }, { S_FULL_DROP_BARE, 300000 } };
         g_partial = "";
         run("partial file: no validator, dropped twice", s_bare_rest, 3);
         len = file_matches(1, &ok);
         CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && g_obs.pieced
               && !strcmp(g_range[1], "bytes=300000-") && !g_ifrange[1][0]
               && !strcmp(g_range[2], "bytes=600000-"),
               "no validator: err=%d len=%ld ok=%d pieced=%d ranges '%s' '%s'",
               g_obs.had_error, len, ok, g_obs.pieced, g_range[1], g_range[2]);
         remove(g_path);
         run("partial file: no validator, no ranges", s_bare_all, 2);
         len = file_matches(2, &ok);
         CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && !g_obs.pieced,
               "no ranges: err=%d len=%ld ok=%d pieced=%d",
               g_obs.had_error, len, ok, g_obs.pieced);
         remove(g_path);
         run("partial file: no ranges, dropped for good", s_bare_drops, 6);
         CHECK(g_obs.had_error && nreqs() == 4,
               "no ranges, dropped: err=%d requests=%d", g_obs.had_error, nreqs());
         remove(g_path);
      }
      g_partial = NULL;
      g_tap     = 0;
   }

   run("drops on every attempt", s_flaky, 5);
   CHECK(g_obs.had_error && nreqs() == 4 && file_matches(1, &ok) < 0
         && !path_is_valid(g_temp),
         "flaky: err=%d requests=%d, expected failure after 3 resumes",
         g_obs.had_error, nreqs());

   run_seeded_fail("existing file, 404", s_not_found, 1, g_port);
   CHECK(strstr(g_obs.err, "404") != NULL,
         "404: error '%s' does not say why", g_obs.err);

   /* A miss must never open, truncate or remove the staging file. */
   if ((f = fopen(g_temp, "wb")))
   {
      fputc('X', f);
      fclose(f);
   }
   run("missing thumbnail", s_not_found, 1);
   f = fopen(g_temp, "rb");
   CHECK(g_obs.had_error && g_obs.status == 404 && f && fgetc(f) == 'X'
         && fgetc(f) == EOF, "404 touched the staging file");
   if (f)
      fclose(f);
   remove(g_temp);

   seed_target();
   run("empty replacement", s_empty, 1);
   CHECK(!g_obs.had_error && file_matches(0, &ok) == 0 && !path_is_valid(g_temp),
         "empty download did not replace the target");
   remove(g_path);

   {
      char dir[96];
      snprintf(dir, sizeof(dir), "/tmp/thumb_test_%ld", (long)getpid());
      snprintf(g_path, sizeof(g_path), "%s/art.png", dir);
      g_thumbnail = 1;
      run("thumbnail miss", s_not_found, 1);
      CHECK(g_obs.had_error && g_obs.status == 404 && !g_obs.body_len
            && !path_is_directory(dir), "thumbnail miss kept body or made directory");
      run("thumbnail in a new directory", s_full, 1);
      CHECK(!g_obs.had_error && file_matches(2, &ok) == (long)BODY_LEN && ok,
            "thumbnail failed to create directory or write image");
      remove(g_path);
      path_rmdir(dir);
      g_thumbnail = 0;
      snprintf(g_path, sizeof(g_path), "/tmp/http_resume_test_%ld.bin", (long)getpid());
   }

   /* The error page reaches the callback, and never the disk */
   memset(&vfs, 0, sizeof(vfs));
   vfs.write = count_write;
   set_vfs(&vfs);
   g_written = 0;
   run_seeded_fail("existing file, 404, error page", s_not_found, 1, g_port);
   set_vfs(NULL);
   CHECK(g_obs.body_len == 9 && !memcmp(g_obs.body, "not found", 9)
         && g_written == 0,
         "404 error page: %u bytes to the callback, %ld bytes written to disk",
         (unsigned)g_obs.body_len, g_written);

   run_seeded_fail("existing file, dropped without resume", s_bare_twice, 2, g_port);

   /* Bound but not listening: a connect is refused */
   dead_fd = socket(AF_INET, SOCK_STREAM, 0);
   memset(&a, 0, sizeof(a));
   a.sin_family      = AF_INET;
   a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   if (   !bind(dead_fd, (struct sockaddr*)&a, sizeof(a))
       && !getsockname(dead_fd, (struct sockaddr*)&a, &al))
      dead_port = ntohs(a.sin_port);
   CHECK(dead_port != 0, "cannot reserve a refusing port");
   if (dead_port)
      run_seeded_fail("existing file, connection refused", NULL, 0, dead_port);
   close(dead_fd);

   seed_target();
   if ((t = push("existing file, cancelled mid-download", s_hold, 1, g_port)))
   {
      int spins = 0, held = 0;
      CHECK(seed_intact(), "cancel: existing file is %ld bytes after the push",
            file_matches(0, &ok));
      while (!held && spins++ < 100000)
      {
         task_queue_check();
         pthread_mutex_lock(&g_lock);
         held = g_held;
         pthread_mutex_unlock(&g_lock);
         if (!held)
            usleep(200);
      }
      CHECK(held, "cancel: server never sent the first part");
      CHECK(seed_intact(), "cancel: existing file is %ld bytes mid-download",
            file_matches(0, &ok));
      task_queue_cancel_task(t);
      wait_done("cancel");
      CHECK(g_obs.had_error && seed_intact() && !path_is_valid(g_temp),
            "cancel: err=%d, existing file %s, temporary file %s",
            g_obs.had_error, seed_intact() ? "kept" : "lost",
            path_is_valid(g_temp) ? "left behind" : "removed");
   }
   pthread_mutex_lock(&g_lock);
   g_release = 1;
   pthread_mutex_unlock(&g_lock);
   remove(g_path);

   seed_target();
   run("existing file, replaced by a download", s_full, 1);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && !path_is_valid(g_temp),
         "replace: err=%d len=%ld ok=%d temporary file %s", g_obs.had_error,
         len, ok, path_is_valid(g_temp) ? "left behind" : "removed");
   remove(g_path);

   seed_target();
   run("existing file, replaced by a resumed download", s_resume, 2);
   len = file_matches(1, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && !path_is_valid(g_temp),
         "replace by resume: err=%d len=%ld ok=%d temporary file %s",
         g_obs.had_error, len, ok,
         path_is_valid(g_temp) ? "left behind" : "removed");
   remove(g_path);

   /* A temporary file a crash left behind is written over */
   if ((f = fopen(g_temp, "wb")))
   {
      fputs("left by a crash", f);
      fclose(f);
   }
   seed_target();
   run("existing file, leftover temporary file", s_full, 1);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && !path_is_valid(g_temp),
         "leftover temporary file: err=%d len=%ld ok=%d temporary file %s",
         g_obs.had_error, len, ok,
         path_is_valid(g_temp) ? "left behind" : "removed");
   remove(g_temp);
   remove(g_path);

   /* A VFS that cannot rename over the file (Android SAF): the
    * temporary file holds the whole body, so it is copied over */
   memset(&vfs, 0, sizeof(vfs));
   vfs.rename = refuse_rename;
   vfs.remove = keep_target;
   set_vfs(&vfs);
   seed_target();
   run("existing file, rename refused", s_full, 1);
   set_vfs(NULL);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok
         && !path_is_valid(g_temp),
         "rename refused: err=\"%s\" len=%ld ok=%d temporary file %s",
         g_obs.err, len, ok,
         path_is_valid(g_temp) ? "left behind" : "removed");
   remove(g_path);

   /* No file to lose, still written beside it: a process killed part
    * way must not leave a part-written file where a whole one goes.
    * Copied, as the rename is refused. */
   set_vfs(&vfs);
   g_renames = 0;
   run("no existing file, rename refused", s_full, 1);
   set_vfs(NULL);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok
         && !path_is_valid(g_temp) && g_renames > 0,
         "rename refused, copied: err=%d len=%ld ok=%d temporary file %s, "
         "%d renames", g_obs.had_error, len, ok,
         path_is_valid(g_temp) ? "left behind" : "removed", g_renames);
   remove(g_path);

   /* A caller's own staging file: written in place, nothing renamed */
   g_staged  = 1;
   g_renames = 0;
   set_vfs(&vfs);
   run("staging file", s_full, 1);
   set_vfs(NULL);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok
         && !path_is_valid(g_temp) && g_renames == 0,
         "staging file: err=%d len=%ld ok=%d temporary file %s, %d renames",
         g_obs.had_error, len, ok,
         path_is_valid(g_temp) ? "left behind" : "removed", g_renames);
   remove(g_path);

   /* A tap is handed what the file is, on the thread the task runs on,
    * and all of it before the callback */
   g_tap = 1;
   run("staging file, tapped", s_full, 1);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && tapped_matches(2)
         && !g_tapped.restarts,
         "tapped: err=%d file %ld bytes ok=%d, tap %lu bytes %s, %d restarts",
         g_obs.had_error, len, ok, (unsigned long)g_tapped.len,
         tapped_matches(2) ? "the same" : "differing", g_tapped.restarts);
   CHECK(!g_tapped.late && !g_tapped.threads
         && !pthread_equal(g_tapped.thread, pthread_self()),
         "tapped: %s the callback, from %s, %s",
         g_tapped.late ? "after" : "before",
         g_tapped.threads ? "several threads" : "one thread",
         pthread_equal(g_tapped.thread, pthread_self())
         ? "the caller's" : "the task's");
   remove(g_path);

   run("staging file, tapped, chunked", s_chunked, 1);
   CHECK(!g_obs.had_error && tapped_matches(2) && !g_tapped.restarts,
         "tapped chunked: err=%d, tap %lu bytes %s, %d restarts",
         g_obs.had_error, (unsigned long)g_tapped.len,
         tapped_matches(2) ? "the same" : "differing", g_tapped.restarts);
   remove(g_path);

   /* Resumed: the rest follows what it was handed already */
   run("staging file, tapped, resumed", s_twice, 3);
   len = file_matches(1, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && nreqs() == 3
         && tapped_matches(1) && !g_tapped.restarts,
         "tapped resume: err=%d file ok=%d, %d requests, tap %lu bytes %s, "
         "%d restarts", g_obs.had_error, ok, nreqs(),
         (unsigned long)g_tapped.len,
         tapped_matches(1) ? "the same" : "differing", g_tapped.restarts);
   remove(g_path);

   /* Started over with a changed file: told so, then handed the new one */
   run("staging file, tapped, started over", s_changed, 2);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && nreqs() == 2
         && tapped_matches(2) && g_tapped.restarts == 1,
         "tapped restart: err=%d file ok=%d, %d requests, tap %lu bytes %s, "
         "%d restarts", g_obs.had_error, ok, nreqs(),
         (unsigned long)g_tapped.len,
         tapped_matches(2) ? "the same" : "differing", g_tapped.restarts);
   remove(g_path);

   /* Not handed what the file did not take */
   memset(&vfs, 0, sizeof(vfs));
   vfs.write = short_write;
   set_vfs(&vfs);
   run("staging file, tapped, write fails", s_full, 1);
   set_vfs(NULL);
   CHECK(g_obs.had_error && !g_tapped.len && !g_tapped.late,
         "tapped write failure: err=%d, tap handed %lu bytes",
         g_obs.had_error, (unsigned long)g_tapped.len);
   remove(g_path);
   g_tap = 0;

   /* A staging file whose write fails part way: removed */
   memset(&vfs, 0, sizeof(vfs));
   vfs.rename = refuse_rename;
   vfs.write  = short_write;
   set_vfs(&vfs);
   run("staging file, write fails", s_full, 1);
   set_vfs(NULL);
   g_staged = 0;
   CHECK(g_obs.had_error && file_matches(2, &ok) < 0 && !path_is_valid(g_temp),
         "staging write failed: err=%d, file is %ld bytes, temporary file %s",
         g_obs.had_error, file_matches(2, &ok),
         path_is_valid(g_temp) ? "left behind" : "removed");
   remove(g_path);

   /* The rename fallback can drain positive short writes. */
   set_vfs(&vfs);
   run("rename refused, copy makes short writes", s_full, 1);
   set_vfs(NULL);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok && !path_is_valid(g_temp),
         "short writes: err=%d len=%ld ok=%d", g_obs.had_error, len, ok);
   remove(g_path);

   /* The copy fails part way */
   memset(&vfs, 0, sizeof(vfs));
   vfs.rename = refuse_rename;
   vfs.write  = fail_copy_write;
   set_vfs(&vfs);
   run("no existing file, rename refused, copy fails", s_full, 1);
   set_vfs(NULL);
   CHECK(g_obs.had_error && file_matches(2, &ok) < 0 && !path_is_valid(g_temp),
         "copy failed: err=%d, file is %ld bytes, temporary file %s",
         g_obs.had_error, file_matches(2, &ok),
         path_is_valid(g_temp) ? "left behind" : "removed");
   remove(g_path);

   /* The copy over an existing file fails part way: an error, and no
    * part-written file left looking like a good one */
   memset(&vfs, 0, sizeof(vfs));
   vfs.rename = refuse_rename;
   vfs.write  = fail_copy_write;
   set_vfs(&vfs);
   seed_target();
   run("existing file, rename refused, copy fails", s_full, 1);
   set_vfs(NULL);
   CHECK(g_obs.had_error && file_matches(2, &ok) < 0 && !path_is_valid(g_temp),
         "copy over failed: err=%d, file is %ld bytes, temporary file %s",
         g_obs.had_error, file_matches(2, &ok),
         path_is_valid(g_temp) ? "left behind" : "removed");
   remove(g_path);

   /* The temporary name cannot be opened (a directory holds it) */
   path_mkdir(g_temp);
   run("no existing file, temporary file unavailable", s_full, 1);
   len = file_matches(2, &ok);
   CHECK(!g_obs.had_error && len == (long)BODY_LEN && ok,
         "no temporary file: err=%d len=%ld ok=%d, expected a direct write",
         g_obs.had_error, len, ok);
   remove(g_path);
   seed_target();
   run("existing file, temporary file unavailable", s_full, 1);
   CHECK(g_obs.had_error && seed_intact() && path_is_directory(g_temp),
         "no temporary file: err=%d, existing file %s", g_obs.had_error,
         seed_intact() ? "kept" : "lost");
   path_rmdir(g_temp);
   remove(g_path);

   task_queue_deinit();
   pthread_mutex_lock(&g_lock);
   g_stop = 1;
   pthread_mutex_unlock(&g_lock);
   pthread_join(g_th, NULL);
   close(g_listen_fd);
   net_http_deinit();
   remove(g_path);
   free(g_tapped.buf);

   printf("\n%s (%d check%s, %d failure%s)\n",
         failures ? "FAILED" : "PASSED",
         checks,   checks   == 1 ? "" : "s",
         failures, failures == 1 ? "" : "s");
   return failures ? 1 : 0;
}
