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
#include <compat/strl.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <net/net_compat.h>
#include <net/net_socket.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>
#ifdef HAVE_NFSCLIENT
#include <net/net_nfs3.h>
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
   unsigned   asked;       /* requests made on the cut one after that */
   retro_atomic_int_t cut; /* it came to that */
   retro_atomic_int_t client;
   retro_atomic_int_t accepts;
   retro_atomic_int_t redials; /* connections made after that */
};

#define REDIALS(r) ((unsigned)retro_atomic_load_acquire_int(&(r).redials))

static const char *server;
static const char *relay_host;
static uint16_t    server_port;
static uint16_t    relay_port;
#ifdef HAVE_NFSCLIENT
/* with_one_port()'s: whether to call the server from one port, which it
 * is once known, and the id of the first request passed on */
static bool        one_port;
static uint16_t    one_port_nr;
static uint32_t    first_id;
/* A silent relay answers the connections made after the one it cut */
static bool        silent_once;
#else
#define silent_once false
#endif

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

#ifdef HAVE_NFSCLIENT
/* The port a client gets by chance, or from a system that hands them out
 * in the same order after each start */
static int dial_from_one_port(void)
{
   struct addrinfo *addr = NULL;
   struct sockaddr_in from;
   struct linger hard;
   socklen_t len = sizeof(from);
   int on = 1;
   int fd = socket_init((void**)&addr, server_port, server, SOCKET_TYPE_STREAM, AF_INET);
   bool ok = fd >= 0 && addr;
   /* gone at once when closed, and the port free again */
   hard.l_onoff  = 1;
   hard.l_linger = 0;
   memset(&from, 0, sizeof(from));
   from.sin_family = AF_INET;
   from.sin_port   = htons(one_port_nr);
   ok = ok
      && setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof(on)) == 0
      && setsockopt(fd, SOL_SOCKET, SO_LINGER, (const char*)&hard, sizeof(hard)) == 0
      && bind(fd, (struct sockaddr*)&from, sizeof(from)) == 0
      && socket_connect(fd, addr) == 0
      && getsockname(fd, (struct sockaddr*)&from, &len) == 0;
   if (addr)
      freeaddrinfo_retro(addr);
   if (ok)
   {
      one_port_nr = ntohs(from.sin_port);
      return fd;
   }
   if (fd >= 0)
      socket_close(fd);
   return -1;
}
#endif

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
#ifdef HAVE_NFSCLIENT
      if (!*seen)
         first_id = ((uint32_t)r->buf[4] << 24) | ((uint32_t)r->buf[5] << 16)
            | ((uint32_t)r->buf[6] << 8) | r->buf[7];
#endif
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
      mute = r->silent && !silent_once && relay_has_cut(r);
      /* The one relay_stop() makes asks for nothing */
      if (mute && relay_ignore(r, client))
         retro_atomic_fetch_add_int(&r->redials, 1);
      else if (retro_atomic_load_acquire_int(&r->quit))
      {
         socket_close(client);
         break;
      }
#ifdef HAVE_NFSCLIENT
      else if (!mute && (up = one_port ? dial_from_one_port()
            : dial(server, server_port, false)) >= 0)
#else
      else if (!mute && (up = dial(server, server_port, false)) >= 0)
