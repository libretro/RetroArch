/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (link_net.c).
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

/* See link_net.h. */

#include <stdlib.h>
#include <string.h>

#include <link/link_net.h>

#define LINK_NET_MAGIC     0x4B4E494CUL /* "LINK" */
#define LINK_NET_VERSION   1
#define LINK_NET_PORTS     8
#define LINK_NET_PLAYERS   16
#define LINK_NET_PROTOCOL  64
/* A packet of the session's: records one after another */
#define LINK_NET_OUT       61440
/* A peer's messages not yet taken, per port. It runs no further ahead than
 * this console's promise lets it, so they are few. */
#define LINK_NET_QUEUE     131072
#define LINK_NET_ALIGN(x)  (((x) + 7) & ~(size_t)7)
#define LINK_NET_WRAP      0xFFFFFFFFUL
/* How long a console waits on one that says nothing */
#ifndef LINK_NET_PATIENCE
#define LINK_NET_PATIENCE  10000000
#endif
#define LINK_NET_PINGS     4
/* A message lands this many times the network's one-way time late, so that
 * waiting takes no great part of a frame, and never more than two frames */
#define LINK_NET_SPREAD    4
#define LINK_NET_DELAY_MAX 33000

enum link_net_kind
{
   LINK_NET_HELLO = 1, /* player to host: what it has                     */
   LINK_NET_ROSTER,    /* host to all: who is on which bus                */
   LINK_NET_START,     /* to all: ready on this roster, and its clocks    */
   LINK_NET_PING,
   LINK_NET_PONG,
   LINK_NET_GO,        /* host to all: the delay; the clocks start        */
   LINK_NET_PROMISE,
   LINK_NET_DATA
};

struct link_net_queue  /* one peer's end of a bus */
{
   unsigned char *data;
   size_t head, tail;  /* read and written; empty when equal */
   uint64_t rate;
   uint64_t promise;   /* on its clock from the start, as its stamps are */
   uint16_t player;
};

struct link_net_bus
{
   struct link_net_queue peer[LINK_NET_PLAYERS]; /* by index; self's unused */
   unsigned number;
   unsigned count;
   int self;
};

struct link_net_group  /* the consoles of one roster */
{
   struct link_net_bus bus[LINK_NET_PORTS];
   uint32_t epoch;
   unsigned buses;
   unsigned started;   /* a bit per player whose START has come */
   unsigned players;   /* and of those it waits for             */
   unsigned delay;     /* microseconds */
   bool go;
};

struct link_net_queued
{
   uint32_t len;       /* LINK_NET_WRAP: on from the start of the buffer */
   uint32_t pad;
   uint64_t stamp;
};

struct link_net_desc
{
   char protocol[LINK_NET_PROTOCOL];
   uint64_t rate;
   unsigned number;
   unsigned max_ports;
};

struct link_net_port
{
   struct link_net_desc desc;
   link_net_t *net;
   struct link_net_bus *bus;  /* NULL when cabled to nothing */
   uint64_t anchor;           /* the port's tick as the clocks started */
   uint64_t local, safe, stamp, want, grant;
   uint64_t delay;            /* in ticks */
   bool attached, anchored;
   bool edge;                 /* the next advance starts a retro_run */
   bool changed;              /* a change of membership not yet reported */
   bool arrived;              /* messages not yet reported */
};

struct link_net_player        /* the host's list */
{
   struct link_net_desc desc[LINK_NET_PORTS];
   unsigned ports;
   bool here;
};

struct link_net
{
   struct link_net_io io;
   struct link_net_port port[LINK_NET_PORTS];
   struct retro_link_port_info const *const *list;
   struct link_net_desc listed[LINK_NET_PORTS];
   unsigned listed_count;
   struct link_net_player player[LINK_NET_PLAYERS];
   struct link_net_group group[2];
   struct link_net_group *now;   /* joined, or NULL */
   struct link_net_group *next;  /* to be joined, or NULL */
   uint32_t epoch;               /* the host's last */
   uint64_t pinged;
   uint64_t patience;
   uint64_t heard[LINK_NET_PLAYERS]; /* host: when a player last said something */
   uint32_t ping;
   unsigned trip;                /* the shortest round trip of a player */
   uint16_t self;
   bool on;
   bool parted;                  /* a frame has gone by unjoined */
   bool released;                /* the frame runs out with no link */
   bool gave_up;
   bool ports_changed;           /* since the last HELLO */
   bool roster_changed;
   size_t out_len;
   unsigned char out[LINK_NET_OUT];
};

static link_net_t *link_net_asked;

/* ---- bytes --------------------------------------------------------- */

struct link_net_reader
{
   const unsigned char *s;
   size_t left;
   bool bad;
};

static uint64_t link_net_get(struct link_net_reader *r, unsigned bytes)
{
   uint64_t v = 0;
   unsigned i;
   if (r->left < bytes)
   {
      r->bad  = true;
      r->left = 0;
      return 0;
   }
   for (i = 0; i < bytes; i++)
      v |= (uint64_t)r->s[i] << (i * 8);
   r->s    += bytes;
   r->left -= bytes;
   return v;
}

