/* A folder of saves is moved away and another takes its name, while the
 * nfs:// backend keeps connections that knew the first one. What is read
 * by the name must be the file there now, whichever connection the open
 * and its read-ahead land on. The NFSv3 server is in here: no other is
 * needed.
 *
 * Exit status is the number of failures. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <boolean.h>
#include <net/net_compat.h>
#include <net/net_socket.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation_file.h>
#include <rthreads/rthreads.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>
#include "../../../libretro-common/vfs/vfs_implementation_nfs.h"

#define SAVE_URL  "nfs://127.0.0.1/saves/replace.srm"
#define DIR_URL   "nfs://127.0.0.1/saves"
#define HOLD_URL  "nfs://127.0.0.1/hold"
#define STATE     "game.state1"
#define OLD_BYTE  0x11
#define OLD_LEN   5000
#define NEW_BYTE  0x22
#define NEW_LEN   3000
#define MAX_CONNS 128
#define WAIT_USEC 10000000
#define EVERY_CONN -1

/* The export's files, by handle */
enum { FH_ROOT = 1, FH_OLD_DIR, FH_NEW_DIR, FH_NEW_SUBDIR, FH_OLD_SAVE, FH_NEW_SAVE, FH_COUNT };

struct conn
{
   sthread_t *thread;
   int        fd;
   int        nr;
};

/* All of it but @listener, @port, @accepter and @conns under @lock */
static struct
{
   slock_t    *lock;
   scond_t    *cond;
   sthread_t  *accepter;
   void      (*on_open)(void);  /* once, before a save's name is answered,
                                 * or @dead is asked something */
   int         listener;
   uint16_t    port;
   int         stop;
   int         moved;
   int         dead;            /* the connection that gets no answer, or
                                 * EVERY_CONN */
   int         refuse;          /* who connects is hung up on */
   int         holding;         /* a LOOKUP of "hold" waits, */
   int         let_go;          /* ... until this */
   int         held;            /* hold_end() is still to come */
   int         break_reads;     /* fail those of the first to send one */
   int         broken;          /* its connection */
   int         lookups;
   int         save_conn;       /* the last to look a save's name up, */
   int         open_conn;       /* ... and the one that on_open() was for */
   int         read_conn;       /* the last to read */
   int         read_on;         /* a READ went on past the start */
   int         list_conn;       /* the last to list a folder, */
   int         listed;          /* ... and which that was */
   int         removed_in;      /* the folder of the last file deleted */
   int         reads[FH_COUNT];
   int         changes;         /* requests this server does not know */
   int         nconns;
   struct conn conns[MAX_CONNS];
} srv;

static struct nfs_settings cfg;
#ifdef HAVE_THREADS
static sthread_t *holder;
#endif
static int failures;

#define CHECK(cond, what) do { if (!(cond)) { \
   printf("[FAIL] %s: %s (line %d)\n", name, what, __LINE__); failures++; } } while (0)

/* ---- the server --------------------------------------------------- */

static uint32_t get_u32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint8_t *put_u32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
   return p + 4;
}

static uint8_t *put_fh(uint8_t *p, int fh)
{
   return put_u32(put_u32(p, 4), (uint32_t)fh);
}

static uint32_t file_len(int fh)
{
   return fh == FH_OLD_SAVE ? OLD_LEN : fh == FH_NEW_SAVE ? NEW_LEN : 0;
}

/* post_op_attr with a fattr3 in it */
static uint8_t *put_attr(uint8_t *p, int fh)
{
   unsigned i;
   uint32_t a[22];
   memset(a, 0, sizeof(a));
   a[0]  = 1;
   a[1]  = file_len(fh) ? 1 : 2;
   a[2]  = 0755;
   a[3]  = 1;
   a[7]  = file_len(fh);
   a[15] = (uint32_t)fh;
   a[18] = 1700000000u;              /* modified */
   for (i = 0; i < ARRAY_SIZE(a); i++)
      p = put_u32(p, a[i]);
   return p;
}

