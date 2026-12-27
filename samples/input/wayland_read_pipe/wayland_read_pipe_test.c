/* input/common/wayland_common.c's wl_read_pipe_all(): the data offer
 * (a dropped file list) read from a non-blocking pipe.
 *
 *  - everything the sender writes arrives, in order, whether it comes
 *    in one write or in pieces larger and smaller than a pipe's worth,
 *    across several growths of the buffer;
 *  - the text is terminated when asked, and the length leaves the
 *    terminator out;
 *  - a sender that closes without writing gives NULL and length 0;
 *  - nothing is written past the allocation (ASan).
 *
 * The code is taken out of wayland_common.c by extract_read_pipe.awk. */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <unistd.h>
#include <pthread.h>

#include <boolean.h>

#define PIPE_MS_TIMEOUT 10
#define IOR_READ     0x1
#define IOR_WRITE    0x2
#define IOR_NO_RETRY 0x4

#include "read_pipe_driver.h"

static int fails;

static void check(const char *what, int ok)
{
   if (!ok)
      fails++;
   printf("%s %s\n", ok ? "[pass]" : "[FAIL]", what);
}

struct sender
{
   const unsigned char *data;
   size_t len;
   size_t piece;
   int fd;
};

/* Writes in pieces, as a sending client does, then hangs up */
static void *send_all(void *arg)
{
   struct sender *s = (struct sender*)arg;
   size_t off       = 0;
   while (off < s->len)
   {
      size_t n  = s->len - off < s->piece ? s->len - off : s->piece;
      ssize_t w = write(s->fd, s->data + off, n);
      if (w < 0)
      {
         if (errno == EAGAIN)
         {
            struct pollfd p;
            p.fd = s->fd; p.events = POLLOUT; p.revents = 0;
            poll(&p, 1, 1000);
            continue;
         }
         break;
      }
      off += (size_t)w;
   }
   close(s->fd);
   return NULL;
}

static void run(const char *title, size_t len, size_t piece, bool term, bool eof)
{
   int fds[2];
   pthread_t tid;
   struct sender s;
   unsigned char *data = (unsigned char*)malloc(len ? len : 1);
   size_t got_len      = 12345;
   unsigned char *got;
   size_t i;
   char what[256];

   for (i = 0; i < len; i++)
      data[i] = (unsigned char)('a' + (i * 7 + i / 251) % 26);
   if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) != 0)
   {
      printf("[FAIL] pipe2\n");
      exit(1);
   }
   s.data  = data;
   s.len   = len;
   s.piece = piece;
   s.fd    = fds[1];
   pthread_create(&tid, NULL, send_all, &s);
   got = (unsigned char*)wl_read_pipe_all(fds[0], &got_len, term, eof);
   pthread_join(tid, NULL);
   close(fds[0]);

   printf("\n-- %s --\n", title);
   if (!len)
   {
      check("nothing sent gives NULL", got == NULL);
      check("and length 0", got_len == 0);
   }
   else
   {
      snprintf(what, sizeof(what), "all %u bytes arrive", (unsigned)len);
      check(what, got && got_len == len);
      check("in order", got && got_len == len && !memcmp(got, data, len));
      if (term)
         check("and are terminated", got && got[got_len] == '\0');
   }
   free(got);
   free(data);
}

int main(void)
{
   run("one short write",                  100,         100,          true, false);
   run("exactly a pipe's worth",           PIPE_BUF,    PIPE_BUF,     true, false);
   run("many small pieces, several growths", 300000,    977,          true, false);
   run("pieces larger than a pipe",         200001,     PIPE_BUF * 3, true, false);
   run("unterminated",                      50000,      4000,         false, false);
   run("read to its end, terminated",       200001,     4000,         true,  true);
   run("read to its end, as it is",         200001,     977,          false, true);
   run("a sender that writes nothing",      0,          1,            true, false);

   printf("\n%s\n", fails ? "FAILED" : "all checks passed");
   return fails ? 1 : 0;
}