static const unsigned char *link_net_take(struct link_net_reader *r, size_t len)
{
   const unsigned char *s = r->s;
   if (r->left < len)
   {
      r->bad  = true;
      r->left = 0;
      return NULL;
   }
   r->s    += len;
   r->left -= len;
   return s;
}

static void link_net_put(link_net_t *n, uint64_t v, unsigned bytes)
{
   while (bytes--)
   {
      n->out[n->out_len++] = (unsigned char)v;
      v >>= 8;
   }
}

static void link_net_flush(link_net_t *n, uint16_t to)
{
   if (n->out_len && n->on)
      n->io.link_send(n->io.user, n->out, n->out_len, to);
   n->out_len = 0;
}

/* A record of at most room bytes after its kind, in the packet to all */
static void link_net_record(link_net_t *n, enum link_net_kind kind, size_t room)
{
   if (n->out_len + 1 + room > LINK_NET_OUT)
      link_net_flush(n, LINK_NET_ALL);
   link_net_put(n, kind, 1);
}

/* ---- queues and clocks --------------------------------------------- */

static bool link_net_queue_push(struct link_net_queue *q, uint64_t stamp,
      const unsigned char *s, uint32_t len)
{
   struct link_net_queued h;
   size_t need = LINK_NET_ALIGN(sizeof(h) + len);
   size_t tail = q->tail;

   /* It stays whole: a message that does not fit before the buffer's end
    * starts over at its front. One slot stays free, so a full queue is not
    * an empty one. */
   if (tail >= q->head)
   {
      if (LINK_NET_QUEUE - tail < need + sizeof(h))
      {
         if (q->head <= need)
            return false;
         memset(&h, 0, sizeof(h));
         h.len = LINK_NET_WRAP;
         memcpy(q->data + tail, &h, sizeof(h));
         tail = 0;
      }
   }
   else if (q->head - tail <= need)
      return false;
   h.len   = len;
   h.pad   = 0;
   h.stamp = stamp;
   memcpy(q->data + tail, &h, sizeof(h));
   if (len)
      memcpy(q->data + tail + sizeof(h), s, len);
   q->tail = tail + need;
   return true;
}

static bool link_net_queue_first(struct link_net_queue *q, struct link_net_queued *h)
{
   if (q->head == q->tail)
      return false;
   memcpy(h, q->data + q->head, sizeof(*h));
   if (h->len == LINK_NET_WRAP)
   {
      q->head = 0;
      if (q->head == q->tail)
         return false;
      memcpy(h, q->data, sizeof(*h));
   }
   return true;
}

/* An instant of a peer's clock, on the port's: the first tick at or after
 * it, and the delay. */
static uint64_t link_net_lands(const struct link_net_port *p,
      const struct link_net_queue *q, uint64_t tick)
{
   uint64_t seconds = tick / q->rate;
   uint64_t rest    = tick % q->rate;
   if (q->rate != p->desc.rate)
      tick = seconds * p->desc.rate
           + (rest * p->desc.rate + q->rate - 1) / q->rate;
   return p->anchor + tick + p->delay;
}

/* The message that lands first: of two at one tick, the lower index's */
static struct link_net_queue *link_net_first(struct link_net_port *p,
      struct link_net_queued *h, uint64_t *tick, unsigned *from)
{
   struct link_net_queue *best = NULL;
   struct link_net_queued one;
   unsigned i;
   if (!p->bus || !p->anchored)
      return NULL;
   for (i = 0; i < p->bus->count; i++)
   {
      uint64_t at;
      if (     (int)i == p->bus->self || !p->bus->peer[i].rate
            || !link_net_queue_first(&p->bus->peer[i], &one))
         continue;
      at = link_net_lands(p, &p->bus->peer[i], one.stamp);
      if (at >= p->grant || (best && at >= *tick))
         continue;
      best  = &p->bus->peer[i];
      *h    = one;
      *tick = at;
      *from = i;
   }
   return best;
}

/* ---- groups -------------------------------------------------------- */

static void link_net_group_clear(struct link_net_group *g)
{
   unsigned b, i;
   for (b = 0; b < LINK_NET_PORTS; b++)
      for (i = 0; i < LINK_NET_PLAYERS; i++)
         free(g->bus[b].peer[i].data);
   memset(g, 0, sizeof(*g));
}

/* Off every bus. The core hears of it with its next advance. */
static void link_net_part(link_net_t *n)
{
   unsigned i;
   for (i = 0; i < LINK_NET_PORTS; i++)
   {
      struct link_net_port *p = &n->port[i];
      if (p->bus)
         p->changed = true;
      p->bus      = NULL;
      p->anchored = false;
      p->grant    = RETRO_LINK_UNBOUNDED;
   }
   if (n->now)
      link_net_group_clear(n->now);
   n->now      = NULL;
   n->released = false;
}