#endif
      {
         retro_atomic_store_release_int(&r->client, client);
         retro_atomic_store_release_int(&r->accepts,
               retro_atomic_load_acquire_int(&r->accepts) + 1);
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
   retro_atomic_int_init(&r->accepts, 0);
   retro_atomic_int_init(&r->redials, 0);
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

   /* folders, as saves sorted by content and core have them */
   share_url(other, sizeof(other), in_url, "sorted/Core Name");
   CHECK(path_mkdir(other) && path_is_directory(other), "make a folder in a folder");
   CHECK(path_mkdir(other), "one that is there is as good");
   CHECK(retro_vfs_mkdir_impl(other) == -2, "and is told as there");
   share_url(save, sizeof(save), in_url, "sorted/Core Name/replace.srm");
   CHECK(put(save, NEW_BYTE, new_len) && holds(save, NEW_BYTE, new_len), "write a save in it");
   CHECK(!path_rmdir(other) && holds(save, NEW_BYTE, new_len), "a folder with a save stays");
   CHECK(retro_vfs_mkdir_impl(save) != 0 && holds(save, NEW_BYTE, new_len),
         "no folder takes a save's place");
   CHECK(filestream_delete(save) == 0, "delete that save");
   strlcat(other, "/", sizeof(other));
   CHECK(path_rmdir(other) && !path_is_directory(other), "remove the folder");
   share_url(other, sizeof(other), in_url, "sorted");
   CHECK(path_rmdir(other) && path_presence(other) == 0, "and the one it was in");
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
      /* On a connection that is there already, as in a game: one that
       * is lost while it is made is not made again for the same call */
      if (!gone)
         path_presence(save);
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
      if (!gone)
         CHECK(ok, "one cut is got over: written, and told as written");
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
   if (gone)
      requests = n - 1;
   filestream_delete(temp);
   filestream_delete(old);
   CHECK(filestream_delete(save) == 0, "delete the save");
   printf("ok:   cut at each of %u requests, %s, server %s: %u new, %u old,"
         " %u new but told as failed, %u set aside\n", n - 1,
         after ? "answer lost" : "request lost", gone ? "gone" : "back",
         written, kept, unsaid, aside);
   return 0;
}

#ifdef HAVE_NFSCLIENT
#define THEIR_BYTE 0x33
#define THEIR_LEN  100

/* Another computer */
static struct rnfs_ctx *their_client(void)
{
   struct rnfs_ctx *c = rnfs_new();
   if (!c)
      return NULL;
   rnfs_set_timeout(c, share_timeout);
   rnfs_set_version(c, nargs > 5 ? (unsigned)atoi(args[5]) : 3);
   rnfs_set_ports(c, server_port, (uint16_t)atoi(args[4]));
   if (rnfs_connect(c, args[1], args[2]) == 0)
      return c;
   rnfs_free(c);
   return NULL;
}

/* Sessions whose connection comes from the port the last one had: the
 * server is not to take their requests for those of that one. */
static int with_one_port(void)
{
   static const size_t lens[] = { 5000, 3000, 4000, 6000 };
   struct relay r;
   unsigned i;
   uint32_t ids[4];
   char save[600];

   share_url(save, sizeof(save), false, "replace.srm");
   one_port    = true;
   one_port_nr = 0;
   for (i = 0; i < 4; i++)
   {
      bool ok;
      CHECK(share_setup(true, false), "settings for the relay");
      CHECK(relay_start(&r, 0, false, false, false), "relay");
      ok     = put(save, 0x40 + (int)i, lens[i]);
      CHECK(share_setup(false, false), "settings");
      relay_stop(&r);
      ids[i] = first_id;
      CHECK(ok, "write the save from the same port");
      CHECK(holds(save, 0x40 + (int)i, lens[i]), "a save written from the same port is there");
      CHECK(!i || ids[i] != ids[i - 1], "each session starts at an id of its own");
   }
   one_port = false;
   CHECK(filestream_delete(save) == 0, "delete the save");
   printf("ok:   a save in each of %u sessions from one port\n", i);
   return 0;
}
#endif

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

#ifdef HAVE_NFSCLIENT
   /* In a folder, which a rename has to look up */
   struct rnfs_ctx *c = their_client();
   CHECK(c && rnfs_mkdir(c, "silent") == 0, "make the folder");
   share_url(save, sizeof(save), false, "silent/replace.srm");
#else
   share_url(save, sizeof(save), false, "replace.srm");
#endif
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
#ifdef HAVE_NFSCLIENT
      /* The first request is the mount's */
      if (cut && n > 1 && path_presence(temp) == 0)
         CHECK(!REDIALS(r), "a silent server is not dialled again for a create");
