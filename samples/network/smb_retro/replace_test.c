/* A save on a share, written as RetroArch writes one: to a temporary
 * beside it, which is then renamed over it. First on a good connection,
 * then with the connection cut at every request of the write in turn,
 * before the server sees it and after it has done it, and with the
 * server back at once or gone, and last with a server that goes silent
 * there. Whatever the write returns, the save holds all of the old or
 * all of the new contents.
 *
 * Usage, smb://: replace_test <server> <share> <user> <password> <workgroup>
 *        nfs://: replace_test <server> <export> <nfs port> <mount port> [version]
 * Exit status is 0 when all of it holds. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <file/file_path.h>
#include <net/net_compat.h>
#include <net/net_socket.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>
#ifdef HAVE_NFSCLIENT
#include "../../../libretro-common/vfs/vfs_implementation_nfs.h"
#else
#include "../../../libretro-common/vfs/vfs_implementation_smb.h"
#endif

#define OLD_BYTE 0x11
#define NEW_BYTE 0x22

#define CHECK(c, what) do { if (!(c)) { \
   fprintf(stderr, "FAIL: %s (line %d)\n", what, __LINE__); return 1; } } while (0)

/* ---- the relay ---------------------------------------------------- */

struct relay
{
   sthread_t *thread;
   uint8_t   *buf;
   size_t     cap;
   retro_atomic_int_t quit;
   int        listener;
   unsigned   cut_at;      /* the request to cut the connection at */
   bool       after;       /* only once the server has answered it */
   bool       gone;        /* and take no connection from then on */
   bool       silent;      /* or take them, and answer none */
   unsigned   redials;     /* connections made after that */
   unsigned   asked;       /* requests made on the cut one after that */
   retro_atomic_int_t cut; /* it came to that */
   retro_atomic_int_t client;
};

static const char *server;
static const char *relay_host;
static uint16_t    server_port;
static uint16_t    relay_port;

static int dial(const char *host, uint16_t port, bool listener)
{
   struct addrinfo *addr = NULL;
   int fd  = socket_init((void**)&addr, port, host, SOCKET_TYPE_STREAM, AF_INET);
   bool ok = fd >= 0 && addr && (listener
         ? socket_bind(fd, addr) && listen(fd, 8) == 0
         : socket_connect(fd, addr) == 0);
   if (addr)
      freeaddrinfo_retro(addr);
   if (ok)
      return fd;
   if (fd >= 0)
      socket_close(fd);
   return -1;
}

/* One frame from @fd into r->buf, 0 at the end of the connection.
 * *@last: it ends a message. */
static size_t relay_take(struct relay *r, int fd, bool *last)
{
   uint8_t head[4];
   size_t  len;
   if (!socket_receive_all_blocking(fd, head, 4))
      return 0;
#ifdef HAVE_NFSCLIENT
   *last = (head[0] & 0x80) != 0;
   len   = (size_t)(head[0] & 0x7f) << 24;
#else
   *last = true;
   len   = 0;
#endif
   len  |= ((size_t)head[1] << 16) | ((size_t)head[2] << 8) | head[3];
   if (len + 4 > r->cap)
   {
      uint8_t *grown = (uint8_t*)realloc(r->buf, len + 4);
      if (!grown)
         return 0;
      r->buf = grown;
      r->cap = len + 4;
   }
   memcpy(r->buf, head, 4);
   return socket_receive_all_blocking(fd, r->buf + 4, len) ? len + 4 : 0;
}

/* No answer until the client hangs up; how much it asked for */
static unsigned relay_ignore(struct relay *r, int client)
{
   bool last;
   unsigned n = 0;
   while (relay_take(r, client, &last))
      n++;
   return n;
}

static bool relay_has_cut(struct relay *r)
{
   return retro_atomic_load_acquire_int(&r->cut) != 0;
}