static struct link_net_port *link_net_port_find(link_net_t *n, unsigned number)
{
   unsigned i;
   for (i = 0; i < LINK_NET_PORTS; i++)
      if (n->port[i].attached && n->port[i].desc.number == number)
         return &n->port[i];
   return NULL;
}

/* Protocols whose messages are whole packets, answered in milliseconds: a
 * later one is a longer cable. The rest clock bits, and are not delayed. */
static bool link_net_takes_delay(const char *protocol)
{
   static const char *const packets[] = {
      RETRO_LINK_PROTOCOL_PS2_ILINK_1394, "psp-adhoc", "doom-net",
      "quake-dgram", "quake3-net"
   };
   unsigned i;
   for (i = 0; i < sizeof(packets) / sizeof(packets[0]); i++)
      if (!strcmp(protocol, packets[i]))
         return true;
   return false;
}

static void link_net_join(link_net_t *n)
{
   struct link_net_group *g = n->next;
   unsigned b, i;

   n->now    = g;
   n->next   = NULL;
   n->parted = false;
   for (b = 0; b < g->buses; b++)
   {
      struct link_net_port *p = link_net_port_find(n, g->bus[b].number);
      if (!p || p->bus || g->bus[b].self < 0)
         continue;
      p->bus     = &g->bus[b];
      p->changed = true;
      p->delay   = 0;
   }
   link_net_record(n, LINK_NET_START, 5 + LINK_NET_PORTS * 9);
   link_net_put(n, g->epoch, 4);
   for (b = i = 0; i < LINK_NET_PORTS; i++)
      b += n->port[i].bus != NULL;
   link_net_put(n, b, 1);
   for (i = 0; i < LINK_NET_PORTS; i++)
      if (n->port[i].bus)
      {
         link_net_put(n, n->port[i].desc.number, 1);
         link_net_put(n, n->port[i].desc.rate, 8);
      }
   link_net_flush(n, LINK_NET_ALL);
   g->started |= 1U << n->self;
}

/* ---- the host's roster --------------------------------------------- */

static void link_net_read_roster(link_net_t *n, struct link_net_reader *r);

static void link_net_send_roster(link_net_t *n)
{
   struct link_net_player *host = &n->player[0];
   struct link_net_reader r;
   unsigned i, k, j, buses = 0;
   size_t start, at;

   link_net_flush(n, LINK_NET_ALL);
   n->roster_changed = false;
   link_net_put(n, LINK_NET_ROSTER, 1);
   start = n->out_len;
   link_net_put(n, ++n->epoch, 4);
   at    = n->out_len;
   link_net_put(n, 0, 1);
   for (i = 0; i < host->ports; i++)
   {
      unsigned count = 0;
      unsigned most  = LINK_NET_PLAYERS;
      size_t   mark  = n->out_len;
      link_net_put(n, host->desc[i].number, 1);
      link_net_put(n, 0, 1);
      for (k = 0; k < LINK_NET_PLAYERS; k++)
      {
         const struct link_net_player *q = &n->player[k];
         if (!q->here)
            continue;
         for (j = 0; j < q->ports; j++)
         {
            unsigned limit = q->desc[j].max_ports;
            if (     q->desc[j].number != host->desc[i].number
                  || strcmp(q->desc[j].protocol, host->desc[i].protocol))
               continue;
            if (!limit || limit > most)
               limit = most;
            if (count < limit)
            {
               link_net_put(n, k, 2);
               count++;
               most = limit;
            }
            break;
         }
      }
      if (count < 2)
         n->out_len = mark;
      else
      {
         n->out[mark + 1] = (unsigned char)count;
         buses++;
      }
   }
   n->out[at] = (unsigned char)buses;
   r.s        = n->out + start;
   r.left     = n->out_len - start;
   r.bad      = false;
   link_net_read_roster(n, &r);
   link_net_flush(n, LINK_NET_ALL);
}

/* The next group, on both sides. Whoever is in a frame of the last one
 * finishes it unbounded: its peers have stopped, or will. */
static void link_net_read_roster(link_net_t *n, struct link_net_reader *r)
{
   struct link_net_group *g = n->now == &n->group[0] ? &n->group[1] : &n->group[0];
   unsigned b, i;

   link_net_group_clear(g);
   n->next     = g;
   n->released = n->now != NULL;
   n->gave_up  = false;
   g->epoch    = (uint32_t)link_net_get(r, 4);
   g->buses    = (unsigned)link_net_get(r, 1);
   if (g->buses > LINK_NET_PORTS)
      r->bad = true;
   for (b = 0; b < g->buses && !r->bad; b++)
   {
      struct link_net_bus *bus = &g->bus[b];
      bus->number = (unsigned)link_net_get(r, 1);
      bus->count  = (unsigned)link_net_get(r, 1);
      bus->self   = -1;
      if (bus->count > LINK_NET_PLAYERS)
      {
         bus->count = 0;
         r->bad     = true;
      }
      for (i = 0; i < bus->count; i++)
      {
         struct link_net_queue *q = &bus->peer[i];
         q->player = (uint16_t)link_net_get(r, 2);
         if (q->player >= LINK_NET_PLAYERS)
         {
            r->bad = true;
            break;
         }
         g->players |= 1U << q->player;
         if (q->player == n->self)
            bus->self = (int)i;
      }
      if (bus->self < 0 || r->bad)
         continue;
      for (i = 0; i < bus->count; i++)
         if (     (int)i != bus->self
               && !(bus->peer[i].data = (unsigned char*)malloc(LINK_NET_QUEUE)))
            r->bad = true;
   }
   if (r->bad || !(g->players & (1U << n->self)))
   {
      link_net_group_clear(g);
      n->next = NULL;
   }
}