static bool recv_whole(int fd, uint8_t *p, size_t len)
{
   while (len)
   {
      int got = (int)recv(fd, (char*)p, len, 0);
      if (got <= 0)
         return false;
      p   += got;
      len -= (size_t)got;
   }
   return true;
}

static bool send_whole(int fd, const uint8_t *p, size_t len)
{
   while (len)
   {
      int put = (int)send(fd, (const char*)p, len, 0);
      if (put <= 0)
         return false;
      p   += put;
      len -= (size_t)put;
   }
   return true;
}

static void server_set(int *what, int to)
{
   slock_lock(srv.lock);
   *what = to;
   scond_broadcast(srv.cond);
   slock_unlock(srv.lock);
}

/* Waits for *@what, under the lock; false when it does not come. */
static bool wait_for(const int *what)
{
   while (!*what)
      if (!scond_wait_timeout(srv.cond, srv.lock, WAIT_USEC))
         return *what != 0;
   return true;
}

static bool name_is(const uint8_t *p, uint32_t len, const char *s)
{
   return len == strlen(s) && !memcmp(p, s, len);
}

/* LOOKUP: the handle, 0 for none, or -1 for no answer */
static int lookup(int nr, int dir, const uint8_t *file, uint32_t len)
{
   void (*hook)(void) = NULL;
   int fh             = 0;
   slock_lock(srv.lock);
   srv.lookups++;
   if (srv.dead == nr || srv.dead == EVERY_CONN)
   {
      fh          = -1;
      hook        = srv.on_open;
      srv.on_open = NULL;
   }
   else if (dir == FH_ROOT && name_is(file, len, "saves"))
      fh = srv.moved ? FH_NEW_DIR : FH_OLD_DIR;
   else if (dir == FH_ROOT && name_is(file, len, "hold"))
   {
      srv.holding = 1;
      scond_broadcast(srv.cond);
      wait_for(&srv.let_go);
      srv.holding = 0;
   }
   else if (dir == FH_NEW_DIR && name_is(file, len, "sub"))
      fh = FH_NEW_SUBDIR;
   else if (dir != FH_ROOT && name_is(file, len, "replace.srm"))
   {
      fh            = dir == FH_OLD_DIR ? FH_OLD_SAVE : FH_NEW_SAVE;
      srv.save_conn = nr;
      if ((hook = srv.on_open))
         srv.open_conn = nr;
      srv.on_open   = NULL;
   }
   slock_unlock(srv.lock);
   if (hook)
      hook();
   return fh;
}

/* READ: whether it is to fail */
static bool read_fails(int nr, int fh, uint32_t at)
{
   bool fails;
   slock_lock(srv.lock);
   srv.reads[fh]++;
   srv.read_conn = nr;
   if (at)
      srv.read_on = 1;
   if (srv.break_reads && !srv.broken)
      srv.broken = nr;
   fails = srv.broken == nr;
   scond_broadcast(srv.cond);
   slock_unlock(srv.lock);
   return fails;
}

static void note_listing(int nr, int dir)
{
   slock_lock(srv.lock);
   srv.list_conn = nr;
   srv.listed    = dir;
   slock_unlock(srv.lock);
}

