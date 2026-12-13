/* gfx/display_servers/edid_sysfs.h, the EDID reader the X11, Wayland,
 * KMS and Android display servers share, against a stand-in for the
 * kernel's /sys/class/drm: the directory walk, the open/read/close of
 * each connector's edid and enabled attributes. Reads come back in
 * short pieces and are once interrupted, as a read() of a sysfs
 * binary attribute may be, so the EDID must still arrive whole and
 * straight in the caller's buffer.
 *
 * The header's Linux branch is what is under test; on mingw-w64 it is
 * taken too, since every call it makes is one of the stand-ins below. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <boolean.h>

#ifndef __linux__
#define __linux__ 1
#endif

/* ---- the kernel, as far as the reader sees it ---- */

typedef struct
{
   const char *node;       /* "card1-DP-1" */
   const char *enabled;    /* the enabled attribute's text */
   unsigned    edid_len;   /* bytes the edid attribute holds */
   uint8_t     fill;       /* every byte of it */
} fake_conn_t;

static const fake_conn_t conns[] = {
   { "card0-Virtual-1",  "disabled\n", 128, 0x11 },
   { "card1-DP-2",       "enabled\n",    0, 0x00 }, /* nothing attached */
   { "card1-HDMI-A-1",   "disabled\n", 128, 0x22 },
   { "card1-DP-1",       "enabled\n",  256, 0x33 },
   { "card1-eDP-1",      "enabled\n",  300, 0x44 }  /* a torn block */
};
#define NCONNS (sizeof(conns) / sizeof(conns[0]))

/* entries the directory lists besides the connectors */
static const char *const extra[] = { ".", "..", "card1", "renderD128", "version" };

static struct dirent ents[NCONNS + 5];
static unsigned      dir_pos, dir_opens, dir_closes;
static int           dir_token;

static DIR *fake_opendir(const char *path)
{
   if (strcmp(path, "/sys/class/drm"))
      return NULL;
   dir_pos = 0;
   dir_opens++;
   return (DIR*)&dir_token;
}

static struct dirent *fake_readdir(DIR *d)
{
   const char *name;
   unsigned nextra = (unsigned)(sizeof(extra) / sizeof(extra[0]));
   if (d != (DIR*)&dir_token || dir_pos >= nextra + NCONNS)
      return NULL;
   /* the extras interleaved first, as a real listing has them */
   name = dir_pos < nextra ? extra[dir_pos] : conns[dir_pos - nextra].node;
   memset(&ents[dir_pos], 0, sizeof(ents[dir_pos]));
   strncpy(ents[dir_pos].d_name, name, sizeof(ents[dir_pos].d_name) - 1);
   return &ents[dir_pos++];
}

static int fake_closedir(DIR *d)
{
   if (d == (DIR*)&dir_token)
      dir_closes++;
   return 0;
}

#define MAX_FDS 8
static struct
{
   const fake_conn_t *c;
   bool     is_edid;
   unsigned off;
   bool     open;
} fds[MAX_FDS];
static unsigned opens, closes, reads, eintrs;
static unsigned chunk = 100;     /* the most one read() hands back */
static bool     interrupt_next;  /* the next read() fails with EINTR */

static int fake_open(const char *path, int flags, ...)
{
   unsigned i;
   static const char prefix[] = "/sys/class/drm/";
   if (strncmp(path, prefix, sizeof(prefix) - 1) || (flags & O_ACCMODE) != O_RDONLY)
      return -1;
   path += sizeof(prefix) - 1;
   for (i = 0; i < NCONNS; i++)
   {
      size_t n = strlen(conns[i].node);
      if (!strncmp(path, conns[i].node, n) && path[n] == '/')
      {
         int fd;
         bool is_edid = !strcmp(path + n, "/edid");
         if (!is_edid && strcmp(path + n, "/enabled"))
            return -1;
         for (fd = 0; fd < MAX_FDS && fds[fd].open; fd++);
         if (fd == MAX_FDS)
            return -1;
         fds[fd].c       = &conns[i];
         fds[fd].is_edid = is_edid;
         fds[fd].off     = 0;
         fds[fd].open    = true;
         opens++;
         return fd + 3;
      }
   }
   errno = ENOENT;
   return -1;
}