/* ---- records ------------------------------------------------------- */

static struct link_net_group *link_net_group_of(link_net_t *n, uint32_t epoch)
{
   if (n->now && n->now->epoch == epoch)
      return n->now;
   if (n->next && n->next->epoch == epoch)
      return n->next;
   return NULL;
}

static struct link_net_queue *link_net_peer(struct link_net_group *g,
      unsigned number, uint16_t player, struct link_net_bus **bus)
{
   unsigned b, i;
   for (b = 0; g && b < g->buses; b++)
      if (g->bus[b].number == number && g->bus[b].self >= 0)
         for (i = 0; i < g->bus[b].count; i++)
            if (g->bus[b].peer[i].player == player && g->bus[b].peer[i].data)
            {
               *bus = &g->bus[b];
               return &g->bus[b].peer[i];
            }
   return NULL;
}

static void link_net_read_hello(link_net_t *n, struct link_net_reader *r, uint16_t from)
{
   struct link_net_player p;
   unsigned i;
   memset(&p, 0, sizeof(p));
   if (link_net_get(r, 4) != LINK_NET_MAGIC || link_net_get(r, 1) != LINK_NET_VERSION)
   {
      r->bad = true;
      return;
   }
   p.here  = true;
   p.ports = (unsigned)link_net_get(r, 1);
   if (p.ports > LINK_NET_PORTS)
      r->bad = true;
   for (i = 0; i < p.ports && !r->bad; i++)
   {
      const unsigned char *s;
      p.desc[i].number    = (unsigned)link_net_get(r, 1);
      p.desc[i].max_ports = (unsigned)link_net_get(r, 1);
      if ((s = link_net_take(r, LINK_NET_PROTOCOL)))
         memcpy(p.desc[i].protocol, s, LINK_NET_PROTOCOL - 1);
   }
   if (r->bad || n->self || !from || from >= LINK_NET_PLAYERS)
      return;
   n->player[from]   = p;
   n->roster_changed = true;
}

static void link_net_read_start(link_net_t *n, struct link_net_reader *r, uint16_t from)
{
   struct link_net_group *g = link_net_group_of(n, (uint32_t)link_net_get(r, 4));
   unsigned ports           = (unsigned)link_net_get(r, 1);
   while (ports-- && !r->bad)
   {
      struct link_net_bus *bus;
      unsigned number          = (unsigned)link_net_get(r, 1);
      uint64_t rate            = link_net_get(r, 8);
      struct link_net_queue *q = link_net_peer(g, number, from, &bus);
      if (q && rate && rate <= 0xFFFFFFFFUL)
         q->rate = rate;
   }
   if (g && !r->bad)
      g->started |= 1U << from;
}

static void link_net_read_data(link_net_t *n, struct link_net_reader *r, uint16_t from)
{
   struct link_net_bus *bus = NULL;
   struct link_net_group *g = link_net_group_of(n, (uint32_t)link_net_get(r, 4));
   unsigned number          = (unsigned)link_net_get(r, 1);
   unsigned to              = (unsigned)link_net_get(r, 1);
   uint64_t stamp           = link_net_get(r, 8);
   uint32_t len             = (uint32_t)link_net_get(r, 2);
   const unsigned char *s   = link_net_take(r, len);
   struct link_net_queue *q = link_net_peer(g, number, from, &bus);
   struct link_net_port *p;

   if (r->bad || !q || len > RETRO_LINK_MAX_PAYLOAD || stamp < q->promise
         || (to != RETRO_LINK_BROADCAST && (int)to != bus->self))
      return;
   if (link_net_queue_push(q, stamp, s, len) && (p = link_net_port_find(n, number)))
      p->arrived = true;
}