#endif
      if (cut && whole)
      {
#if defined(HAVE_RETROSMB) || defined(HAVE_NFSCLIENT)
         CHECK(!REDIALS(r), "a silent server is not dialled again");
         CHECK(!r.asked, "nor asked for more");
#else
         /* libsmb2 has to see whether the old save was moved aside */
         if (REDIALS(r))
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
#ifdef HAVE_NFSCLIENT
   CHECK(rnfs_rmdir(c, "silent") == 0, "remove the folder");
   rnfs_free(c);
#endif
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
      if (cut && REDIALS(r))
         kept = r.asked != 0;
   }
   CHECK(!kept, "a silent connection is not asked again");
   CHECK(filestream_delete(save) == 0, "delete the save");
   printf("ok:   silent in a read, and not asked again\n");
   return 0;
}
#endif

#ifdef HAVE_NFSCLIENT
static bool their_holds(struct rnfs_ctx *c, const char *path, int byte, size_t len)
{
   uint8_t data[512];
   int64_t got;
   size_t  n = 0;
   struct rnfs_file *f = rnfs_open(c, path, RNFS_O_RDONLY);
   if (!f)
      return false;
   while ((got = rnfs_read(c, f, data, sizeof(data))) > 0)
      for (n += (size_t)got; got > 0; got--)
         if (data[got - 1] != byte)
            n = len + 1;
   rnfs_close(c, f);
   return got == 0 && n == len;
}