/* Carries one connection until an end of it closes, or the cut. */
static void relay_carry(struct relay *r, int client, int up, unsigned *seen)
{
   for (;;)
   {
      size_t len;
      bool   last;
      fd_set fds;
      FD_ZERO(&fds);
      FD_SET(client, &fds);
      FD_SET(up, &fds);
      if (socket_select((client > up ? client : up) + 1, &fds, NULL, NULL, NULL) <= 0)
         return;
      if (FD_ISSET(up, &fds))
      {
         if (     !(len = relay_take(r, up, &last))
               || !socket_send_all_blocking(client, r->buf, len, true))
            return;
         continue;
      }
      if (!(len = relay_take(r, client, &last)))
         return;
      if (last && ++*seen == r->cut_at)
      {
         retro_atomic_store_release_int(&r->cut, 1);
         if (r->silent)
            r->asked = relay_ignore(r, client);
         if (r->after && socket_send_all_blocking(up, r->buf, len, true))
            do
               len = relay_take(r, up, &last);
            while (len && !last);
         return;
      }
      if (!socket_send_all_blocking(up, r->buf, len, true))
         return;
   }
}

static void relay_run(void *data)
{
   struct relay *r = (struct relay*)data;
   unsigned seen   = 0;
   bool ended      = false;
   while (!ended)
   {
      int up;
      bool mute;
      int client = (int)accept(r->listener, NULL, NULL);
      if (client < 0)
         break;
      mute = r->silent && relay_has_cut(r);
      /* The one relay_stop() makes asks for nothing */
      if (mute && relay_ignore(r, client))
         r->redials++;
      else if (retro_atomic_load_acquire_int(&r->quit))
      {
         socket_close(client);
         break;
      }
      else if (!mute && (up = dial(server, server_port, false)) >= 0)
      {
         retro_atomic_store_release_int(&r->client, client);
         relay_carry(r, client, up, &seen);
         socket_close(up);
      }
      /* The listener first: no way back once the client sees its end */
      if ((ended = r->gone && relay_has_cut(r)))
         socket_close(r->listener);
      socket_close(client);
   }
   if (!ended)
      socket_close(r->listener);
}

static bool relay_start(struct relay *r, unsigned cut_at, bool after,
      bool gone, bool silent)
{
   memset(r, 0, sizeof(*r));
   retro_atomic_int_init(&r->quit, 0);
   retro_atomic_int_init(&r->cut, 0);
   retro_atomic_int_init(&r->client, -1);
   r->cut_at = cut_at;
   r->after  = after;
   r->gone   = gone;
   r->silent = silent;
   if ((r->listener = dial(relay_host, relay_port, true)) < 0)
      return false;
   if ((r->thread = sthread_create(relay_run, r)))
      return true;
   socket_close(r->listener);
   return false;
}

/* Ends the connection it carries, on which nothing is asked just now */
static void relay_hang_up(struct relay *r)
{
   shutdown(retro_atomic_load_acquire_int(&r->client), 2);
}

/* The client's connections are closed by now. */
static void relay_stop(struct relay *r)
{
   int fd;
   retro_atomic_store_release_int(&r->quit, 1);
   /* a connection ends its accept(); refused when it has gone */
   if ((fd = dial(relay_host, relay_port, false)) >= 0)
      shutdown(fd, 2);
   sthread_join(r->thread);
   if (fd >= 0)
      socket_close(fd);
   free(r->buf);
}

/* ---- the share ---------------------------------------------------- */

static char **args;
static int    nargs;
static unsigned share_timeout = 5;
/* The lengths of the two saves */
static size_t old_len;
static size_t new_len;
/* What replacing the save takes, as last counted */
static unsigned requests;

/* The share, straight or through the relay, named in the settings or
 * by each URL; every connection is a new one. */