static bool link_net_record_read(link_net_t *n, struct link_net_reader *r, uint16_t from)
{
   struct link_net_group *g;
   switch (link_net_get(r, 1))
   {
      case LINK_NET_HELLO:
         link_net_read_hello(n, r, from);
         break;
      case LINK_NET_ROSTER:
         if (from || !n->self)
            return false;
         link_net_read_roster(n, r);
         break;
      case LINK_NET_START:
         link_net_read_start(n, r, from);
         break;
      case LINK_NET_PING:
      {
         uint32_t ping = (uint32_t)link_net_get(r, 4);
         unsigned char pong[5];
         unsigned i;
         pong[0] = LINK_NET_PONG;
         for (i = 0; i < 4; i++)
            pong[1 + i] = (unsigned char)(ping >> (i * 8));
         if (!r->bad)
            n->io.link_send(n->io.user, pong, sizeof(pong), from);
         break;
      }
      case LINK_NET_PONG:
         if (link_net_get(r, 4) == n->ping && n->ping && !r->bad)
         {
            uint64_t took = n->io.usec(n->io.user) - n->pinged;
            if (took < n->trip)
               n->trip = (unsigned)took;
            n->ping = 0;
         }
         break;
      case LINK_NET_GO:
         g = link_net_group_of(n, (uint32_t)link_net_get(r, 4));
         if (g && !from)
         {
            g->delay = (unsigned)link_net_get(r, 4);
            g->go    = !r->bad;
         }
         else
            link_net_get(r, 4);
         break;
      case LINK_NET_PROMISE:
      {
         struct link_net_bus *bus;
         struct link_net_queue *q;
         uint64_t tick;
         unsigned number;
         g      = link_net_group_of(n, (uint32_t)link_net_get(r, 4));
         number = (unsigned)link_net_get(r, 1);
         tick   = link_net_get(r, 8);
         if (!r->bad && (q = link_net_peer(g, number, from, &bus)) && tick > q->promise)
            q->promise = tick;
         break;
      }
      case LINK_NET_DATA:
         link_net_read_data(n, r, from);
         break;
      default:
         return false;
   }
   return !r->bad;
}

void link_net_receive(link_net_t *n, const void *buf, size_t len, uint16_t from)
{
   struct link_net_reader r;
   r.s    = (const unsigned char*)buf;
   r.left = len;
   r.bad  = false;
   if (!n->on || from >= LINK_NET_PLAYERS || from == n->self)
      return;
   if (!n->self)
      n->heard[from] = n->io.usec(n->io.user);
   while (r.left && link_net_record_read(n, &r, from))
      ;
}

/* ---- waiting ------------------------------------------------------- */

/* Off the link, and the host makes a new one of those who still speak. One
 * who was silent gives up as well when it goes on, and asks to be let in. */
static void link_net_give_up(link_net_t *n)
{
   unsigned i;
   n->released = true;
   n->gave_up  = true;
   if (n->self)
      n->ports_changed = true;
   else
      for (i = 1; i < LINK_NET_PLAYERS; i++)
         if (n->player[i].here && n->heard[i] < n->patience)
         {
            n->player[i].here = false;
            n->roster_changed = true;
         }
}

/* One turn of a wait: false when there is nothing more to wait for */
static bool link_net_turn(link_net_t *n)
{
   if (!n->on || !n->now || n->released)
      return false;
   if (!n->io.wait(n->io.user))
   {
      n->released = true;
      return false;
   }
   n->io.poll(n->io.user);
   if (n->io.usec(n->io.user) - n->patience > LINK_NET_PATIENCE)
      link_net_give_up(n);
   return n->on && n->now && !n->released;
}

/* The start of a group: every console is here, held in its first advance,
 * and answers the host's pings at once. */
static bool link_net_begin(link_net_t *n)
{
   struct link_net_group *g = n->now;
   unsigned i;

   n->io.poll(n->io.user);
   if (n->self)
   {
      while (!g->go)
         if (!link_net_turn(n))
            return false;
   }
   else
   {
      unsigned k, one_way = 0;
      while ((g->started & g->players) != g->players)
         if (!link_net_turn(n))
            return false;
      for (k = 1; k < LINK_NET_PLAYERS; k++)
      {
         if (!(g->players & (1U << k)))
            continue;
         n->trip = LINK_NET_PATIENCE;
         for (i = 0; i < LINK_NET_PINGS; i++)
         {
            n->ping   = (g->epoch << 8) | (k << 3) | (i + 1);
            n->pinged = n->io.usec(n->io.user);
            link_net_put(n, LINK_NET_PING, 1);
            link_net_put(n, n->ping, 4);
            link_net_flush(n, (uint16_t)k);
            while (n->ping)
               if (!link_net_turn(n))
                  return false;
         }
         if (n->trip / 2 > one_way)
            one_way = n->trip / 2;
      }
      /* two other players hear each other through this one */
      if (g->players & (g->players - 1) & ((g->players & (g->players - 1)) - 1))
         one_way *= 2;
      g->delay = one_way > LINK_NET_DELAY_MAX / LINK_NET_SPREAD
         ? LINK_NET_DELAY_MAX : one_way * LINK_NET_SPREAD;
      g->go    = true;
      link_net_record(n, LINK_NET_GO, 8);
      link_net_put(n, g->epoch, 4);
      link_net_put(n, g->delay, 4);
      link_net_flush(n, LINK_NET_ALL);
   }
   for (i = 0; i < LINK_NET_PORTS; i++)
   {
      struct link_net_port *p = &n->port[i];
      if (p->bus && link_net_takes_delay(p->desc.protocol))
         p->delay = (g->delay * p->desc.rate + 999999) / 1000000;
   }
   return true;
}