static long fake_read(int fd, void *buf, size_t len)
{
   unsigned total, left, n;
   fd -= 3;
   if (fd < 0 || fd >= MAX_FDS || !fds[fd].open)
      return -1;
   reads++;
   if (interrupt_next)
   {
      interrupt_next = false;
      eintrs++;
      errno = EINTR;
      return -1;
   }
   total = fds[fd].is_edid ? fds[fd].c->edid_len
                           : (unsigned)strlen(fds[fd].c->enabled);
   left  = total - fds[fd].off;
   n     = left < chunk ? left : chunk;
   if (n > len)
      n = (unsigned)len;
   if (fds[fd].is_edid)
      memset(buf, fds[fd].c->fill, n);
   else
      memcpy(buf, fds[fd].c->enabled + fds[fd].off, n);
   fds[fd].off += n;
   return (long)n;
}

static int fake_close(int fd)
{
   fd -= 3;
   if (fd < 0 || fd >= MAX_FDS || !fds[fd].open)
      return -1;
   fds[fd].open = false;
   closes++;
   return 0;
}

#define opendir  fake_opendir
#define readdir  fake_readdir
#define closedir fake_closedir
#define open     fake_open
#define read     fake_read
#define close    fake_close

#include "gfx/display_servers/edid_sysfs.h"

/* ---- checks ---- */

static int fails;

static void check(const char *what, bool ok)
{
   printf("[%s] %s\n", ok ? "pass" : "FAIL", what);
   if (!ok)
      fails++;
}

static bool all(const uint8_t *p, size_t n, uint8_t v)
{
   size_t i;
   for (i = 0; i < n; i++)
      if (p[i] != v)
         return false;
   return true;
}

static void reset(uint8_t *buf, size_t n)
{
   memset(buf, 0xee, n);
   opens = closes = reads = eintrs = 0;
}

int main(void)
{
   uint8_t buf[1024];
   int n;

   /* by name: a disabled connector is still read when asked for */
   reset(buf, sizeof(buf));
   n = edid_sysfs_read("HDMI-A-1", buf, sizeof(buf));
   check("HDMI-A-1 by name: its 128 bytes", n == 128 && all(buf, 128, 0x22));
   check("nothing written past what was read", buf[128] == 0xee);

   /* in pieces of 100, one read interrupted: still whole */
   reset(buf, sizeof(buf));
   interrupt_next = true;
   n = edid_sysfs_read("DP-1", buf, sizeof(buf));
   check("DP-1 by name in short reads: its 256 bytes",
         n == 256 && all(buf, 256, 0x33));
   check("an interrupted read was retried", eintrs == 1);
   check("every file opened was closed", opens == closes && opens > 0);

   /* none named: the first enabled connector that has an EDID - not
    * the disabled ones listed before it, not the empty one */
   reset(buf, sizeof(buf));
   n = edid_sysfs_read(NULL, buf, sizeof(buf));
   check("none named: the first enabled one with an EDID (DP-1)",
         n == 256 && all(buf, 256, 0x33));
   check("every file opened was closed", opens == closes);

   /* a torn last block is dropped */
   reset(buf, sizeof(buf));
   n = edid_sysfs_read("eDP-1", buf, sizeof(buf));
   check("eDP-1's 300 bytes: two whole blocks", n == 256 && all(buf, 256, 0x44));

   /* the caller's room bounds the read, in whole blocks */
   reset(buf, sizeof(buf));
   n = edid_sysfs_read("DP-1", buf, 200);
   check("200 bytes of room: one whole block", n == 128 && all(buf, 128, 0x33));
   check("nothing written past the room", buf[200] == 0xee);

   /* nothing to read */
   reset(buf, sizeof(buf));
   check("nothing attached: -1", edid_sysfs_read("DP-2", buf, sizeof(buf)) == -1);
   check("no such connector: -1", edid_sysfs_read("DP-9", buf, sizeof(buf)) == -1);
   check("less room than a block: -1", edid_sysfs_read("DP-1", buf, 127) == -1);
   check("no buffer: -1", edid_sysfs_read("DP-1", NULL, sizeof(buf)) == -1);
   check("every directory opened was closed", dir_opens == dir_closes);

   printf("\n%s\n", fails ? "FAILED" : "all checks passed");
   return fails ? 1 : 0;
}