static void serve(void *data)
{
   struct conn *c = (struct conn*)data;
   uint8_t     *in  = (uint8_t*)malloc(4096);
   uint8_t     *out = (uint8_t*)malloc(OLD_LEN + 1024);
   while (in && out && recv_whole(c->fd, in, 4))
   {
      const uint8_t *a;
      uint8_t *p   = out + 4;
      uint32_t len = get_u32(in) & 0x7fffffff;
      uint32_t prog, proc;
      int      fh;
      if (len < 40 || len > 4096 || !recv_whole(c->fd, in, len))
         break;
      prog = get_u32(in + 12);
      proc = get_u32(in + 20);
      a    = in + 24;
      a   += 8 + ((get_u32(a + 4) + 3) & ~3u);     /* credentials */
      a   += 8 + ((get_u32(a + 4) + 3) & ~3u);     /* verifier */
      p    = put_u32(p, get_u32(in));
      p    = put_u32(p, 1);                        /* a reply, accepted, */
      p    = put_u32(put_u32(put_u32(put_u32(p, 0), 0), 0), 0);
      fh   = prog == 100003 ? (int)get_u32(a + 4) : 0;
      if (fh < 0 || fh >= FH_COUNT)
         break;
      if (prog == 100005 && proc == 1)             /* MNT */
         p = put_u32(put_u32(put_fh(put_u32(p, 0), FH_ROOT), 1), 1);
      else if (prog == 100003 && proc == 19)       /* FSINFO */
      {
         unsigned i;
         p = put_u32(put_u32(p, 0), 0);
         for (i = 0; i < 7; i++)
            p = put_u32(p, i % 3 == 2 ? 1 : 65536);
         p = put_u32(put_u32(put_u32(put_u32(put_u32(p, 0), 1 << 30), 0), 1), 0);
      }
      else if (prog == 100003 && proc == 1)        /* GETATTR */
      {
         uint8_t *status = p;
         p = put_attr(p, fh);
         put_u32(status, 0);
      }
      else if (prog == 100003 && proc == 3)        /* LOOKUP */
      {
         if ((fh = lookup(c->nr, fh, a + 12, get_u32(a + 8))) < 0)
            continue;
         if (fh)
            p = put_u32(put_attr(put_fh(put_u32(p, 0), fh), fh), 0);
         else
            p = put_u32(put_u32(p, 2), 0);
      }
      else if (prog == 100003 && proc == 6)        /* READ */
      {
         uint32_t at    = get_u32(a + 12);
         uint32_t count = get_u32(a + 16);
         uint32_t size  = file_len(fh);
         if (at > size)
            at = size;
         if (count > size - at)
            count = size - at;
         if (read_fails(c->nr, fh, at))
            p = put_u32(put_u32(p, 5), 0);
         else
         {
            p = put_u32(put_u32(p, 0), 0);
            p = put_u32(put_u32(put_u32(p, count), at + count == size), count);
            memset(p, 0, (count + 3) & ~3u);
            memset(p, fh == FH_OLD_SAVE ? OLD_BYTE : NEW_BYTE, count);
            p += (count + 3) & ~3u;
         }
      }
      else if (prog == 100003 && proc == 12)       /* REMOVE */
      {
         server_set(&srv.removed_in, fh);
         p = put_u32(put_u32(put_u32(p, 0), 0), 0);
      }
      else if (prog == 100003 && proc == 17)       /* READDIRPLUS */
      {
         note_listing(c->nr, fh);
         p = put_u32(put_u32(p, 0), 0);
         p = put_u32(put_u32(p, 0), 0);            /* cookie verifier */
         p = put_u32(put_u32(put_u32(p, 1), 0), 9);
         p = put_u32(p, sizeof(STATE) - 1);
         memset(p, 0, sizeof(STATE) + 3);
         memcpy(p, STATE, sizeof(STATE) - 1);
         p += (sizeof(STATE) + 2) & ~3u;
         p = put_u32(put_u32(p, 0), 1);            /* its cookie, */
         p = put_u32(put_u32(p, 0), 0);            /* no attributes, no handle */
         p = put_u32(put_u32(p, 0), 1);            /* and that is all */
      }
      else
      {
         slock_lock(srv.lock);
         srv.changes++;
         slock_unlock(srv.lock);
         break;
      }
      put_u32(out, 0x80000000u | (uint32_t)(p - out - 4));
      if (!send_whole(c->fd, out, (size_t)(p - out)))
         break;
   }
   socket_close(c->fd);
   free(in);
   free(out);
}

static void accept_all(void *data)
{
   (void)data;
   for (;;)
   {
      struct conn *c;
      bool refuse, stop;
      int  fd = (int)accept(srv.listener, NULL, NULL);
      slock_lock(srv.lock);
      refuse = srv.refuse != 0;
      stop   = srv.stop != 0;
      slock_unlock(srv.lock);
      if (fd >= 0 && (refuse || stop || srv.nconns == MAX_CONNS))
      {
         socket_close(fd);
         fd = -1;
      }
      if (stop)
         return;
      if (fd < 0)
         continue;
      c         = &srv.conns[srv.nconns++];
      c->fd     = fd;
      c->nr     = srv.nconns;                      /* 0 is none */
      c->thread = sthread_create(serve, c);
   }
}