/* Whether every peer has promised silence up to tick */
static bool link_net_clear_to(const struct link_net_port *p, uint64_t tick)
{
   unsigned i;
   for (i = 0; i < p->bus->count; i++)
   {
      const struct link_net_queue *q = &p->bus->peer[i];
      if ((int)i != p->bus->self
            && (!q->rate || link_net_lands(p, q, q->promise) < tick))
         return false;
   }
   return true;
}

static bool link_net_clear(struct retro_link_wait *const *w, unsigned count)
{
   unsigned i;
   for (i = 0; i < count; i++)
   {
      const struct link_net_port *p = (const struct link_net_port*)w[i]->handle;
      if (p->bus && p->want > p->local && !link_net_clear_to(p, p->want))
         return false;
   }
   return true;
}

static uint32_t link_net_reports(link_net_t *n, struct link_net_port *p)
{
   struct link_net_queued h;
   uint64_t tick;
   unsigned from;
   uint32_t wake = 0;
   if (n->released && p->bus)
      return RETRO_LINK_WAKE_DETACHED;
   if (p->changed)
      wake |= RETRO_LINK_WAKE_TOPOLOGY;
   if (p->arrived && link_net_first(p, &h, &tick, &from))
   {
      wake      |= RETRO_LINK_WAKE_MESSAGE;
      p->arrived = false;
   }
   p->changed = false;
   return wake;
}

static void link_net_wait_all(struct retro_link_wait *const *w, unsigned count)
{
   link_net_t *n = count ? ((struct link_net_port*)w[0]->handle)->net : NULL;
   unsigned i;

   if (!n)
      return;
   for (i = 0; i < count; i++)
   {
      struct link_net_port *p = (struct link_net_port*)w[i]->handle;
      uint64_t local          = w[i]->local_tick;
      uint64_t safe           = w[i]->safe_tick;
      bool first              = false;
      if (safe < local)
         safe = local;
      if (p->bus && !p->anchored)
      {
         p->anchor   = local;
         p->safe     = p->stamp = local;
         p->anchored = first = true;
      }
      /* Loaded or reset between two frames: the numbering moved, not time */
      else if (p->bus && p->edge && local != p->local)
      {
         p->anchor += local - p->local;
         p->safe   += local - p->local;
         p->stamp  += local - p->local;
      }
      p->edge  = false;
      p->local = local;
      p->want  = w[i]->request_tick;
      if (!p->bus || n->released)
         continue;
      if (safe > p->safe || first)
      {
         p->safe = safe;
         link_net_record(n, LINK_NET_PROMISE, 13);
         link_net_put(n, n->now->epoch, 4);
         link_net_put(n, p->desc.number, 1);
         link_net_put(n, safe - p->anchor, 8);
      }
      /* No request passes the promise, so of a bus's ports some port's
       * can always be granted. */
      if (p->want > p->safe)
         p->want = p->safe;
      if (p->want < local)
         p->want = local;
   }
   link_net_flush(n, LINK_NET_ALL);

   if (n->now && !n->released)
   {
      n->patience = n->io.usec(n->io.user);
      if (n->now->go || link_net_begin(n))
         while (!link_net_clear(w, count))
         {
            /* what is here already first */
            n->io.poll(n->io.user);
            if (!n->now || n->released || link_net_clear(w, count) || !link_net_turn(n))
               break;
         }
   }

   for (i = 0; i < count; i++)
   {
      struct link_net_port *p = (struct link_net_port*)w[i]->handle;
      uint32_t asked          = w[i]->wake_flags;
      p->grant                = !p->bus || n->released ? RETRO_LINK_UNBOUNDED : p->want;
      w[i]->grant             = p->grant;
      w[i]->wake_flags        = asked ? link_net_reports(n, p) : 0;
   }
}

/* ---- the interface ------------------------------------------------- */

static uint64_t RETRO_CALLCONV link_net_iface_advance(retro_link_port_t *handle,
      uint64_t local_tick, uint64_t safe_tick, uint64_t request_tick,
      uint32_t *wake_flags)
{
   struct retro_link_wait w;
   struct retro_link_wait *one = &w;
   if (!handle)
      return RETRO_LINK_UNBOUNDED;
   w.handle       = handle;
   w.local_tick   = local_tick;
   w.safe_tick    = safe_tick;
   w.request_tick = request_tick;
   w.grant        = RETRO_LINK_UNBOUNDED;
   w.wake_flags   = wake_flags ? RETRO_LINK_WAKE_MESSAGE : 0;
   link_net_wait_all(&one, 1);
   if (wake_flags)
      *wake_flags = w.wake_flags;
   return w.grant;
}

static void RETRO_CALLCONV link_net_iface_advance_multi(
      struct retro_link_wait *const *waits, unsigned count)
{
   link_net_wait_all(waits, count);
}