static bool share_setup(bool relayed, bool in_url)
{
#ifdef HAVE_NFSCLIENT
   struct nfs_settings cfg;
   nfs_shutdown();
   memset(&cfg, 0, sizeof(cfg));
   cfg.server_address = args[1];
   cfg.export_path    = in_url ? "" : args[2];
   cfg.timeout        = share_timeout;
   cfg.num_contexts   = 2;
   cfg.nfs_port       = relayed ? relay_port : server_port;
   cfg.mount_port     = (unsigned)atoi(args[4]);
   cfg.version        = nargs > 5 ? (unsigned)atoi(args[5]) : 3;
   return nfs_init_cfg(&cfg);
#else
   struct smb_settings cfg;
   smb_shutdown();
   memset(&cfg, 0, sizeof(cfg));
   cfg.server_address = relayed ? relay_host : args[1];
   cfg.share          = in_url ? "" : args[2];
   cfg.username       = args[3];
   cfg.password       = args[4];
   cfg.workgroup      = args[5];
   cfg.timeout        = share_timeout;
   cfg.num_contexts   = 2;
   cfg.auth_mode      = RETRO_SMB2_SEC_NTLMSSP;
   return smb_init_cfg(&cfg);
#endif
}

static void share_teardown(void)
{
#ifdef HAVE_NFSCLIENT
   nfs_shutdown();
   nfs_init_cfg(NULL);
#else
   smb_shutdown();
   smb_init_cfg(NULL);
#endif
}

static void share_url(char *s, size_t len, bool in_url, const char *name)
{
#ifdef HAVE_NFSCLIENT
   snprintf(s, len, "nfs://%s%s/%s", args[1], in_url ? args[2] : "", name);
#else
   (void)in_url;
   snprintf(s, len, "smb://%s/%s/%s", args[1], args[2], name);
#endif
}

static bool put(const char *path, int byte, size_t len)
{
   uint8_t *data = (uint8_t*)malloc(len);
   bool     ok   = false;
   if (data)
   {
      memset(data, byte, len);
      ok = filestream_write_file_atomic(path, data, (int64_t)len);
   }
   free(data);
   return ok;
}

static bool holds(const char *path, int byte, size_t len)
{
   void   *buf  = NULL;
   int64_t got  = 0;
   bool    same = filestream_read_file(path, &buf, &got) && got == (int64_t)len;
   size_t  i;
   for (i = 0; same && i < len; i++)
      same = ((uint8_t*)buf)[i] == byte;
   free(buf);
   return same;
}

/* A server lets go of a cut connection's files in its own time */
static bool gets_missing(const char *path)
{
   unsigned i;
   for (i = 0; i < 100; i++)
   {
      if (path_presence(path) == 0)
         return true;
      retro_sleep(50);
   }
   return false;
}