static int dial_or_listen(uint16_t port, bool listener)
{
   struct sockaddr_in addr;
   int fd = (int)socket(AF_INET, SOCK_STREAM, 0);
   memset(&addr, 0, sizeof(addr));
   addr.sin_family      = AF_INET;
   addr.sin_port        = htons(port);
   addr.sin_addr.s_addr = htonl(0x7f000001);
   if (fd < 0)
      return -1;
   if (listener
         ?  bind(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0 && listen(fd, 16) == 0
         :  connect(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0)
      return fd;
   socket_close(fd);
   return -1;
}

static bool server_start(void)
{
   struct sockaddr_in addr;
   socklen_t len = sizeof(addr);
   srv.lock      = slock_new();
   srv.cond      = scond_new();
   if (     !srv.lock || !srv.cond
         || (srv.listener = dial_or_listen(0, true)) < 0
         || getsockname(srv.listener, (struct sockaddr*)&addr, &len) != 0)
      return false;
   srv.port      = ntohs(addr.sin_port);
   return (srv.accepter = sthread_create(accept_all, NULL)) != NULL;
}

/* Once the client has closed its connections */
static void server_stop(void)
{
   int i, fd;
   slock_lock(srv.lock);
   srv.stop = 1;
   slock_unlock(srv.lock);
   if ((fd = dial_or_listen(srv.port, false)) >= 0)
      socket_close(fd);
   sthread_join(srv.accepter);
   socket_close(srv.listener);
   for (i = 0; i < srv.nconns; i++)
      sthread_join(srv.conns[i].thread);
   scond_free(srv.cond);
   slock_free(srv.lock);
}

static int server_get(const int *what)
{
   int v;
   slock_lock(srv.lock);
   v = *what;
   slock_unlock(srv.lock);
   return v;
}

/* ---- the client --------------------------------------------------- */

#ifdef HAVE_THREADS
static void ask_for_hold(void *data)
{
   (void)data;
   path_is_valid(HOLD_URL);
}

/* Keeps the first free connection of the pool busy with a request that
 * is not answered yet, so that what is asked next goes over another. */
static bool hold_begin(void)
{
   bool ok;
   server_set(&srv.let_go, 0);
   server_set(&srv.held, 1);
   if (!(holder = sthread_create(ask_for_hold, NULL)))
      return false;
   slock_lock(srv.lock);
   ok = wait_for(&srv.holding);
   slock_unlock(srv.lock);
   return ok;
}

static void hold_end(void)
{
   server_set(&srv.let_go, 1);
   sthread_join(holder);
   server_set(&srv.held, 0);
}

/* hold_end() from on_open(): waits for that, or does it if nothing was
 * asked to call it. Whether something was. */
static bool hold_ended(void)
{
   bool asked;
   slock_lock(srv.lock);
   asked       = !srv.on_open;
   srv.on_open = NULL;
   while (asked && srv.held)
      if (!scond_wait_timeout(srv.cond, srv.lock, WAIT_USEC))
         break;
   slock_unlock(srv.lock);
   if (!asked)
      hold_end();
   return asked;
}
#endif

static void configure(unsigned contexts, unsigned readahead)
{
   cfg.server_address = "127.0.0.1";
   cfg.export_path    = "/export";
   cfg.nfs_port       = srv.port;
   cfg.mount_port     = srv.port;
   cfg.version        = 3;
   cfg.num_contexts   = contexts;
   cfg.readahead      = readahead;
   cfg.timeout        = 5;
   nfs_init_cfg(&cfg);
}

/* A pool of new connections that know the folder of the saves, which is
 * then moved. There are two with threads, and else never more than one. */
static void stale_connections(const char *name, unsigned readahead)
{
#ifdef HAVE_THREADS
   int first;
#endif
   server_set(&srv.moved, 0);
   configure(2, readahead);
   CHECK(path_is_valid(SAVE_URL), "the save is seen on one connection");
#ifdef HAVE_THREADS
   first = server_get(&srv.save_conn);
   CHECK(hold_begin(), "keep that one busy");
   CHECK(path_is_valid(SAVE_URL), "and on another");
   CHECK(server_get(&srv.save_conn) != first, "which is another");
   hold_end();
#endif
   slock_lock(srv.lock);
   srv.moved   = 1;
   srv.read_on = 0;
   memset(srv.reads, 0, sizeof(srv.reads));
   slock_unlock(srv.lock);
}

static bool all_new(const uint8_t *data, int64_t len, int64_t want)
{
   int64_t i;
   for (i = 0; i < len; i++)
      if (data[i] != NEW_BYTE)
         return false;
   return len == want;
}

/* The whole of @f, from the start, is the save that is there now. */
static void check_file(const char *name, RFILE *f)
{
   static uint8_t data[OLD_LEN + 1];
   CHECK(filestream_get_size(f) == NEW_LEN, "the size is the new save's");
   CHECK(filestream_seek(f, 0, RETRO_VFS_SEEK_POSITION_START) == 0, "rewind");
   memset(data, 0, sizeof(data));
   CHECK(all_new(data, filestream_read(f, data, sizeof(data)), NEW_LEN),
         "the bytes are the new save's");
   CHECK(server_get(&srv.reads[FH_OLD_SAVE]) == 0,
         "nothing is read from the save that was moved away");
}

static RFILE *open_save(void)
{
   return filestream_open(SAVE_URL, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
}

/* No probe before: a folder moved since the last look at it */
static void test_same_connection(unsigned readahead)
{
   const char *name = readahead ? "open alone, read-ahead on"
                                : "open alone, read-ahead off";
   RFILE *f;
   int    asked;
   stale_connections(name, readahead);
   asked = server_get(&srv.lookups);
   CHECK((f = open_save()) != NULL, "open");
   /* the folder and the save, and the save once more for its size */
   CHECK(server_get(&srv.lookups) - asked == 3, "the folder is looked up, and nothing twice");
   if (f)
   {
      check_file(name, f);
      filestream_close(f);
   }
}

/* The last connection to look the save up goes dead while it is idle, as
 * behind a router that forgot it: it gets no answer, and a new one does.
 * A read goes on there. */
static RFILE *open_on_dead_connection(const char *name)
{
   int    dead = server_get(&srv.save_conn);
   RFILE *f;
   server_set(&srv.dead, dead);
   CHECK((f = open_save()) != NULL, "open");
   CHECK(server_get(&srv.save_conn) != dead, "over a new connection");
   server_set(&srv.dead, 0);
   return f;
}

static void test_dead_connection(void)
{
   const char *name = "open on a dead connection";
   RFILE *f;
   stale_connections(name, 0);
   CHECK(path_is_valid(SAVE_URL), "the connection works");
   if ((f = open_on_dead_connection(name)))
   {
      check_file(name, f);
      filestream_close(f);
   }
}

/* The only connection of the pool knows the folder of the saves, which is
 * then moved, and @dead gets no answer from then on: that connection with
 * 0, or EVERY_CONN. The number of that connection. */
static int only_connection_dead(const char *name, int dead)
{
   int first;
   server_set(&srv.moved, 0);
   configure(1, 64);
   cfg.timeout = 2;
   nfs_init_cfg(&cfg);
   CHECK(path_is_valid(SAVE_URL), "the connection works");
   slock_lock(srv.lock);
   first     = srv.save_conn;
   srv.moved = 1;
   srv.dead  = dead ? dead : first;
   memset(srv.reads, 0, sizeof(srv.reads));
   slock_unlock(srv.lock);
   return first;
}

/* The presence of a save is asked before it is loaded or written, and so
 * it is this that finds the connection dead. */
static void test_dead_connection_presence(void)
{
   const char *name = "presence on the only connection, dead";
   int first        = only_connection_dead(name, 0);
   int asked        = server_get(&srv.lookups);
   CHECK(path_presence(SAVE_URL) == 1, "the save is present");
   CHECK(server_get(&srv.save_conn) != first, "over a new connection");
   /* in vain, and then the folder and the save */
   CHECK(server_get(&srv.lookups) - asked == 3, "nothing is looked up twice there");
   server_set(&srv.dead, 0);
}

/* As content_load_ram_file() does it */
static void test_dead_connection_load(void)
{
   const char *name = "load on the only connection, dead";
   void   *data     = NULL;
   int64_t len      = 0;
   only_connection_dead(name, 0);
   CHECK(path_presence(SAVE_URL) > 0
         && filestream_read_file(SAVE_URL, &data, &len), "the save is loaded");
   CHECK(data && all_new((const uint8_t*)data, len, NEW_LEN),
         "it is the one there now");
   CHECK(server_get(&srv.reads[FH_OLD_SAVE]) == 0,
         "nothing is read from the save that was moved away");
   free(data);
   server_set(&srv.dead, 0);
}

static void test_silent_server_presence(void)
{
   const char *name = "presence on a silent server";
   int asked;
   only_connection_dead(name, EVERY_CONN);
   asked = server_get(&srv.lookups);
   CHECK(path_presence(SAVE_URL) == -1, "it is not known");
   CHECK(server_get(&srv.lookups) - asked == 2, "it is asked twice, and no more");
   server_set(&srv.dead, 0);
}

/* @data: the number of lookups to give up at */
static bool given_up(void *data)
{
   return server_get(&srv.lookups) >= *(int*)data;
}

/* The presence of the save, given up once it was asked for @tries times */
static int presence_given_up(int tries)
{
   vfs_cancel_t scope;
   int ret;
   int at          = server_get(&srv.lookups) + tries;
   scope.cancelled = given_up;
   scope.userdata  = &at;
   nfs_cancel_scope(&scope);
   ret             = path_presence(SAVE_URL);
   nfs_cancel_scope(NULL);
   return ret;
}

/* As when a game is started while its save is asked for in the background */
static void test_presence_given_up(void)
{
   const char *name = "presence given up on a silent server";
   int asked;
   only_connection_dead(name, EVERY_CONN);
   asked = server_get(&srv.lookups);
   CHECK(presence_given_up(1) == -1, "it is not known");
   CHECK(server_get(&srv.lookups) - asked == 1, "it is not asked again");
   CHECK(presence_given_up(1) == -1 && !path_is_unanswered(SAVE_URL),
         "that is not the server's silence");
   /* Each of these waited once before that */
   CHECK(presence_given_up(2) == -1 && presence_given_up(2) == -1,
         "nor is it known when the second try is given up");
   CHECK(path_is_unanswered(SAVE_URL), "but the first had no answer in time");
   server_set(&srv.dead, 0);
}

/* As when more states are kept than wanted: the folder is listed, and one
 * of those in it is deleted by its name. A state of that name in the one
 * there now must not go for what was in the one moved away. */
static void list_and_delete(const char *name)
{
   char url[128];
   struct RDIR *dir;
   url[0] = '\0';
   server_set(&srv.listed, 0);
   server_set(&srv.removed_in, 0);
   CHECK((dir = retro_opendir(DIR_URL)) != NULL, "list the folder");
   if (!dir)
      return;
   while (retro_readdir(dir))
      snprintf(url, sizeof(url), "%s/%s", DIR_URL, retro_dirent_get_name(dir));
   CHECK(!retro_dirent_error(dir), "all of it");
   retro_closedir(dir);
   CHECK(string_is_equal(url, DIR_URL "/" STATE), "a state is in it");
   CHECK(server_get(&srv.listed) == FH_NEW_DIR, "it is the one there now that is listed");
   CHECK(filestream_delete(url) == 0, "delete the state");
   CHECK(server_get(&srv.removed_in) == FH_NEW_DIR, "and that it is deleted in");
}

static void test_listing(void)
{
   const char *name = "list a moved folder";
   stale_connections(name, 0);
   list_and_delete(name);
}

/* A listing looks up the folders on its way, each once, and none more
 * while it is read. */
static void test_nested_listing(void)
{
   const char *name = "list a folder in a folder";
   struct RDIR *dir, *sub;
   int asked;
   stale_connections(name, 0);
   asked = server_get(&srv.lookups);
   CHECK((dir = retro_opendir(DIR_URL)) != NULL, "list the outer one");
   CHECK((sub = retro_opendir(DIR_URL "/sub")) != NULL, "and the inner one");
   if (sub)
   {
      CHECK(retro_readdir(sub), "read it");
      CHECK(server_get(&srv.listed) == FH_NEW_SUBDIR, "which it is");
      retro_closedir(sub);
   }
   if (dir)
   {
      CHECK(retro_readdir(dir) && !retro_readdir(dir), "go on with the outer one");
      CHECK(server_get(&srv.listed) == FH_NEW_DIR, "which that is");
      retro_closedir(dir);
   }
   CHECK(server_get(&srv.lookups) - asked <= 1 + 2, "no folder is looked up twice for a listing");
}

/* An open to write is not asked again: that would be another timeout to
 * wait for, in the middle of a save. */
static void test_dead_connection_write(void)
{
   const char *name = "open to write on a dead connection";
   RFILE *f;
   int    asked;
   configure(2, 0);
   CHECK(path_is_valid(SAVE_URL), "the connection works");
   server_set(&srv.dead, server_get(&srv.save_conn));
   asked = server_get(&srv.lookups);
   f     = filestream_open(SAVE_URL, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(!f, "is refused");
   CHECK(server_get(&srv.lookups) - asked == 1, "it is asked once");
   if (f)
      filestream_close(f);
   server_set(&srv.dead, 0);
}

#ifdef HAVE_THREADS
/* The connection that knows where the folder is now is busy, and it is
 * listed over another. */
static void test_listing_other_connection(void)
{
   const char *name = "probe and list apart";
   int probed;
   stale_connections(name, 0);
   CHECK(path_presence(SAVE_URL) == 1, "the save is present");
   probed = server_get(&srv.save_conn);
   CHECK(hold_begin(), "keep the connection of the probe busy");
   list_and_delete(name);
   CHECK(server_get(&srv.list_conn) != probed, "over another connection");
   hold_end();
}

/* The presence of the save is asked over one connection, and the save is
 * opened over another. */
static void test_other_connection(unsigned readahead)
{
   const char *name = readahead ? "probe and open apart, read-ahead on"
                                : "probe and open apart, read-ahead off";
   RFILE *f;
   int    probed;
   stale_connections(name, readahead);
   CHECK(path_presence(SAVE_URL) == 1, "the save is present");
   probed = server_get(&srv.save_conn);
   CHECK(hold_begin(), "keep the connection of the probe busy");
   CHECK((f = open_save()) != NULL, "open");
   CHECK(server_get(&srv.save_conn) != probed, "over another connection");
   if (f)
   {
      check_file(name, f);
      filestream_close(f);
   }
   hold_end();
}

/* The save is found present over a live connection, and opened over the
 * one that went dead. */
static void test_dead_connection_probed(void)
{
   const char *name = "open on a dead connection after a probe";
   RFILE *f;
   int    probed;
   stale_connections(name, 0);
   CHECK(path_presence(SAVE_URL) == 1, "the save is present");
   probed = server_get(&srv.save_conn);
   CHECK(hold_begin(), "keep the connection of the probe busy");
   CHECK(path_is_valid(SAVE_URL), "the other one works");
   CHECK(server_get(&srv.save_conn) != probed, "and is another");
   slock_lock(srv.lock);
   srv.on_open = hold_end;
   slock_unlock(srv.lock);
   f = open_on_dead_connection(name);
   CHECK(hold_ended(), "the dead connection was asked");
   if (f)
   {
      check_file(name, f);
      filestream_close(f);
   }
}

/* The connection that knew the moved folder comes free while the save is
 * opened over the other one, and read-ahead takes it. */
static void test_stale_readahead(void)
{
   const char *name = "read-ahead on another connection";
   const uint8_t *data;
   int64_t got;
   bool    ok;
   RFILE  *f;
   /* Two windows hold the save. Were it longer, the open's seek to its
    * end and back could have read-ahead fetch the first window twice, and
    * then ask for no other. */
   stale_connections(name, 2);
   CHECK(hold_begin(), "keep one connection busy");
   CHECK(path_presence(SAVE_URL) == 1, "the save is present");
   slock_lock(srv.lock);
   srv.on_open = hold_end;
   slock_unlock(srv.lock);
   f = open_save();
   CHECK(hold_ended(), "the save's name was looked up");
   CHECK(f != NULL, "open");
   if (!f)
      return;
   /* it has its first window ready by the time it asks for the next */
   slock_lock(srv.lock);
   ok = wait_for(&srv.read_on);
   slock_unlock(srv.lock);
   CHECK(ok, "read-ahead goes on to its next window");
   /* what read-ahead has, and nothing the stream reads itself */
   got = retro_vfs_file_view_nfs(filestream_get_vfs_handle(f), OLD_LEN, &data);
   CHECK(server_get(&srv.read_conn) != server_get(&srv.open_conn), "over another connection");
   CHECK(all_new(data, got, 2048), "and it is the new save");
   check_file(name, f);
   filestream_close(f);
}

static void refuse_more(void)
{
   server_set(&srv.refuse, 1);
   configure(1, 64);
}

/* The connection the save was opened over is closed for new settings, and
 * the server takes no other: the save is read without read-ahead. */
static void test_no_readahead_connection(void)
{
   const char *name = "no connection for read-ahead";
   RFILE *f;
   stale_connections(name, 64);
   CHECK(hold_begin(), "keep one connection busy");
   slock_lock(srv.lock);
   srv.on_open = refuse_more;
   slock_unlock(srv.lock);
   CHECK((f = open_save()) != NULL, "open");
   server_set(&srv.refuse, 0);
   hold_end();
   if (!f)
      return;
   CHECK(!filestream_get_vfs_handle(f)->nfs_prefetch, "there is no read-ahead");
   check_file(name, f);
   filestream_close(f);
}

/* Read-ahead's own reads fail: the save is read past it. */
static void test_failed_readahead(void)
{
   const char *name = "read-ahead fails";
   bool   ok;
   RFILE *f;
   stale_connections(name, 64);
   server_set(&srv.break_reads, 1);
   CHECK((f = open_save()) != NULL, "open");
   if (f)
   {
      slock_lock(srv.lock);
      ok = wait_for(&srv.broken);
      slock_unlock(srv.lock);
      CHECK(ok, "read-ahead was refused a read");
      check_file(name, f);
      filestream_close(f);
   }
   slock_lock(srv.lock);
   srv.break_reads = 0;
   srv.broken      = 0;
   slock_unlock(srv.lock);
}
#endif

int main(void)
{
   const char *name = "at the end";
   unsigned i;
   network_init();
   if (!server_start())
   {
      printf("[FAIL] no server\n");
      return 1;
   }
   for (i = 0; i < 2; i++)
      test_same_connection(i * 64);
   test_dead_connection();
   test_dead_connection_write();
   test_dead_connection_presence();
   test_dead_connection_load();
   test_silent_server_presence();
   test_presence_given_up();
   test_listing();
   test_nested_listing();
#ifdef HAVE_THREADS
   for (i = 0; i < 2; i++)
      test_other_connection(i * 64);
   test_listing_other_connection();
   test_dead_connection_probed();
   test_stale_readahead();
   test_no_readahead_connection();
   test_failed_readahead();
#endif
   nfs_shutdown();
   server_stop();
   CHECK(!srv.changes, "nothing on the server was to be changed");
   if (!failures)
      printf("[pass] nfs_moved_folder_test\n");
   return failures;
}