static retro_link_port_t *RETRO_CALLCONV link_net_iface_attach(unsigned number,
      const char *protocol_id, uint64_t clock_rate)
{
   link_net_t *n           = link_net_asked;
   struct link_net_port *p = NULL;
   unsigned i;

   if (     !n || !protocol_id || !clock_rate || clock_rate > 0xFFFFFFFFUL
         || number > 0xFF || strlen(protocol_id) >= LINK_NET_PROTOCOL
         || link_net_port_find(n, number))
      return NULL;
   for (i = 0; i < LINK_NET_PORTS && !p; i++)
      if (!n->port[i].attached)
         p = &n->port[i];
   if (!p)
      return NULL;
   memset(p, 0, sizeof(*p));
   p->net         = n;
   p->attached    = true;
   p->grant       = RETRO_LINK_UNBOUNDED;
   p->desc.number = number;
   p->desc.rate   = clock_rate;
   strcpy(p->desc.protocol, protocol_id);
   for (i = 0; i < n->listed_count; i++)
      if (n->listed[i].number == number)
         p->desc.max_ports = n->listed[i].max_ports;
   n->ports_changed = true;
   return (retro_link_port_t*)p;
}

static void RETRO_CALLCONV link_net_iface_detach(retro_link_port_t *handle)
{
   struct link_net_port *p = (struct link_net_port*)handle;
   if (!p)
      return;
   /* the others are told by a new roster */
   if (p->bus)
      p->net->released   = true;
   p->net->ports_changed = true;
   p->bus                = NULL;
   p->attached           = false;
}

static int RETRO_CALLCONV link_net_iface_peers(retro_link_port_t *handle, unsigned *count)
{
   const struct link_net_port *p = (const struct link_net_port*)handle;
   if (count)
      *count = p && p->bus ? p->bus->count : 0;
   return p && p->bus ? p->bus->self : -1;
}

static bool RETRO_CALLCONV link_net_iface_send(retro_link_port_t *handle,
      uint64_t tick, unsigned to, const void *buf, size_t len)
{
   struct link_net_port *p = (struct link_net_port*)handle;
   link_net_t *n;
   if (     !p || !p->bus || !p->anchored || len > RETRO_LINK_MAX_PAYLOAD || (len && !buf)
         || (to != RETRO_LINK_BROADCAST
            && (to >= p->bus->count || (int)to == p->bus->self)))
      return false;
   n = p->net;
   if (n->released)
      return true;
   if (tick < p->safe)
      tick = p->safe;
   if (tick < p->stamp)
      tick = p->stamp;
   p->stamp = tick;
   link_net_record(n, LINK_NET_DATA, 16 + len);
   link_net_put(n, n->now->epoch, 4);
   link_net_put(n, p->desc.number, 1);
   link_net_put(n, to, 1);
   link_net_put(n, tick - p->anchor, 8);
   link_net_put(n, len, 2);
   if (len)
      memcpy(n->out + n->out_len, buf, len);
   n->out_len += len;
   return true;
}

static const void *RETRO_CALLCONV link_net_iface_peek(retro_link_port_t *handle,
      uint64_t *tick, unsigned *from, size_t *len)
{
   struct link_net_port *p = (struct link_net_port*)handle;
   struct link_net_queued h;
   struct link_net_queue *q;
   uint64_t at    = 0;
   unsigned index = 0;
   if (!p || !(q = link_net_first(p, &h, &at, &index)))
   {
      if (len)
         *len = 0;
      return NULL;
   }
   if (tick)
      *tick = at;
   if (from)
      *from = index;
   if (len)
      *len  = h.len;
   return q->data + q->head + sizeof(h);
}

static bool RETRO_CALLCONV link_net_iface_recv(retro_link_port_t *handle,
      uint64_t *tick, unsigned *from, void *buf, size_t *len)
{
   struct link_net_port *p = (struct link_net_port*)handle;
   struct link_net_queued h;
   struct link_net_queue *q;
   uint64_t at    = 0;
   unsigned index = 0;
   if (!p || !(q = link_net_first(p, &h, &at, &index)))
   {
      if (len)
         *len = 0;
      return false;
   }
   if (buf)
   {
      /* too long for the buffer: it stays, and its length is told */
      if (!len || *len < h.len)
      {
         if (len)
            *len = h.len;
         return false;
      }
      memcpy(buf, q->data + q->head + sizeof(h), h.len);
   }
   if (tick)
      *tick = at;
   if (from)
      *from = index;
   if (len)
      *len  = h.len;
   q->head += LINK_NET_ALIGN(sizeof(h) + h.len);
   return true;
}