static int on_a_good_connection(bool in_url)
{
   static const char local[] = "replace_test.local";
   char save[600], temp[610], old[610], other[700];
#ifdef HAVE_RETROSMB
   char big[1700];
   size_t _len;
   unsigned i;
#endif

   CHECK(share_setup(false, in_url), "settings");
   share_url(save, sizeof(save), in_url, "replace.srm");
   snprintf(temp, sizeof(temp), "%s.tmp", save);
   snprintf(old,  sizeof(old),  "%s.prev", save);
   filestream_delete(save);
   filestream_delete(temp);
   /* perhaps the only copy an earlier replace left */
   CHECK(put(old, OLD_BYTE, old_len), "write a file named .prev");

   CHECK(path_presence(save) == 0, "a missing save is told as missing");
   CHECK(put(save, OLD_BYTE, old_len), "write a first save");
   CHECK(path_presence(save) == 1 && holds(save, OLD_BYTE, old_len), "read it back");
   CHECK(put(save, NEW_BYTE, new_len), "replace it");
   CHECK(holds(save, NEW_BYTE, new_len), "read the new one back");
   CHECK(path_presence(temp) == 0, "no temporary is left");

   CHECK(holds(old, OLD_BYTE, old_len), "the .prev one is kept");
   CHECK(filestream_delete(old) == 0, "delete it");
   snprintf(old, sizeof(old), "%s.2.prev", save);
   CHECK(path_presence(old) == 0, "nothing set aside is left");

   CHECK(filestream_rename(temp, save) != 0, "a missing source is refused");
   CHECK(holds(save, NEW_BYTE, new_len), "and the destination kept");

   /* off the share, onto it, and to another server */
   CHECK(put(local, OLD_BYTE, old_len), "write a local file");
   CHECK(filestream_rename(save, local) != 0
         && filestream_rename(local, save) != 0, "a rename leaves no share");
   CHECK(holds(local, OLD_BYTE, old_len), "the local file is kept");
   filestream_delete(local);
#ifdef HAVE_NFSCLIENT
   snprintf(other, sizeof(other), "nfs://other.invalid%s/replace.srm", in_url ? args[2] : "");
#else
   snprintf(other, sizeof(other), "smb://other.invalid/%s/replace.srm", args[2]);
#endif
   CHECK(filestream_rename(save, other) != 0, "another server is refused");
#ifdef HAVE_NFSCLIENT
   snprintf(other, sizeof(other), "nfs://%s/elsewhere/replace.srm", args[1]);
#else
   snprintf(other, sizeof(other), "smb://%s/elsewhere/replace.srm", args[1]);
#endif
   CHECK(filestream_rename(save, other) != 0, "another share is refused");
   CHECK(holds(save, NEW_BYTE, new_len), "the save is kept");

   CHECK(filestream_delete(save) == 0 && path_presence(save) == 0, "delete it");
   CHECK(filestream_delete(save) != 0, "deleting it twice fails");
#ifdef HAVE_RETROSMB
   /* Longer than the client's requests hold: cut, it is another name */
   share_url(big, sizeof(big), in_url, "");
   _len = strlen(big);
   for (i = 0; i < 1025; i++)
      big[_len + i] = i % 8 == 7 ? '/' : 'a';
   big[_len + i] = '\0';
   CHECK(path_presence(big) < 0, "a path that is too long is not looked for");
#endif
   printf("ok:   saves replaced and deleted, %s named by the %s\n",
#ifdef HAVE_NFSCLIENT
         "export",
#else
         "share",
#endif
         in_url ? "URL" : "settings");
   return 0;
}

/* The connection closes while nothing is asked, as a server closes one
 * that is idle: what comes next is done on a new one. Asked for before
 * word of the close has come, it fails, and changes nothing. */
static int with_an_idle_end(void)
{
   struct relay r;
   unsigned i, renames;
   bool done;
   char save[600], temp[610];

   share_url(save, sizeof(save), false, "replace.srm");
   snprintf(temp, sizeof(temp), "%s.new", save);

   CHECK(share_setup(true, false), "settings for the relay");
   CHECK(relay_start(&r, 0, false, false, false), "relay");
   for (i = 0, done = false; !done; i++)
   {
      CHECK(i < 20, "rename once the connection closed");
      CHECK(put(save, OLD_BYTE, old_len), "write the old save");
      CHECK(put(temp, NEW_BYTE, new_len), "write the new one beside it");
      relay_hang_up(&r);
      done = filestream_rename(temp, save) == 0;
      CHECK(done ? holds(save, NEW_BYTE, new_len) : holds(save, OLD_BYTE, old_len),
            "read back the one it is told to be");
   }
   renames = i;
   for (i = 0, done = false; !done; i++)
   {
      CHECK(i < 20, "delete once the connection closed");
      CHECK(put(save, NEW_BYTE, new_len), "write a save to delete");
      relay_hang_up(&r);
      done = filestream_delete(save) == 0;
      CHECK(path_presence(save) == (done ? 0 : 1), "it is gone if told to be");
   }
   CHECK(share_setup(false, false), "settings");
   relay_stop(&r);
   CHECK(path_presence(save) == 0 && path_presence(temp) == 0, "nothing is left");
   printf("ok:   a save replaced and deleted after its connection closed,"
         " at try %u and %u\n", renames, i);
   return 0;
}