static bool their_put(struct rnfs_ctx *c, const char *path)
{
   uint8_t data[THEIR_LEN];
   struct rnfs_file *f = rnfs_open(c, path,
         RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
   bool ok;
   if (!f)
      return false;
   memset(data, THEIR_BYTE, sizeof(data));
   ok = rnfs_write(c, f, data, sizeof(data)) == (int64_t)sizeof(data);
   return rnfs_close(c, f) == 0 && ok;
}

/* The folder of the saves is moved away, and a new one has a save of its
 * own and a temporary that a broken write left */
static bool their_move(struct rnfs_ctx *c, const char *away)
{
   return   rnfs_rename(c, "saves", away) == 0
         && rnfs_mkdir(c, "saves") == 0
         && their_put(c, "saves/replace.srm")
         && their_put(c, "saves/replace.srm.tmp");
}

/* While RetroArch's connection stays open: a save it reads, or tells as
 * written or deleted, is the one in the folder of that name. */
static int with_a_moved_folder(void)
{
   static const char * const folders[] = {
      "saves", "saves.one", "saves.two", "saves.three" };
   char save[600], path[64];
   unsigned i;
   struct rnfs_ctx *c = their_client();

   CHECK(c, "another client");
   CHECK(rnfs_mkdir(c, "saves") == 0, "make the folder");
   share_url(save, sizeof(save), false, "saves/replace.srm");
   CHECK(share_setup(false, false), "settings");
   CHECK(put(save, OLD_BYTE, old_len), "write a save in a folder");

   CHECK(their_move(c, "saves.one"), "move the folder");
   CHECK(put(save, NEW_BYTE, new_len), "write once the folder has moved");
   CHECK(their_holds(c, "saves/replace.srm", NEW_BYTE, new_len),
         "it is in the new folder");
   CHECK(their_holds(c, "saves.one/replace.srm", OLD_BYTE, old_len),
         "the save in the moved folder is kept");

   CHECK(their_move(c, "saves.two"), "move that one");
   filestream_delete(save);
   CHECK(their_holds(c, "saves.two/replace.srm", NEW_BYTE, new_len),
         "a delete leaves the moved folder alone");

   CHECK(put(save, OLD_BYTE, old_len), "write a save to move away");
   CHECK(their_move(c, "saves.three"), "move that one too");
   CHECK(path_presence(save) == 1 && holds(save, THEIR_BYTE, THEIR_LEN),
         "the save read is the one in the new folder");

   for (i = 0; i < 4; i++)
   {
      snprintf(path, sizeof(path), "%s/replace.srm.tmp", folders[i]);
      rnfs_unlink(c, path);
      snprintf(path, sizeof(path), "%s/replace.srm", folders[i]);
      rnfs_unlink(c, path);
      CHECK(rnfs_rmdir(c, folders[i]) == 0, "remove a folder");
   }
   rnfs_free(c);
   printf("ok:   saves written, deleted and read while their folder was moved\n");
   return 0;
}

static int with_a_silent_presence(void)
{
   struct relay r;
   char save[600];
   unsigned i, n;
   unsigned cuts[2] = {0, 0};
   struct rnfs_ctx *c = their_client();

   CHECK(c, "another client");
   CHECK(rnfs_mkdir(c, "probe") == 0, "make probe folder");
   share_url(save, sizeof(save), false, "probe/replace.srm");
   CHECK(share_setup(false, false), "settings");
   CHECK(put(save, OLD_BYTE, old_len), "write a save to probe");

   /* Idle close on an established connection still redials cleanly. */
   CHECK(share_setup(true, false), "settings for the relay");
   CHECK(relay_start(&r, 0, false, false, false), "relay");
   CHECK(path_presence(save) == 1, "present on a fresh connection");
   for (i = 0; i < 20 && retro_atomic_load_acquire_int(&r.accepts) < 2; i++)
   {
      relay_hang_up(&r);
      retro_sleep(10);
      CHECK(path_presence(save) == 1, "present across an idle close");
   }
   CHECK(retro_atomic_load_acquire_int(&r.accepts) >= 2,
         "an idle-closed presence connection redialled");
   CHECK(share_setup(false, false), "settings");
   relay_stop(&r);

   /* An established connection goes silent, and then so does the server or
    * not: the probe is made once more, over a new connection. */
   for (i = 0; i < 2; i++)
   {
      silent_once = i != 0;
      for (n = 1; n <= 30; n++)
      {
         int first, second;
         bool early;
         share_timeout = 1;
         CHECK(share_setup(true, false), "settings for the relay");
         CHECK(relay_start(&r, n, false, false, true), "relay");
         first  = path_presence(save);
         early  = relay_has_cut(&r);
         second = early ? -1 : path_presence(save);
         share_timeout = 5;
         CHECK(share_setup(false, false), "settings");
         relay_stop(&r);
         if (early)
            continue;
         CHECK(first == 1, "present before the connection goes silent");
         if (!relay_has_cut(&r))
         {
            CHECK(second == 1, "presence probe succeeds past cut points");
            break;
         }
         CHECK(!r.asked, "a silent connection is not asked again");
         if (silent_once)
            CHECK(second == 1, "present when only the old connection is silent");
         else
         {
            CHECK(second == -1, "a silent server's answer is unknown");
            CHECK(REDIALS(r) <= 1, "a silent server is dialled again once at most");
         }
         cuts[i]++;
      }
      CHECK(cuts[i] > 0, "presence probe cut on an established connection");
   }
   silent_once = false;

   CHECK(filestream_delete(save) == 0, "delete probed save");
   CHECK(rnfs_rmdir(c, "probe") == 0, "remove probe folder");
   rnfs_free(c);
   printf("ok:   presence probe reconnects once, after an idle close or a silence"
         " (%u cuts on a silent server, %u on a silent connection)\n",
         cuts[0], cuts[1]);
   return 0;
}
#endif

#if defined(HAVE_NFSCLIENT) || defined(HAVE_RETROSMB)
#ifdef HAVE_NFSCLIENT
#define cancel_scope(scope) nfs_cancel_scope(scope)
#else
#define cancel_scope(scope) smb_cancel_scope(scope)
#endif
static bool given_up(void *data)
{
   return cpu_features_get_time_usec() > *(retro_time_t*)data;
}

/* A thread that has something else to do does not wait for the timeout,
 * and says nothing of the server by that. */
static int with_a_wait_given_up(void)
{
   struct relay r;
   vfs_cancel_t scope;
   retro_time_t until, began;
   char save[600];
   unsigned i;

   share_url(save, sizeof(save), false, "replace.srm");
   for (i = 1; i < 5; i++)
   {
      CHECK(share_setup(true, false), "settings for the relay");
      CHECK(relay_start(&r, i, false, false, true), "relay");
      began           = cpu_features_get_time_usec();
      until           = began + 200000;
      scope.cancelled = given_up;
      scope.userdata  = &until;
      cancel_scope(&scope);
      CHECK(path_presence(save) <= 0, "a silent server has no file");
      cancel_scope(NULL);
      CHECK(cpu_features_get_time_usec() - began < 1000000,
            "a wait is given up when asked to");
      CHECK(!path_is_unanswered(save), "which is not the server's silence");
      CHECK(share_setup(false, false), "settings");
      relay_stop(&r);
   }
   CHECK(path_presence(save) == 0, "and the next one asks");
   printf("ok:   a wait is given up when asked to\n");
   return 0;
}
#endif

/* A server that answers nothing any more, as one switched off: reads
 * wait for it a few times and then fail at once, but what writes, or
 * asks before it does, waits every time. The first answer ends it. */
static int with_a_quiet_server(void)
{
   struct relay r;
   char save[600];
   unsigned i, redials;
   retro_time_t began;

   CHECK(share_setup(false, false), "settings");
   share_url(save, sizeof(save), false, "replace.srm");
   CHECK(put(save, OLD_BYTE, old_len), "write a save");

   share_timeout = 2;
   CHECK(share_setup(true, false), "settings for the relay");
   CHECK(relay_start(&r, 1, false, false, true), "relay");
   CHECK(!path_is_quiet(save) && !path_is_unanswered(save),
         "not quiet before it was asked");
   began = cpu_features_get_time_usec();
   CHECK(!path_is_valid(save), "a silent server has no file");
   CHECK(cpu_features_get_time_usec() - began < 3500000,
         "it is waited for once by each");
   for (i = 0; i < 6 && !path_is_quiet(save); i++)
      CHECK(!path_is_valid(save), "a silent server has no file");
   CHECK(path_is_unanswered(save), "a silent server does not answer");
   CHECK(i >= 1 && path_is_quiet(save), "a silent server is quiet after a few waits");

   retro_sleep(100);   /* the relay counts one once it is hung up */
   redials = REDIALS(r);
   began   = cpu_features_get_time_usec();
   for (i = 0; i < 50; i++)
   {
      CHECK(!path_is_valid(save), "a quiet server has no file");
      CHECK(!filestream_open(save, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE), "nor one to read");
      CHECK(path_presence_soon(save) == -1, "nor says whether it is there");
   }
   CHECK(cpu_features_get_time_usec() - began < 1000000, "all told at once");
   CHECK(REDIALS(r) == redials, "and not asked");
   CHECK(path_presence(save) == -1, "asked before a write, it still says nothing");
   relay_stop(&r);
   CHECK(REDIALS(r) > redials, "but it was asked");

   CHECK(path_is_quiet(save), "still quiet as it comes back");
   CHECK(relay_start(&r, 0, false, false, false), "relay");
   CHECK(put(save, NEW_BYTE, new_len), "a write reaches it at once");
   CHECK(!path_is_quiet(save) && path_is_valid(save), "and reads do again");
   CHECK(!path_is_unanswered(save), "the answer counts");
   share_timeout = 5;
   CHECK(share_setup(false, false), "settings");
   relay_stop(&r);
   CHECK(filestream_delete(save) == 0, "delete it");
   printf("ok:   a quiet server is not waited for by each read\n");
   return 0;
}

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
#ifdef HAVE_NFSCLIENT
      if (!size && with_one_port())
         return 1;
      if (with_a_moved_folder())
         return 1;
      if (!size && with_a_silent_presence())
         return 1;
#endif
      for (i = 0; i < 4; i++)
         if (with_a_cut((i & 1) != 0, (i & 2) != 0))
            return 1;
      if (!size && with_a_quiet_server())
         return 1;
#if defined(HAVE_NFSCLIENT) || defined(HAVE_RETROSMB)
      if (!size && with_a_wait_given_up())
         return 1;
#endif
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
