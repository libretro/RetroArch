/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (link_net_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* link_net between processes: each is a console on a socket, the first the
 * host, which passes on what the others say to each other. A made-up core on
 * each steps its own clock, sends messages made from what it has received,
 * and folds every one it takes, and the tick it lands at, into a hash.
 *
 * Whatever the network's latency, the hashes after the same number of frames
 * joined must be the same: a console that ran too far would take a message
 * late or never. The packet protocol's delay follows the latency, so there
 * the delay is what must be kept, and every message land the delay after its
 * stamp. Then a console that comes late, one that goes, one that says
 * nothing more, and rubbish from the network. */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <link/link_net.h>

#define NODES  4
#define FRAMES 300
#define HELD   256

static int failures;

static void check(int ok, const char *what)
{
   if (!ok)
   {
      fprintf(stderr, "FAIL: %s\n", what);
      failures++;
   }
}

/* ---- the network --------------------------------------------------- */

struct held { uint64_t due; uint16_t from, to; uint32_t len; unsigned char *data; };

struct net
{
   int fd[NODES];                   /* the host's, by player; a player's [0] */
   struct held held[HELD];          /* arrived, not due yet */
   unsigned first, count;
   link_net_t *link;
   uint64_t latency;
   unsigned self;
   bool left[NODES];
};

struct header { uint64_t sent; uint32_t len; uint16_t from, to; };

static uint64_t now_usec(void *user)
{
   struct timeval t;
   (void)user;
   gettimeofday(&t, NULL);
   return (uint64_t)t.tv_sec * 1000000 + t.tv_usec;
}

static bool put_all(int fd, const void *s, size_t len)
{
   const char *p = (const char*)s;
   while (len)
   {
      ssize_t w = send(fd, p, len, MSG_NOSIGNAL);
      if (w <= 0)
         return false;
      p   += w;
      len -= w;
   }
   return true;
}

static bool get_all(int fd, void *s, size_t len)
{
   char *p = (char*)s;
   while (len)
   {
      ssize_t r = recv(fd, p, len, 0);
      if (r <= 0)
         return false;
      p   += r;
      len -= r;
   }
   return true;
}

static void net_put(struct net *n, unsigned slot, const struct header *h, const void *s)
{
   if (n->fd[slot] >= 0 && (!put_all(n->fd[slot], h, sizeof(*h)) || !put_all(n->fd[slot], s, h->len)))
   {
      close(n->fd[slot]);
      n->fd[slot] = -1;
   }
}

static void net_send(void *user, const void *buf, size_t len, uint16_t to)
{
   struct net *n = (struct net*)user;
   struct header h;
   unsigned i;
   memset(&h, 0, sizeof(h));
   h.sent = now_usec(NULL);
   h.len  = (uint32_t)len;
   h.from = n->self;
   h.to   = to;
   if (n->self)
      net_put(n, 0, &h, buf);
   else
      for (i = 1; i < NODES; i++)
         if (to == LINK_NET_ALL || to == i)
            net_put(n, i, &h, buf);
}

/* A packet of each socket's into the line; the wait is for the next thing
 * due or, with nothing in line, for a socket. */
static bool net_fill(struct net *n, int timeout)
{
   struct pollfd p[NODES];
   unsigned i;
   for (i = 0; i < NODES; i++)
   {
      p[i].fd      = n->fd[i];
      p[i].events  = POLLIN;
      p[i].revents = 0;
   }
   if (n->count)
   {
      uint64_t now = now_usec(NULL);
      uint64_t due = n->held[n->first].due;
      int ms       = due > now ? (int)((due - now + 999) / 1000) : 0;
      if (ms < timeout)
         timeout = ms;
   }
   if (poll(p, NODES, timeout) <= 0)
      return false;
   for (i = 0; i < NODES; i++)
   {
      struct header h;
      struct held *e = &n->held[(n->first + n->count) % HELD];
      if (!(p[i].revents & (POLLIN | POLLHUP)))
         continue;
      if (n->count == HELD)
         return false;
      if (!get_all(n->fd[i], &h, sizeof(h)))
      {
         close(n->fd[i]);
         n->fd[i]   = -1;
         n->left[i] = true;
         continue;
      }
      e->data = (unsigned char*)malloc(h.len ? h.len : 1);
      if (!get_all(n->fd[i], e->data, h.len))
         h.len = 0;
      e->due  = h.sent + n->latency;
      e->from = h.from;
      e->to   = h.to;
      e->len  = h.len;
      n->count++;
   }
   return true;
}

static void net_poll(void *user)
{
   struct net *n = (struct net*)user;
   unsigned i;
   while (net_fill(n, 0))
      ;
   while (n->count && n->held[n->first].due <= now_usec(NULL))
   {
      struct held e = n->held[n->first];
      n->first      = (n->first + 1) % HELD;
      n->count--;
      if (!n->self && e.to)
      {
         struct header h;
         memset(&h, 0, sizeof(h));
         h.sent = now_usec(NULL);
         h.len  = e.len;
         h.from = e.from;
         h.to   = e.to;
         for (i = 1; i < NODES; i++)
            if (i != e.from && (e.to == LINK_NET_ALL || e.to == i))
               net_put(n, i, &h, e.data);
      }
      if (e.to == LINK_NET_ALL || e.to == n->self)
         link_net_receive(n->link, e.data, e.len, e.from);
      free(e.data);
   }
}

static bool net_wait(void *user)
{
   struct net *n = (struct net*)user;
   if (n->self && n->fd[0] < 0)
      return false;
   net_fill(n, 50);
   return true;
}

/* ---- the core ------------------------------------------------------ */

struct result
{
   uint32_t hash;       /* over the frames of the last bus joined       */
   uint32_t joins;      /* topologies seen with others on the bus       */
   uint32_t parts;      /* and with nobody                              */
   uint32_t frames;     /* run in all                                   */
   uint32_t messages;
   uint32_t delay;
   uint32_t count;
   uint32_t gave_up;
   uint32_t bad;
};

struct plan
{
   const char *protocol;
   uint64_t rate[NODES];
   uint64_t latency;
   unsigned nodes;
   unsigned late;       /* this node starts a while after               */
   unsigned leaver;     /* and this one goes after some frames joined   */
   unsigned mute;       /* or stops where it stands                     */
   unsigned joins;      /* the join whose frames are hashed             */
   unsigned rubbish;
};

static uint32_t mix(uint32_t h, uint64_t v)
{
   unsigned i;
   for (i = 0; i < 8; i++, v >>= 8)
      h = (h ^ (uint32_t)(v & 0xff)) * 16777619u;
   return h;
}

static struct result run_node(const struct plan *plan, struct net *n)
{
   static unsigned char buf[RETRO_LINK_MAX_PAYLOAD];
   struct retro_link_interface l;
   struct link_net_io io;
   struct result r;
   retro_link_port_t *port;
   uint64_t rate  = plan->rate[n->self];
   uint64_t frame = rate / 60;
   uint64_t local = 1000 * (n->self + 1);
   uint64_t base  = 0;
   uint32_t seed  = 0;
   unsigned joined = 0, i;

   memset(&r, 0, sizeof(r));
   memset(&io, 0, sizeof(io));
   io.user = n;
   io.link_send = net_send;
   io.poll = net_poll;
   io.wait = net_wait;
   io.usec = now_usec;
   if (!(n->link = link_net_new(&io)))
      exit(2);
   memset(&l, 0, sizeof(l));
   l.interface_version = 1;
   if (!link_net_environment(n->link, &l) || !(port = l.attach(0, plan->protocol, rate)))
      exit(2);
   if (plan->late == n->self && n->self)
      usleep(200000);
   link_net_start(n->link, n->self);

   while (r.joins < (n->self && plan->late == n->self ? 1 : plan->joins) || joined < FRAMES)
   {
      uint64_t end = local + frame;
      net_poll(n);
      for (i = 1; i < NODES; i++)
         /* those that go because they are done leave the bus as it is */
         if (n->left[i] && plan->leaver)
         {
            n->left[i] = false;
            link_net_left(n->link, i);
         }
      if (plan->rubbish && n->self == plan->rubbish && !(r.frames % 7))
      {
         unsigned char junk[40];
         for (i = 0; i < sizeof(junk); i++)
            junk[i] = (unsigned char)((seed = seed * 1103515245u + 12345u) >> 16);
         net_send(n, junk, sizeof(junk), 0);
      }
      link_net_edge(n->link);
      if (++r.frames > 20000)
         break;
      if (!joined)
         usleep(500);

      while (local < end)
      {
         uint64_t want = local + frame / 3 + 1 < end ? local + frame / 3 + 1 : end;
         uint32_t wake = 0;
         uint64_t grant, tick;
         unsigned from;
         size_t len;
         grant = l.advance(port, local, local + frame / 3 + 1, want, &wake);
         /* a promise is not lowered, and no grant passes it */
         if (grant != RETRO_LINK_UNBOUNDED)
         {
            tick = l.advance(port, local, local, want + frame, NULL);
            if (tick != local + frame / 3 + 1 && tick != RETRO_LINK_UNBOUNDED)
               r.bad |= 32;
            grant = tick;
         }
         if (wake & RETRO_LINK_WAKE_TOPOLOGY)
         {
            int self = l.peers(port, &i);
            if (self >= 0)
            {
               r.joins++;
               r.count    = i;
               r.hash     = mix(2166136261u, self);
               r.messages = 0;
               joined     = 0;
               base       = local;
               seed       = 77 + self;
            }
            else
               r.parts++;
         }
         if (grant < want)
            r.bad |= 1;
         for (;;)
         {
            const void *seen = l.peek(port, &tick, &from, &len);
            size_t held      = len;
            uint32_t sum     = seen && len ? mix(0, ((const unsigned char*)seen)[len - 1]) : 0;
            len = 0;
            if (held && (l.recv_msg(port, NULL, NULL, buf, &len) || len != held))
               r.bad |= 2;
            len = sizeof(buf);
            if (!l.recv_msg(port, &tick, &from, buf, &len))
            {
               if (seen || len)
                  r.bad |= 4;
               break;
            }
            if (!seen || (len && sum != mix(0, buf[len - 1])) || tick < local || tick >= grant)
               r.bad |= 8;
            r.hash = mix(mix(mix(r.hash, tick - base), from), len);
            for (i = 0; i < len; i++)
               r.hash = (r.hash ^ buf[i]) * 16777619u;
            seed ^= r.hash;
            r.messages++;
         }
         /* zero to three messages, some long, some to one console */
         seed = seed * 1103515245u + 12345u;
         if (l.peers(port, &i) >= 0)
         {
            unsigned k = (seed >> 16) & 3;
            while (k--)
            {
               unsigned to = RETRO_LINK_BROADCAST;
               size_t size;
               seed = seed * 1103515245u + 12345u;
               size = (seed >> 16) % ((seed >> 8) % 11 ? 40 : RETRO_LINK_MAX_PAYLOAD + 1);
               if (((seed >> 24) & 3) == 0 && (int)((seed >> 4) % i) != l.peers(port, NULL))
                  to = (seed >> 4) % i;
               memset(buf, (int)seed, size);
               if (!l.send_msg(port, local + (seed >> 12) % frame, to, buf, size))
                  r.bad |= 16;
            }
         }
         local = want;
      }
      l.advance(port, end, end + 1, end, NULL);
      if (l.peers(port, NULL) >= 0)
      {
         r.delay = link_net_delay(n->link);
         joined++;
      }
      if (n->self && plan->leaver == n->self && joined == 40)
         break;
      if (n->self && plan->mute == n->self && joined == 40)
      {
         sleep(2);
         break;
      }
      r.gave_up |= link_net_gave_up(n->link);
   }
   /* what the others still wait for */
   if (r.joins && joined >= FRAMES)
      l.advance(port, local, local + frame * 1000, local, NULL);
   /* the host has to stay to pass things on */
   if (!n->self)
      for (;;)
      {
         bool any = false;
         for (i = 1; i < NODES; i++)
            any |= n->fd[i] >= 0;
         if (!any)
            break;
         net_fill(n, 50);
         net_poll(n);
      }
   link_net_unload(n->link);
   link_net_free(n->link);
   return r;
}

static void run_plan(const struct plan *plan, struct result *out)
{
   int host[NODES], player[NODES], done[NODES][2];
   pid_t pid[NODES];
   unsigned i, k;

   memset(out, 0, sizeof(*out) * NODES);
   for (i = 0; i < plan->nodes; i++)
   {
      int s[2];
      host[i] = player[i] = -1;
      if (i && socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0)
      {
         int size = 4 << 20;
         host[i]  = s[0];
         player[i] = s[1];
         setsockopt(s[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
         setsockopt(s[1], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
      }
      if (pipe(done[i]))
         exit(2);
   }
   for (i = 0; i < plan->nodes; i++)
   {
      if ((pid[i] = fork()) == 0)
      {
         static struct net n;
         struct result r;
         n.self    = i;
         n.latency = plan->latency;
         for (k = 0; k < NODES; k++)
            n.fd[k] = -1;
         for (k = 1; k < plan->nodes; k++)
         {
            if (i)
               close(host[k]);
            else
               n.fd[k] = host[k];
            if (k != i)
               close(player[k]);
         }
         if (i)
            n.fd[0] = player[i];
         r = run_node(plan, &n);
         if (write(done[i][1], &r, sizeof(r)) != sizeof(r))
            _exit(2);
         _exit(0);
      }
   }
   for (i = 1; i < plan->nodes; i++)
   {
      close(host[i]);
      close(player[i]);
   }
   for (i = 0; i < plan->nodes; i++)
   {
      int status = 0;
      close(done[i][1]);
      if (read(done[i][0], &out[i], sizeof(out[i])) != sizeof(out[i]))
         check(0, "a console ends by itself");
      close(done[i][0]);
      waitpid(pid[i], &status, 0);
      check(WIFEXITED(status) && !WEXITSTATUS(status), "and cleanly");
      check(!out[i].bad, "grants, stamps and lengths as asked");
      if (out[i].bad)
         fprintf(stderr, "  console %u: %x\n", i, (unsigned)out[i].bad);
   }
}

static void alike(const struct plan *plan, const struct result *a, const char *what)
{
   struct result b[NODES];
   unsigned i;
   run_plan(plan, b);
   for (i = 0; i < plan->nodes; i++)
   {
      if (a[i].hash != b[i].hash || a[i].messages != b[i].messages || !b[i].messages)
         fprintf(stderr, "  console %u: %08x and %08x, %u and %u messages\n", i,
               (unsigned)a[i].hash, (unsigned)b[i].hash,
               (unsigned)a[i].messages, (unsigned)b[i].messages);
      check(a[i].hash == b[i].hash && a[i].messages == b[i].messages && b[i].messages, what);
   }
}

int main(void)
{
   struct plan plan;
   struct result a[NODES], b[NODES];
   unsigned i;

   signal(SIGPIPE, SIG_IGN);
   alarm(120);
   memset(&plan, 0, sizeof(plan));
   plan.protocol = "gb-sio";
   plan.nodes    = 2;
   plan.joins    = 1;
   for (i = 0; i < NODES; i++)
      plan.rate[i] = 4194304;

   run_plan(&plan, a);
   for (i = 0; i < 2; i++)
      check(a[i].joins == 1 && a[i].count == 2 && a[i].messages > 100,
            "two consoles meet and talk");
   alike(&plan, a, "two consoles, again");
   plan.latency = 2000;
   alike(&plan, a, "two consoles, 2 ms apart");

   plan.latency = 0;
   plan.nodes   = 4;
   plan.rate[1] = 33868800;   /* clocks of their own */
   plan.rate[2] = 36864000;
   plan.joins   = 1;
   /* The four may meet in steps: what counts is the bus of all four, which
    * the last to come makes. */
   run_plan(&plan, b);
   check(b[0].count >= 2 && b[0].messages > 100, "four consoles");

   /* A late one makes the bus anew. */
   plan.nodes = 3;
   plan.late  = 2;
   plan.joins = 2;
   run_plan(&plan, b);
   plan.joins = 1;
   check(b[2].joins == 1 && b[2].count == 3, "the late one finds the others");

   /* One goes: the two left are on a bus of two after a frame alone. */
   plan.late   = 0;
   plan.leaver = 2;
   run_plan(&plan, b);
   check(b[0].count == 2 && b[1].count == 2 && b[0].joins >= 2 && b[0].parts >= 1,
         "one goes and the rest go on");

   /* A network of packets: the delay follows the latency. */
   memset(&plan, 0, sizeof(plan));
   plan.protocol = RETRO_LINK_PROTOCOL_PS2_ILINK_1394;
   plan.nodes    = 2;
   plan.joins    = 1;
   plan.latency  = 3000;
   for (i = 0; i < NODES; i++)
      plan.rate[i] = 36864000;
   run_plan(&plan, b);
   check(b[0].delay == b[1].delay && b[0].delay >= 12000 && b[0].delay <= 33000,
         "3 ms away, messages land four times that late");
   printf("  delay %u us for 3000 us\n", (unsigned)b[0].delay);
   plan.latency  = 20000;
   run_plan(&plan, b);
   check(b[0].delay == 33000 && b[1].delay == 33000 && b[0].messages > 100, "never more than 33 ms");

   /* One that says nothing more is waited for, then given up. */
   plan.latency = 0;
   plan.nodes   = 3;
   plan.mute    = 2;
   plan.joins   = 2;
   run_plan(&plan, b);
   check(b[0].gave_up && b[0].joins >= 2 && b[1].joins >= 2 && b[0].count == 2 && b[1].count == 2,
         "a console gone silent is given up, and the others play on");
   plan.nodes   = 2;
   plan.joins   = 1;

   /* A player that also sends rubbish ends nobody. */
   plan.mute    = 0;
   plan.rubbish = 1;
   run_plan(&plan, b);

   printf(failures ? "link_net_test: %d failed\n" : "link_net_test: all pass\n", failures);
   return failures != 0;
}