static int with_a_cut(bool after, bool gone)
{
   struct relay r;
   unsigned n;
   unsigned written = 0, kept = 0, unsaid = 0, aside = 0;
   char save[600], temp[610], old[610];

   share_url(save, sizeof(save), false, "replace.srm");
   snprintf(temp, sizeof(temp), "%s.tmp", save);
   snprintf(old,  sizeof(old),  "%s.prev", save);

   for (n = 1; ; n++)
   {
      bool ok, is_new;
      CHECK(share_setup(false, false), "settings");
      filestream_delete(temp);
      filestream_delete(old);
      CHECK(put(save, OLD_BYTE, old_len), "write the old save");

      CHECK(share_setup(true, false), "settings for the relay");
      CHECK(relay_start(&r, n, after, gone, false), "relay");
      ok = put(save, NEW_BYTE, new_len);
      if (gone && relay_has_cut(&r))
         CHECK(path_presence(save) < 0, "a server that is gone says nothing");
      CHECK(share_setup(false, false), "settings");
      relay_stop(&r);

      is_new = holds(save, NEW_BYTE, new_len);
      if (ok)
         CHECK(is_new, "a write that succeeded is there");
#ifndef HAVE_RETROSMB
#ifdef HAVE_SMBCLIENT
      else if (!is_new && path_presence(save) == 0)
      {
         /* libsmb2 cannot replace in one step */
         CHECK(gone && holds(old, OLD_BYTE, old_len), "the old save is set aside");
         aside++;
         continue;
      }
#endif
#endif
      else
         CHECK(is_new || holds(save, OLD_BYTE, old_len), "the old or the new save is whole");
      /* When the answer to its opening is lost, an empty one stays until
       * the next write */
      if (!gone)
         CHECK(gets_missing(temp) || (!ok && holds(temp, 0, 0)),
               "no temporary is left on a server that is back");
      if (!gone)
         CHECK(path_presence(old) == 0, "nothing set aside is left");
      if (!relay_has_cut(&r))
         break;
      if (ok)
         written++;
      else if (is_new)
         unsaid++;
      else
         kept++;
   }
   /* the answer to the rename is one of those lost */
   if (after && gone)
      CHECK(unsaid > 0, "a rename was done and its answer lost");
   requests = n - 1;
   filestream_delete(temp);
   filestream_delete(old);
   CHECK(filestream_delete(save) == 0, "delete the save");
   printf("ok:   cut at each of %u requests, %s, server %s: %u new, %u old,"
         " %u new but told as failed, %u set aside\n", requests,
         after ? "answer lost" : "request lost", gone ? "gone" : "back",
         written, kept, unsaid, aside);
   return 0;
}

/* A server that goes silent at each request of the write in turn, or at
 * each of the @last ones: from the end of the temporary on, the write
 * waits for it once. */