bool link_net_environment(link_net_t *n, void *data)
{
   struct retro_link_interface *l = (struct retro_link_interface*)data;
   unsigned i;
   if (!n || !l || !l->interface_version)
      return false;
   link_net_asked  = n;
   n->listed_count = 0;
   for (i = 0; l->ports && l->ports[i] && n->listed_count < LINK_NET_PORTS; i++)
   {
      n->listed[n->listed_count].number      = l->ports[i]->port;
      n->listed[n->listed_count++].max_ports = l->ports[i]->max_ports > 0xFF
         ? 0 : l->ports[i]->max_ports;
   }
   if (l->interface_version > RETRO_LINK_INTERFACE_VERSION)
      l->interface_version = RETRO_LINK_INTERFACE_VERSION;
   l->attach        = link_net_iface_attach;
   l->detach        = link_net_iface_detach;
   l->peers         = link_net_iface_peers;
   l->send_msg      = link_net_iface_send;
   l->recv_msg      = link_net_iface_recv;
   l->advance       = link_net_iface_advance;
   l->advance_multi = link_net_iface_advance_multi;
   l->peek          = link_net_iface_peek;
   return true;
}

/* ---- the session --------------------------------------------------- */

void link_net_start(link_net_t *n, uint16_t self)
{
   link_net_stop(n);
   memset(n->player, 0, sizeof(n->player));
   n->self           = self;
   n->on             = self < LINK_NET_PLAYERS;
   n->ports_changed  = true;
   n->roster_changed = false;
   n->gave_up        = false;
   n->parted         = true;
}

void link_net_stop(link_net_t *n)
{
   n->on      = false;
   n->out_len = 0;
   /* inside a frame it is let run out; between two it is over */
   link_net_part(n);
   if (n->next)
      link_net_group_clear(n->next);
   n->next    = NULL;
}

void link_net_left(link_net_t *n, uint16_t player)
{
   if (n->self || player >= LINK_NET_PLAYERS || !n->player[player].here)
      return;
   n->player[player].here = false;
   n->roster_changed      = true;
   if (n->now && (n->now->players & (1U << player)))
      n->released         = true;
}

/* What this console has: to the host, or into its own list */
static void link_net_hello(link_net_t *n)
{
   struct link_net_player *me = &n->player[0];
   unsigned i, count = 0;

   n->ports_changed = false;
   for (i = 0; i < LINK_NET_PORTS; i++)
      count += n->port[i].attached;
   if (!n->self)
   {
      me->here  = true;
      me->ports = 0;
      for (i = 0; i < LINK_NET_PORTS; i++)
         if (n->port[i].attached)
            me->desc[me->ports++] = n->port[i].desc;
      n->roster_changed = true;
      return;
   }
   link_net_flush(n, LINK_NET_ALL);
   link_net_put(n, LINK_NET_HELLO, 1);
   link_net_put(n, LINK_NET_MAGIC, 4);
   link_net_put(n, LINK_NET_VERSION, 1);
   link_net_put(n, count, 1);
   for (i = 0; i < LINK_NET_PORTS; i++)
   {
      if (!n->port[i].attached)
         continue;
      link_net_put(n, n->port[i].desc.number, 1);
      link_net_put(n, n->port[i].desc.max_ports, 1);
      memcpy(n->out + n->out_len, n->port[i].desc.protocol, LINK_NET_PROTOCOL);
      n->out_len += LINK_NET_PROTOCOL;
   }
   link_net_flush(n, 0);
}

void link_net_edge(link_net_t *n)
{
   unsigned i;
   if (!n->on)
      return;
   for (i = 0; i < LINK_NET_PORTS; i++)
      n->port[i].edge = true;
   if (n->ports_changed)
      link_net_hello(n);
   if (!n->self && n->roster_changed)
      link_net_send_roster(n);
   /* One frame off the cable between two groups, so that a core sees a
    * change even where its place and the count are the same. */
   if (n->released || (n->now && n->next))
   {
      link_net_part(n);
      n->parted = false;
      return;
   }
   if (n->next && !n->now)
   {
      if (n->parted)
         link_net_join(n);
      n->parted = true;
   }
}

void link_net_unload(link_net_t *n)
{
   unsigned i;
   for (i = 0; i < LINK_NET_PORTS; i++)
      if (n->port[i].attached)
         link_net_iface_detach((retro_link_port_t*)&n->port[i]);
   n->listed_count = 0;
}

unsigned link_net_joined(const link_net_t *n)
{
   unsigned i, count = 0;
   if (!n->now || !n->now->go || n->released)
      return 0;
   for (i = 0; i < LINK_NET_PLAYERS; i++)
      count += (n->now->players >> i) & 1;
   return count;
}

unsigned link_net_delay(const link_net_t *n)
{
   return n->now ? n->now->delay : 0;
}

bool link_net_gave_up(const link_net_t *n)
{
   return n->gave_up;
}

link_net_t *link_net_new(const struct link_net_io *io)
{
   link_net_t *n = (link_net_t*)calloc(1, sizeof(*n));
   if (n)
      n->io = *io;
   return n;
}

void link_net_free(link_net_t *n)
{
   if (!n)
      return;
   if (link_net_asked == n)
      link_net_asked = NULL;
   link_net_group_clear(&n->group[0]);
   link_net_group_clear(&n->group[1]);
   free(n);
}