static int with_a_silence(unsigned last)
{
   struct relay r;
   unsigned n;
   unsigned once = 0;
#if !defined(HAVE_RETROSMB) && !defined(HAVE_NFSCLIENT)
   unsigned again = 0;
#endif
   bool cut      = true;
   char save[600], temp[610], old[610];

   share_url(save, sizeof(save), false, "replace.srm");
   snprintf(temp, sizeof(temp), "%s.tmp", save);
   snprintf(old,  sizeof(old),  "%s.prev", save);

   for (n = requests > last ? requests - last + 1 : 1; cut; n++)
   {
      bool ok, whole;
      share_timeout = 5;
      CHECK(share_setup(false, false), "settings");
      filestream_delete(temp);
      filestream_delete(old);
      CHECK(put(save, OLD_BYTE, old_len), "write the old save");

      share_timeout = 1;
      CHECK(share_setup(true, false), "settings for the relay");
      CHECK(relay_start(&r, n, false, false, true), "relay");
      ok       = put(save, NEW_BYTE, new_len);
      share_timeout = 5;
      CHECK(share_setup(false, false), "settings");
      relay_stop(&r);
      cut      = relay_has_cut(&r);

      whole    = holds(temp, NEW_BYTE, new_len);
#ifndef HAVE_RETROSMB
#ifdef HAVE_SMBCLIENT
      /* libsmb2 cannot replace in one step, and dials again to put the
       * old save back */
      if (!ok && path_presence(save) == 0)
      {
         CHECK(holds(old, OLD_BYTE, old_len), "the old save is set aside");
         continue;
      }
#endif
#endif
      CHECK(holds(save, OLD_BYTE, old_len) || holds(save, NEW_BYTE, new_len),
            "the old or the new save is whole");
      CHECK(ok || cut, "a write nothing stopped succeeds");
      if (cut && whole)
      {
#if defined(HAVE_RETROSMB) || defined(HAVE_NFSCLIENT)
         CHECK(!r.redials, "a silent server is not dialled again");
         CHECK(!r.asked, "nor asked for more");
#else
         /* libsmb2 has to see whether the old save was moved aside */
         if (r.redials)
            again++;
         CHECK(again <= 1, "a silent server is dialled again once at most");
#endif
         once++;
      }
   }
   CHECK(once > 0, "the server went silent with the temporary whole");
   filestream_delete(temp);
   filestream_delete(old);
   CHECK(filestream_delete(save) == 0, "delete the save");
   printf("ok:   silent at the last %u of %u requests, %u of them waited for once\n",
         requests < last ? requests : last, requests, once);
   return 0;
}

#ifdef HAVE_RETROSMB
/* A server that goes silent in a read of several requests: the next try
 * is on a new connection, and nothing is asked on the old one first. */
static int with_a_silent_read(void)
{
   struct relay r;
   unsigned n;
   bool cut = true, kept = true;
   char save[600];

   share_url(save, sizeof(save), false, "replace.srm");
   CHECK(share_setup(false, false), "settings");
   CHECK(put(save, OLD_BYTE, old_len), "write a save");
   for (n = 1; cut; n++)
   {
      share_timeout = 1;
      CHECK(share_setup(true, false), "settings for the relay");
      CHECK(relay_start(&r, n, false, false, true), "relay");
      holds(save, OLD_BYTE, old_len);
      share_timeout = 5;
      CHECK(share_setup(false, false), "settings");
      relay_stop(&r);
      cut = relay_has_cut(&r);
      /* The last read counts: others were sent right behind the earlier */
      if (cut && r.redials)
         kept = r.asked != 0;
   }
   CHECK(!kept, "a silent connection is not asked again");
   CHECK(filestream_delete(save) == 0, "delete the save");
   printf("ok:   silent in a read, and not asked again\n");
   return 0;
}
#endif

int main(int argc, char **argv)
{
   int i, size;
   if (argc < (int)
#ifdef HAVE_NFSCLIENT
         5
#else
         6
#endif
         )
      return 2;
   args  = argv;
   nargs = argc;
   network_init();
   server = argv[1];
#ifdef HAVE_NFSCLIENT
   server_port = (uint16_t)atoi(argv[3]);
   relay_port  = (uint16_t)(server_port + 1);
   relay_host  = argv[1];
#else
   /* The port is fixed: another address of the loopback */
   server_port = 445;
   relay_port  = 445;
   relay_host  = "127.0.0.2";
#endif
   for (size = 0; size < 2; size++)
   {
      /* The second one takes several requests to write */
      old_len = size ? 5000000 : 5000;
      new_len = size ? 3000000 : 3000;
      printf("saves of %u and %u bytes\n", (unsigned)old_len, (unsigned)new_len);
      for (i = 0; i < 2; i++)
         if (on_a_good_connection(i != 0))
            return 1;
      if (with_an_idle_end())
         return 1;
      for (i = 0; i < 4; i++)
         if (with_a_cut((i & 1) != 0, (i & 2) != 0))
            return 1;
      /* Each takes seconds */
      if (with_a_silence(size ? 5 : 100))
         return 1;
#ifdef HAVE_RETROSMB
      if (size && with_a_silent_read())
         return 1;
#endif
   }
   share_teardown();
   return 0;
}
