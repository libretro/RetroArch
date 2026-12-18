/* link/link_sched.c over the bus, with fake consoles: plain run functions
 * that make the link calls a core makes, get the interface inside
 * link_sched_enter and keep what they saw for the test to read. Ticks at
 * 61440, so a frame is 1024 ticks, unless a test says otherwise. */

#include <stdio.h>
#include <string.h>

#include <libco.h>
#include <link/link_sched.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#ifndef LINK_SCHED_TEST_STACK
#define LINK_SCHED_TEST_STACK 0
#endif

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

#define FX_MAX     4
#define FX_RATE    61440
#define FX_ASK     (~(uint32_t)0)
#define FX_ORDERS  18 /* lowest, reversed, shuffled with seeds 1 to 16 */
#define FX_FNV     ((((uint64_t)0x100UL) << 32) | 0x1B3UL)

struct fx_console
{
   struct retro_link_interface link; /* as the environment call gave it */
   retro_link_port_t *h;             /* port 0 */
   retro_link_port_t *h1;            /* port 1, where a test attaches one */
   unsigned index;
   uint64_t span;                    /* ticks a frame */
   uint64_t tick;                    /* at the edge the session stands at */
   unsigned runs;                    /* retro_run calls begun */
   unsigned finished;                /* and returned */
   uint64_t sum;                     /* of the messages received */
   unsigned received;
   unsigned steps, ahead;            /* fx_span_run: steps a frame, promise steps past a request */
   uint64_t passed;                  /* the furthest tick granted and run to */
   unsigned late;                    /* messages received below passed */
   unsigned char sender[FX_MAX];     /* fx_span_run: by from, 1 + the console its first message came from */
   unsigned clash;                   /* messages whose from named another console before */
   unsigned detach_at, attach_at;    /* fx_span_run: 1 + the frame it detaches, attaches again in */
   unsigned quiet_from, quiet_to;    /* fx_span_run: the frames it sends nothing in */
};

static link_bus_t *fx_bus;
static link_sched_t *fx_sched;
static struct fx_console fx_c[FX_MAX];
static struct retro_link_port_info fx_list[FX_MAX][2];
static const struct retro_link_port_info *fx_ptrs[FX_MAX][3];

static bool fx_linked(const struct retro_link_interface *link)
{
   return link->attach && link->detach && link->peers && link->send_msg
      && link->recv_msg && link->advance && link->advance_multi && link->peek;
}

static void fx_new(unsigned n, link_sched_run_t run)
{
   unsigned c;
   memset(fx_c, 0, sizeof(fx_c));
   memset(fx_list, 0, sizeof(fx_list));
   memset(fx_ptrs, 0, sizeof(fx_ptrs));
   fx_bus   = link_bus_new(n);
   fx_sched = link_sched_new(fx_bus);
   CHECK(fx_bus != NULL && fx_sched != NULL);
   /* run_frame_resets_journal reads what was sent */
   link_bus_set_journal(fx_bus, true);
   for (c = 0; c < n; c++)
   {
      fx_c[c].index = c;
      fx_c[c].span  = FX_RATE / 60;
      CHECK(link_sched_add(fx_sched, run, &fx_c[c], LINK_SCHED_TEST_STACK) == (int)c);
   }
}

/* Console c attaches port 0 of its list inside link_sched_enter */
static void fx_attach_now(unsigned c)
{
   struct fx_console *k = &fx_c[c];
   link_sched_enter(fx_sched, c);
   if (fx_linked(&k->link))
      k->h = k->link.attach(0, fx_list[c][0].protocol_id, fx_list[c][0].clock_rate);
   CHECK(k->h != NULL);
   link_sched_leave(fx_sched);
}

/* Console c gets the interface inside link_sched_enter, giving a port
 * list of port 0, and attaches it there if attach is set */
static void fx_join_port(unsigned c, const char *protocol, uint64_t rate,
      unsigned max_ports, unsigned flags, bool attach)
{
   struct fx_console *k           = &fx_c[c];
   struct retro_link_port_info *e = &fx_list[c][0];
   e->port        = 0;
   e->protocol_id = protocol;
   e->desc        = "Link";
   e->clock_rate  = rate;
   e->max_ports   = max_ports;
   e->flags       = flags;
   k->span        = rate / 60;
   fx_ptrs[c][0]  = e;
   link_sched_enter(fx_sched, c);
   memset(&k->link, 0, sizeof(k->link));
   k->link.interface_version = RETRO_LINK_INTERFACE_VERSION;
   k->link.ports             = fx_ptrs[c];
   CHECK(link_sched_environment(fx_sched, &k->link));
   link_sched_leave(fx_sched);
   if (attach)
      fx_attach_now(c);
}

static void fx_join(unsigned c, uint64_t rate, unsigned max_ports)
{
   fx_join_port(c, "test-cable", rate, max_ports, 0, true);
}

/* n consoles at 61440 on one cable bus */
static void fx_session(unsigned n, link_sched_run_t run)
{
   unsigned c;
   fx_new(n, run);
   for (c = 0; c < n; c++)
      fx_join(c, FX_RATE, n);
   for (c = 1; c < n; c++)
      CHECK(link_bus_cable(fx_bus, c - 1, 0, c, 0));
}

static void fx_free(void)
{
   link_sched_free(fx_sched);
   link_bus_free(fx_bus);
   fx_sched = NULL;
   fx_bus   = NULL;
}

static void fx_set_pick(unsigned order)
{
   if (order == 0)
      link_sched_set_pick(fx_sched, LINK_SCHED_PICK_LOWEST, 0);
   else if (order == 1)
      link_sched_set_pick(fx_sched, LINK_SCHED_PICK_REVERSED, 0);
   else
      link_sched_set_pick(fx_sched, LINK_SCHED_PICK_SHUFFLED, order - 1);
}

static struct link_sched_stats fx_stats(void)
{
   struct link_sched_stats st;
   memset(&st, 0, sizeof(st));
   link_sched_get_stats(fx_sched, &st);
   return st;
}

static uint64_t fx_adv(struct fx_console *k, uint64_t local, uint64_t safe,
      uint64_t request, uint32_t *flags)
{
   return k->link.advance(k->h, local, safe, request, flags);
}

/* The frame-end publish, promising ahead ticks past the frame end; the
 * console then stands at the next edge */
static void fx_end(struct fx_console *k, uint64_t ahead)
{
   uint64_t end = k->tick + k->span;
   fx_adv(k, end, end + ahead, end, NULL);
   k->tick = end;
}

static void fx_idle_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   k->runs++;
   k->finished++;
}

static void fx_plain_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   k->runs++;
   fx_adv(k, k->tick, k->tick + 64, k->tick, NULL);
   fx_end(k, 64);
   k->finished++;
}

static void env_call_versions(void)
{
   struct retro_link_interface link;
   fx_new(1, fx_idle_run);
   link_sched_enter(fx_sched, 0);
   CHECK(!link_sched_environment(fx_sched, NULL));
   memset(&link, 0, sizeof(link));
   CHECK(!link_sched_environment(fx_sched, &link));
   CHECK(!link.attach);
   link.interface_version = 1;
   CHECK(link_sched_environment(fx_sched, &link));
   CHECK(link.interface_version == 1);
   CHECK(fx_linked(&link));
   memset(&link, 0, sizeof(link));
   link.interface_version = 7;
   CHECK(link_sched_environment(fx_sched, &link));
   CHECK(link.interface_version == 1);
   CHECK(fx_linked(&link));
   /* The port list reaches the bus */
   fx_list[0][0].port        = 0;
   fx_list[0][0].protocol_id = "test-cable";
   fx_list[0][0].clock_rate  = FX_RATE;
   fx_ptrs[0][0]             = &fx_list[0][0];
   link.ports                = fx_ptrs[0];
   CHECK(link_sched_environment(fx_sched, &link));
   if (fx_linked(&link))
   {
      CHECK(!link.attach(0, "test-cable", 60000));
      CHECK(link.attach(0, "test-cable", FX_RATE) != NULL);
   }
   link_sched_leave(fx_sched);
   fx_free();
}

static void env_needs_a_console(void)
{
   struct retro_link_interface link;
   fx_new(1, fx_idle_run);
   memset(&link, 0, sizeof(link));
   link.interface_version = RETRO_LINK_INTERFACE_VERSION;
   CHECK(!link_sched_environment(fx_sched, &link));
   CHECK(!link.attach);
   link_sched_enter(fx_sched, 0);
   CHECK(link_sched_environment(fx_sched, &link));
   link_sched_leave(fx_sched);
   fx_free();
}

static void enter_leave_attach(void)
{
   struct retro_link_interface link;
   retro_link_port_t *h = NULL;
   unsigned count       = 0;
   fx_new(2, fx_idle_run);
   fx_join(0, FX_RATE, 2);
   link_sched_enter(fx_sched, 1);
   CHECK(link_sched_console(fx_sched) == 1);
   memset(&link, 0, sizeof(link));
   link.interface_version = RETRO_LINK_INTERFACE_VERSION;
   CHECK(link_sched_environment(fx_sched, &link));
   if (fx_linked(&link))
      h = link.attach(0, "test-cable", FX_RATE);
   CHECK(h != NULL);
   link_sched_leave(fx_sched);
   CHECK(link_sched_console(fx_sched) == -1);
   /* Attached on console 1 at once: cabled now, it is on a bus */
   CHECK(link_bus_cable(fx_bus, 0, 0, 1, 0));
   CHECK(link_bus_peers(fx_bus, 1, h, &count) == 1 && count == 2);
   fx_free();
}

/* Every call answered as for a port not attached, nothing reaching the bus */
static void fx_outside(void)
{
   struct fx_console *k = &fx_c[0];
   struct retro_link_wait w;
   struct retro_link_wait *list = &w;
   unsigned char buf[16];
   uint64_t hash  = link_bus_hash(fx_bus);
   uint64_t tick  = 7;
   unsigned from  = 7, count = 7;
   size_t len     = sizeof(buf);
   uint32_t flags = 0;
   CHECK(link_sched_console(fx_sched) == -1);
   if (!fx_linked(&k->link))
   {
      CHECK(fx_linked(&k->link));
      return;
   }
   CHECK(!k->link.attach(1, "test-cable", FX_RATE));
   CHECK(k->link.peers(k->h, &count) == -1 && count == 0);
   CHECK(!k->link.send_msg(k->h, k->tick + 64, RETRO_LINK_BROADCAST, "x", 1));
   CHECK(!k->link.recv_msg(k->h, &tick, &from, buf, &len) && len == 0);
   len = sizeof(buf);
   CHECK(!k->link.peek(k->h, &tick, &from, &len) && len == 0);
   CHECK(fx_adv(k, k->tick, k->tick + 64, k->tick + 64, &flags) == RETRO_LINK_UNBOUNDED);
   CHECK(flags == RETRO_LINK_WAKE_DETACHED);
   CHECK(fx_adv(k, k->tick, k->tick + 64, k->tick + 64, NULL) == RETRO_LINK_UNBOUNDED);
   w.handle       = k->h;
   w.local_tick   = k->tick;
   w.safe_tick    = k->tick + 64;
   w.request_tick = k->tick + 64;
   w.grant        = 0;
   w.wake_flags   = FX_ASK;
   k->link.advance_multi(&list, 1);
   CHECK(w.grant == RETRO_LINK_UNBOUNDED && w.wake_flags == RETRO_LINK_WAKE_DETACHED);
   w.grant      = 0;
   w.wake_flags = RETRO_LINK_WAKE_NONE;
   k->link.advance_multi(&list, 1);
   CHECK(w.grant == RETRO_LINK_UNBOUNDED && w.wake_flags == RETRO_LINK_WAKE_NONE);
   k->link.detach(k->h);
   CHECK(link_bus_peers(fx_bus, 0, k->h, &count) == 0 && count == 2);
   CHECK(link_bus_hash(fx_bus) == hash);
}

static void calls_outside_entry_points(void)
{
   struct link_sched_stats st;
   fx_session(2, fx_plain_run);
   fx_outside();
   st = fx_stats();
   CHECK(st.switches == 0 && st.parks == 0 && st.spin_parks == 0);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(fx_c[0].finished == 1 && fx_c[1].finished == 1);
   fx_outside();
   st = fx_stats();
   CHECK(st.parks == 0 && st.spin_parks == 0);
   fx_free();
}

static uint64_t single_grant[3];
static uint32_t single_flags[2];

static void single_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   uint64_t t           = k->tick;
   k->runs++;
   if (k->index == 0)
   {
      struct retro_link_wait w;
      struct retro_link_wait *list = &w;
      single_grant[0] = fx_adv(k, t, t + 100, t + 500, NULL);
      w.handle        = k->h;
      w.local_tick    = t;
      w.safe_tick     = t + 100;
      w.request_tick  = t + 500;
      w.grant         = 0;
      w.wake_flags    = RETRO_LINK_WAKE_NONE;
      k->link.advance_multi(&list, 1);
      single_grant[1] = w.grant;
      single_flags[0] = w.wake_flags;
      single_grant[2] = fx_adv(k, t, t + 100, t + 500, &single_flags[1]);
      fx_end(k, 64);
   }
   else
   {
      fx_adv(k, t, t + 2048, t, NULL);
      fx_end(k, 1024);
   }
   k->finished++;
}

static void single_advance_is_one_entry_multi(void)
{
   memset(single_grant, 0, sizeof(single_grant));
   memset(single_flags, 0, sizeof(single_flags));
   fx_session(2, single_run);
   fx_c[0].tick = fx_c[1].tick = 4096;
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(single_grant[0] == 4196);              /* the request granted as the promise */
   CHECK(single_grant[1] == single_grant[0]);
   CHECK(single_flags[0] == RETRO_LINK_WAKE_NONE);
   CHECK(single_grant[2] == single_grant[0]);
   CHECK(single_flags[1] == RETRO_LINK_WAKE_TOPOLOGY);
   CHECK(fx_c[0].finished == 1 && fx_c[1].finished == 1);
   fx_free();
}

#define PARK_FRAMES 10
static uint64_t park_grant[PARK_FRAMES];

static void park_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   uint64_t t           = k->tick;
   k->runs++;
   CHECK(link_sched_console(fx_sched) == (int)k->index);
   if (k->index == 0)
   {
      uint64_t g;
      fx_adv(k, t, t + 1088, t, NULL);
      g = fx_adv(k, t, t + 1088, t + 1024, NULL);
      if (k->runs <= PARK_FRAMES)
         park_grant[k->runs - 1] = g;
   }
   else
   {
      unsigned i;
      fx_adv(k, t, t + 64, t, NULL);
      for (i = 1; i <= 16; i++)
         fx_adv(k, t + 64 * (i - 1), t + 64 * i, t + 64 * i, NULL);
   }
   fx_end(k, 64);
   k->finished++;
}

static void park_and_resume(void)
{
   unsigned f;
   struct link_sched_stats st;
   memset(park_grant, 0, sizeof(park_grant));
   fx_session(2, park_run);
   for (f = 0; f < PARK_FRAMES; f++)
      CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   for (f = 0; f < PARK_FRAMES; f++)
      CHECK(park_grant[f] == (uint64_t)1024 * f + 1024);
   CHECK(fx_c[0].finished == PARK_FRAMES && fx_c[1].finished == PARK_FRAMES);
   st = fx_stats();
   CHECK(st.parks >= 1);
   CHECK(st.switches >= 2);
   CHECK(st.frames == PARK_FRAMES);
   fx_free();
}

#define PICK_FRAMES 50
#define PICK_STEPS  16
#define PICK_AHEAD  2
#define PICK_CONSOLES 3

static uint64_t pick_fold(uint64_t sum, uint64_t v)
{
   return (sum ^ v) * FX_FNV;
}

static uint64_t pick_tick(const struct fx_console *k, unsigned m)
{
   return k->tick + (uint64_t)m * k->span / PICK_STEPS;
}

/* Every message that can be handed out, into the console's checksum */
static void pick_take(struct fx_console *k)
{
   unsigned char buf[64];
   uint64_t tick = 0;
   unsigned from = 0;
   size_t len    = sizeof(buf);
   while (k->link.recv_msg(k->h, &tick, &from, buf, &len))
   {
      size_t i;
      if (tick < k->passed)
         k->late++;
      if (k->steps && len && from < FX_MAX)
      {
         if (!k->sender[from])
            k->sender[from] = (unsigned char)(buf[0] + 1);
         else if (k->sender[from] != buf[0] + 1)
            k->clash++;
      }
      k->sum = pick_fold(k->sum, tick);
      k->sum = pick_fold(k->sum, from);
      for (i = 0; i < len; i++)
         k->sum = pick_fold(k->sum, buf[i]);
      k->received++;
      len = sizeof(buf);
   }
}

#define PICK_RUNS 256
static unsigned char pick_ran[FX_ORDERS][PICK_RUNS]; /* frame 0: consoles in the order they ran */
static unsigned pick_ran_len, pick_order;

static void pick_note(const struct fx_console *k)
{
   unsigned char *ran = pick_ran[pick_order];
   if (     k->runs == 1 && pick_ran_len < PICK_RUNS
         && (!pick_ran_len || ran[pick_ran_len - 1] != k->index))
      ran[pick_ran_len++] = (unsigned char)k->index;
}

/* Each step: advance, receive, then broadcast at the promise a payload
 * made from what it has received */
static void pick_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   unsigned m;
   k->runs++;
   pick_note(k);
   fx_adv(k, pick_tick(k, 0), pick_tick(k, PICK_AHEAD), pick_tick(k, 0), NULL);
   pick_note(k);
   pick_take(k);
   for (m = 0; m < PICK_STEPS; m++)
   {
      unsigned char msg[16];
      uint64_t stamp = pick_tick(k, m + PICK_AHEAD);
      unsigned len   = 8 + (unsigned)(k->sum % 9);
      unsigned i;
      fx_adv(k, pick_tick(k, m), stamp, pick_tick(k, m + 1), NULL);
      pick_note(k);
      pick_take(k);
      for (i = 0; i < len; i++)
         msg[i] = (unsigned char)((k->sum >> (8 * (i % 8))) ^ k->index ^ m);
      CHECK(k->link.send_msg(k->h, stamp, RETRO_LINK_BROADCAST, msg, len));
   }
   fx_adv(k, pick_tick(k, PICK_STEPS), pick_tick(k, PICK_STEPS + PICK_AHEAD),
         pick_tick(k, PICK_STEPS), NULL);
   pick_take(k);
   k->tick = pick_tick(k, PICK_STEPS);
   k->finished++;
}

static uint64_t pick_hash[FX_ORDERS][PICK_FRAMES];
static uint64_t pick_sum[FX_ORDERS][PICK_FRAMES][FX_MAX];

static void pick_orders_same_result(void)
{
   unsigned o, f, c;
   bool shuffled = false, started = false;
   memset(pick_ran, 0, sizeof(pick_ran));
   for (o = 0; o < FX_ORDERS; o++)
   {
      pick_order   = o;
      pick_ran_len = 0;
      fx_new(3, pick_run);
      fx_join(0, 61440, 3);
      fx_join(1, 60000, 3);
      fx_join(2, 61440, 3);
      CHECK(link_bus_cable(fx_bus, 0, 0, 1, 0));
      CHECK(link_bus_cable(fx_bus, 1, 0, 2, 0));
      fx_set_pick(o);
      for (f = 0; f < PICK_FRAMES; f++)
      {
         CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
         pick_hash[o][f] = link_bus_hash(fx_bus);
         CHECK(pick_hash[o][f] != 0);
         for (c = 0; c < FX_MAX; c++)
            pick_sum[o][f][c] = fx_c[c].sum;
      }
      for (c = 0; c < PICK_CONSOLES; c++)
         CHECK(fx_c[c].received > 0 && fx_c[c].finished == PICK_FRAMES);
      /* Each order runs the consoles in an order of its own */
      if (o == 0)
         CHECK(fx_stats().parks > 0 && pick_ran[0][0] == 0);
      else if (o == 1)
         CHECK(pick_ran[1][0] == 2);
      else
      {
         if (memcmp(pick_ran[o], pick_ran[0], PICK_RUNS))
            shuffled = true;
         if (pick_ran[o][0] != 0)
            started = true;
      }
      fx_free();
      for (f = 0; f < PICK_FRAMES; f++)
         if (     pick_hash[o][f] != pick_hash[0][f]
               || memcmp(pick_sum[o][f], pick_sum[0][f], sizeof(pick_sum[0][f])))
         {
            fprintf(stderr, "order %u differs from lowest first at frame %u:%s%s\n", o, f,
                  pick_hash[o][f] != pick_hash[0][f] ? " bus hash" : "",
                  memcmp(pick_sum[o][f], pick_sum[0][f], sizeof(pick_sum[0][f])) ? " messages" : "");
            failures++;
            break;
         }
   }
   CHECK(shuffled);
   CHECK(started);
}

static uint64_t stuck_grant;
static uint32_t stuck_flags;
static bool stuck_unbounded;

/* Console 1 attached and never advances; console 0 asks past the edge */
static void stuck_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   uint64_t t           = k->tick;
   k->runs++;
   if (k->index == 0 && k->runs == 1)
   {
      fx_adv(k, t, t + 64, t, NULL);
      stuck_grant = fx_adv(k, t, t + 64, t + 64, &stuck_flags);
      fx_end(k, 64);
   }
   else if (k->index == 0)
   {
      stuck_unbounded =  fx_adv(k, t, t + 64, t, NULL) == RETRO_LINK_UNBOUNDED
                      && fx_adv(k, t, t + 64, t + 64, NULL) == RETRO_LINK_UNBOUNDED
                      && fx_adv(k, t + 1024, t + 1088, t + 1024, NULL) == RETRO_LINK_UNBOUNDED;
      k->tick += k->span;
   }
   k->finished++;
}

static void stuck_and_release(void)
{
   unsigned o;
   for (o = 0; o < FX_ORDERS; o++)
   {
      struct link_sched_stuck rec[4];
      uint64_t parks;
      memset(rec, 0, sizeof(rec));
      stuck_grant     = 0;
      stuck_flags     = 0;
      stuck_unbounded = false;
      fx_session(2, stuck_run);
      fx_c[0].tick = 4096;
      fx_set_pick(o);
      CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_RELEASED);
      CHECK(stuck_grant == RETRO_LINK_UNBOUNDED && stuck_flags == RETRO_LINK_WAKE_DETACHED);
      CHECK(fx_c[0].finished == 1 && fx_c[1].finished == 1);
      CHECK(link_sched_stuck_report(fx_sched, rec, 4) == 1);
      CHECK(rec[0].console == 0 && rec[0].port == 0);
      CHECK(rec[0].local_tick == 4096 && rec[0].request_tick == 4160);
      CHECK(rec[0].bound == 4096);
      CHECK(rec[0].bound_console == 1 && rec[0].bound_port == 0 && rec[0].edge_unknown);
      parks = fx_stats().parks;
      CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
      CHECK(stuck_unbounded && fx_c[0].finished == 2);
      CHECK(fx_stats().parks == parks && fx_stats().spin_parks == 0);
      fx_free();
   }
}

static unsigned spin_count, spin_seen;
static bool spin_published;

/* Console 0 repeats one advance that asks for nothing; console 1 publishes */
static void spin_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   uint64_t t           = k->tick;
   k->runs++;
   if (k->index == 0)
   {
      fx_adv(k, t, t, t, NULL);
      while (!spin_published && spin_count < 4 * LINK_SCHED_SPIN_LIMIT)
      {
         spin_count++;
         fx_adv(k, t, t, t, NULL);
      }
   }
   else
   {
      spin_seen = spin_count;
      fx_adv(k, t, t + 1088, t, NULL);
      spin_published = true;
   }
   fx_end(k, 64);
   k->finished++;
}

static void no_progress_park(void)
{
   spin_count     = 0;
   spin_seen      = 0;
   spin_published = false;
   fx_session(2, spin_run);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(spin_seen == LINK_SCHED_SPIN_LIMIT);
   CHECK(spin_count == LINK_SCHED_SPIN_LIMIT); /* resumed after the publish */
   CHECK(fx_stats().spin_parks == 1 && fx_stats().parks == 0);
   CHECK(fx_c[0].finished == 1 && fx_c[1].finished == 1);
   fx_free();
}

static uint64_t stall_last;
static unsigned stall_calls;

/* Console 0 never progresses at all; console 1 finishes its frame */
static void stall_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   uint64_t t           = k->tick;
   k->runs++;
   if (k->index == 0)
      do
      {
         stall_calls++;
         stall_last = fx_adv(k, t, t, t, NULL);
      } while (stall_last != RETRO_LINK_UNBOUNDED && stall_calls < 8 * LINK_SCHED_SPIN_LIMIT);
   else
   {
      fx_adv(k, t, t + 64, t, NULL);
      fx_end(k, 64);
   }
   k->finished++;
}

static void no_progress_stuck(void)
{
   unsigned o;
   for (o = 0; o < 2; o++)
   {
      struct link_sched_stuck rec[4];
      memset(rec, 0, sizeof(rec));
      stall_last  = 0;
      stall_calls = 0;
      fx_session(2, stall_run);
      fx_set_pick(o);
      CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_RELEASED);
      CHECK(stall_last == RETRO_LINK_UNBOUNDED);
      CHECK(fx_c[0].finished == 1 && fx_c[1].finished == 1);
      CHECK(link_sched_stuck_report(fx_sched, rec, 4) == 1);
      CHECK(rec[0].console == 0 && rec[0].bound_console == 0);
      fx_free();
   }
}

static uint64_t held_grant;

static void held_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   uint64_t t           = k->tick;
   k->runs++;
   fx_adv(k, t, t + 1088, t, NULL);
   if (k->index == 0 && k->runs == 2)
      held_grant = fx_adv(k, t, t + 1088, t + 512, NULL);
   fx_end(k, 64);
   k->finished++;
}

static void held_console_not_run(void)
{
   struct link_bus_counts counts;
   held_grant = 0;
   fx_session(2, held_run);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(fx_c[0].runs == 1 && fx_c[1].runs == 1);
   CHECK(link_bus_hold(fx_bus, 1));
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(fx_c[0].runs == 2 && fx_c[1].runs == 1);
   CHECK(held_grant == 1536);
   link_bus_get_counts(fx_bus, &counts);
   CHECK(counts.skipped_publish == 0);
   fx_free();
}

/* fx_span_run: a conforming core whose frame is span ticks in steps steps.
 * Each request is the next step, its promise ahead steps further; after
 * each step's grant it sends at the promise and takes every message, into
 * sum with each grant. */
static uint64_t fx_step_tick(const struct fx_console *k, unsigned j)
{
   return k->tick + (uint64_t)j * k->span / k->steps;
}

static void fx_step(struct fx_console *k, unsigned local, unsigned request)
{
   uint64_t to = fx_step_tick(k, request);
   uint64_t g  = fx_adv(k, fx_step_tick(k, local), fx_step_tick(k, request + k->ahead), to, NULL);
   k->sum = pick_fold(k->sum, g);
   pick_take(k);
   if (g >= to)
      k->passed = to;
}

static void fx_span_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   unsigned m, frame = k->runs++;
   if (!k->h && k->attach_at == frame + 1)
      k->h = k->link.attach(0, fx_list[k->index][0].protocol_id, fx_list[k->index][0].clock_rate);
   if (k->h && k->detach_at == frame + 1)
   {
      fx_step(k, 0, 0);
      k->link.detach(k->h);
      k->h = NULL;
   }
   else if (k->h)
   {
      fx_step(k, 0, 0);
      for (m = 0; m < k->steps; m++)
      {
         unsigned char msg[16];
         unsigned len = 8 + (unsigned)(k->sum % 9);
         unsigned i;
         fx_step(k, m, m + 1);
         if (frame >= k->quiet_from && frame < k->quiet_to)
            continue;
         for (i = 0; i < len; i++)
            msg[i] = (unsigned char)((k->sum >> (8 * (i % 8))) ^ k->index ^ m);
         msg[0] = (unsigned char)k->index;
         k->sum = pick_fold(k->sum, k->link.send_msg(k->h,
                  fx_step_tick(k, m + 1 + k->ahead), RETRO_LINK_BROADCAST, msg, len));
      }
      fx_step(k, k->steps, k->steps);
   }
   k->tick = fx_step_tick(k, k->steps);
   k->finished++;
}

static void fx_spans(unsigned c, uint64_t span, unsigned steps, unsigned ahead)
{
   fx_c[c].span  = span;
   fx_c[c].steps = steps;
   fx_c[c].ahead = ahead;
}

static enum link_sched_frame fx_run2(uint64_t t0, uint64_t t1)
{
   uint64_t targets[2];
   targets[0] = t0;
   targets[1] = t1;
   return link_sched_run(fx_sched, targets);
}

static bool fx_frames2(uint64_t f0, uint64_t f1)
{
   return link_sched_frames(fx_sched, 0) == f0 && link_sched_frames(fx_sched, 1) == f1;
}

/* Console 0 at 60000 and console 1 at 16777216 on one cable */
static void fx_two_clocks(unsigned ahead0, unsigned ahead1)
{
   fx_new(2, fx_span_run);
   fx_join(0, 60000, 2);
   fx_join(1, 16777216, 2);
   fx_spans(0, 1001, 4, ahead0);
   fx_spans(1, 280896, 4, ahead1);
   CHECK(link_bus_cable(fx_bus, 0, 0, 1, 0));
}

static void targets_reach_own_edges(void)
{
   unsigned o;
   for (o = 0; o < 3; o++)
   {
      fx_two_clocks(1, 8); /* console 1 promises two frames ahead */
      fx_set_pick(o);
      CHECK(fx_run2(5, 4) == LINK_SCHED_FRAME_DONE);
      CHECK(fx_frames2(5, 4));
      CHECK(fx_c[0].finished == 5 && fx_c[1].finished == 4);
      CHECK(!link_sched_in_frame(fx_sched, 0) && !link_sched_in_frame(fx_sched, 1));
      CHECK(fx_c[0].received > 0 && fx_c[1].received > 0);
      CHECK(!fx_c[0].late && !fx_c[1].late);
      fx_free();
   }
}

static void waiting_on_console_at_target(void)
{
   unsigned o;
   for (o = 0; o < 3; o++)
   {
      fx_session(2, fx_span_run);
      fx_spans(0, 1024, 4, 1);
      fx_spans(1, 1024, 4, 1);
      fx_set_pick(o);
      CHECK(fx_run2(3, 1) == LINK_SCHED_FRAME_WAITING);
      CHECK(fx_frames2(1, 1));
      CHECK(link_sched_in_frame(fx_sched, 0) && !link_sched_in_frame(fx_sched, 1));
      CHECK(link_sched_stuck_report(fx_sched, NULL, 0) == 0);
      CHECK(fx_run2(3, 3) == LINK_SCHED_FRAME_DONE);
      CHECK(fx_frames2(3, 3));
      CHECK(!link_sched_in_frame(fx_sched, 0) && !link_sched_in_frame(fx_sched, 1));
      CHECK(!fx_c[0].late && !fx_c[1].late);
      fx_free();
   }
}

/* What ran, in order: a frame starting is its console, a done hook 2 more */
static unsigned char at_once_log[32];
static unsigned at_once_len;
static bool at_once_parked;

static void at_once_note(unsigned v)
{
   if (at_once_len < sizeof(at_once_log))
      at_once_log[at_once_len++] = (unsigned char)v;
}

static void at_once_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   at_once_note(k->index);
   if (k->index == 1 && k->runs == 1)
      at_once_parked = link_sched_in_frame(fx_sched, 0) && link_sched_frames(fx_sched, 0) == 0;
   fx_span_run(user);
}

static void at_once_done(void *user)
{
   at_once_note(2 + ((struct fx_console*)user)->index);
}

static void next_frame_starts_at_once(void)
{
   unsigned o;
   for (o = 0; o < 3; o++)
   {
      unsigned i, done0 = 0, done1 = 0, start1 = 0, starts = 0;
      at_once_len    = 0;
      at_once_parked = false;
      fx_session(2, at_once_run);
      fx_spans(0, 2048, 4, 1); /* console 0's frame is two of console 1's */
      fx_spans(1, 1024, 4, 1);
      link_sched_set_done(fx_sched, at_once_done);
      fx_set_pick(o);
      CHECK(fx_run2(1, 2) == LINK_SCHED_FRAME_DONE);
      CHECK(fx_frames2(1, 2));
      for (i = 0; i < at_once_len; i++)
      {
         if (at_once_log[i] == 1 && ++starts == 2)
            start1 = i;
         if (at_once_log[i] == 2)
            done0 = i;
         if (at_once_log[i] == 3 && !done1)
            done1 = i;
      }
      /* Console 1 ends its first frame and starts its second while console
       * 0 is still inside its first */
      CHECK(starts == 2 && done1 && done1 < start1 && start1 < done0);
      CHECK(at_once_parked);
      fx_free();
   }
}

/* Two ports each, cabled 0 to 0 and 1 to 1 */
static void fx_two_ports(link_sched_run_t run)
{
   unsigned c;
   fx_new(2, run);
   for (c = 0; c < 2; c++)
   {
      struct fx_console *k = &fx_c[c];
      unsigned p;
      for (p = 0; p < 2; p++)
      {
         fx_list[c][p].port        = p;
         fx_list[c][p].protocol_id = "test-cable";
         fx_list[c][p].desc        = "Link";
         fx_list[c][p].clock_rate  = FX_RATE;
         fx_list[c][p].max_ports   = 2;
         fx_ptrs[c][p]             = &fx_list[c][p];
      }
      link_sched_enter(fx_sched, c);
      k->link.interface_version = RETRO_LINK_INTERFACE_VERSION;
      k->link.ports             = fx_ptrs[c];
      CHECK(link_sched_environment(fx_sched, &k->link));
      if (fx_linked(&k->link))
      {
         k->h  = k->link.attach(0, "test-cable", FX_RATE);
         k->h1 = k->link.attach(1, "test-cable", FX_RATE);
      }
      CHECK(k->h != NULL && k->h1 != NULL);
      link_sched_leave(fx_sched);
   }
   CHECK(link_bus_cable(fx_bus, 0, 0, 1, 0));
   CHECK(link_bus_cable(fx_bus, 0, 1, 1, 1));
}

static void fx_wait(struct retro_link_wait *w, retro_link_port_t *h, uint64_t local,
      uint64_t safe, uint64_t request, uint32_t ask)
{
   w->handle       = h;
   w->local_tick   = local;
   w->safe_tick    = safe;
   w->request_tick = request;
   w->grant        = 0;
   w->wake_flags   = ask;
}

/* Console 0 waits on console 1's port 1, which console 1 leaves out of its
 * advance while it waits on console 0's port 0 */
static void cycle_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   struct retro_link_wait w[2];
   struct retro_link_wait *list[2];
   uint64_t ahead = k->index ? 128 : 64;
   k->runs++;
   fx_wait(&w[0], k->h, 0, ahead, ahead, RETRO_LINK_WAKE_NONE);
   fx_wait(&w[1], k->h1, 0, ahead, ahead, RETRO_LINK_WAKE_NONE);
   list[0] = &w[0];
   list[1] = &w[1];
   k->link.advance_multi(list, k->index ? 1 : 2);
   k->finished++;
}

/* Console 1's second frame makes its frame-start advance only */
static void skip_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   if (k->index == 0 || k->runs != 1)
   {
      fx_span_run(user);
      return;
   }
   k->runs++;
   fx_adv(k, k->tick, k->tick + k->span + k->span / 4, k->tick, NULL);
   k->tick += k->span;
   k->finished++;
}

static void release_only_on_real_stall(void)
{
   unsigned o;
   for (o = 0; o < 3; o++)
   {
      struct link_sched_stuck rec[4];
      memset(rec, 0, sizeof(rec));
      fx_two_ports(cycle_run);
      fx_set_pick(o);
      CHECK(fx_run2(1, 1) == LINK_SCHED_FRAME_RELEASED);
      CHECK(fx_frames2(1, 1));
      CHECK(link_sched_stuck_report(fx_sched, rec, 4) == 2);
      CHECK(rec[0].console == 0 && rec[0].port == 1 && rec[0].bound_console == 1);
      CHECK(rec[0].bound_port == 1 && rec[0].edge_unknown);
      CHECK(rec[1].console == 1 && rec[1].port == 0 && rec[1].bound_console == 0);
      CHECK(rec[1].bound == 64 && !rec[1].edge_unknown);
      fx_free();

      memset(rec, 0, sizeof(rec));
      fx_session(2, skip_run);
      fx_spans(0, 1024, 4, 1);
      fx_spans(1, 1024, 4, 1);
      fx_set_pick(o);
      /* Console 0 parks on console 1, at its target with its edge tick not
       * given; the frame in progress ends and none starts */
      CHECK(fx_run2(4, 2) == LINK_SCHED_FRAME_RELEASED);
      CHECK(fx_frames2(3, 2));
      CHECK(!link_sched_in_frame(fx_sched, 0) && !link_sched_in_frame(fx_sched, 1));
      CHECK(link_sched_stuck_report(fx_sched, rec, 4) == 1);
      CHECK(rec[0].console == 0 && rec[0].bound_console == 1 && rec[0].edge_unknown);
      CHECK(rec[0].bound == 2048 && rec[0].request_tick == 2304);
      fx_free();
   }
}

static cothread_t done_main;
static unsigned done_calls[FX_MAX];
static bool done_wrong;

static void done_hook(void *user)
{
   const struct fx_console *k = (const struct fx_console*)user;
   unsigned c                 = k->index;
   if (co_active() != done_main || k != &fx_c[c] || c >= 2)
   {
      done_wrong = true;
      return;
   }
   done_calls[c]++;
   if (     link_sched_frames(fx_sched, c) != done_calls[c] || k->finished != done_calls[c]
         || link_sched_in_frame(fx_sched, c) || link_sched_console(fx_sched) != -1)
      done_wrong = true;
}

static void done_hook_on_main(void)
{
   memset(done_calls, 0, sizeof(done_calls));
   done_wrong = false;
   done_main  = co_active();
   fx_session(2, fx_span_run);
   fx_spans(0, 1024, 4, 8); /* two frames ahead: console 1 runs a frame past it */
   fx_spans(1, 1024, 4, 1);
   link_sched_set_done(fx_sched, done_hook);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(done_calls[0] == 1 && done_calls[1] == 1);
   CHECK(fx_run2(3, 4) == LINK_SCHED_FRAME_DONE);
   CHECK(done_calls[0] == 3 && done_calls[1] == 4);
   CHECK(!done_wrong);
   fx_free();
}

static void targets_to_first_edge_at_or_after(void)
{
   uint64_t t[2];
   fx_two_clocks(8, 8);
   t[0] = t[1] = 7;
   link_sched_targets_to(fx_sched, 0, t);
   CHECK(t[0] == 1 && t[1] == 1); /* no span shown yet */
   CHECK(fx_run2(599, 597) == LINK_SCHED_FRAME_DONE);
   CHECK(fx_frames2(599, 597));
   link_sched_targets_to(fx_sched, 0, t);
   CHECK(t[0] == 600 && t[1] == 598);
   link_sched_targets_to(fx_sched, 1, t);
   CHECK(t[0] == 601 && t[1] == 598);
   CHECK(link_sched_run(fx_sched, t) == LINK_SCHED_FRAME_DONE);
   CHECK(fx_frames2(601, 598));
   fx_free();
}

/* The journal holds a run_frame's sends; link_sched_run keeps adding */
static void run_frame_resets_journal(void)
{
   size_t n;
   fx_session(2, fx_span_run);
   fx_spans(0, 1024, 4, 1);
   fx_spans(1, 1024, 4, 1);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   n = link_bus_journal(fx_bus, NULL, 0);
   CHECK(n == 8);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(link_bus_journal(fx_bus, NULL, 0) == n);
   CHECK(fx_run2(3, 3) == LINK_SCHED_FRAME_DONE);
   CHECK(link_bus_journal(fx_bus, NULL, 0) == 2 * n);
   CHECK(fx_run2(4, 4) == LINK_SCHED_FRAME_DONE);
   CHECK(link_bus_journal(fx_bus, NULL, 0) == 3 * n);
   fx_free();
}

static struct retro_link_wait order_w[2];

/* Console 0 lists its entries back to front: port 1's first */
static void order_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   uint64_t t           = k->tick;
   struct retro_link_wait *list[2];
   k->runs++;
   if (k->index == 0)
   {
      fx_wait(&order_w[0], k->h, t, t + 400, t + 100, RETRO_LINK_WAKE_NONE);
      fx_wait(&order_w[1], k->h1, t, t + 400, t + 300, FX_ASK);
      list[0] = &order_w[1];
      list[1] = &order_w[0];
      k->link.advance_multi(list, 2);
   }
   else
   {
      struct retro_link_wait w[2];
      fx_wait(&w[0], k->h, t, t + 100, t, RETRO_LINK_WAKE_NONE);
      fx_wait(&w[1], k->h1, t, t + 300, t, RETRO_LINK_WAKE_NONE);
      list[0] = &w[0];
      list[1] = &w[1];
      k->link.advance_multi(list, 2);
      fx_wait(&w[0], k->h, t + 1024, t + 1088, t + 1024, RETRO_LINK_WAKE_NONE);
      fx_wait(&w[1], k->h1, t + 1024, t + 1088, t + 1024, RETRO_LINK_WAKE_NONE);
      k->link.advance_multi(list, 2);
      k->tick += 1024;
   }
   k->finished++;
}

static void advance_multi_list_out_of_order(void)
{
   unsigned o;
   for (o = 0; o < 2; o++)
   {
      memset(order_w, 0, sizeof(order_w));
      fx_two_ports(order_run);
      fx_set_pick(o);
      CHECK(fx_run2(1, 1) == LINK_SCHED_FRAME_DONE);
      CHECK(order_w[0].grant == 100 && order_w[0].wake_flags == RETRO_LINK_WAKE_NONE);
      CHECK(order_w[1].grant == 300 && order_w[1].wake_flags == RETRO_LINK_WAKE_TOPOLOGY);
      fx_free();
   }
}

#define FUZZ_SESSIONS 100
#define FUZZ_STEPS    30
#define FUZZ_ORDERS   3

static const uint64_t fuzz_rates[] = { 60000, 61440, 4194304, 16777216, 1000000 };

struct fuzz_session
{
   uint64_t rate[FX_MAX], span[FX_MAX];
   unsigned steps[FX_MAX], ahead[FX_MAX];
   unsigned n;
   unsigned late_step; /* joiner joins before this step; 0 at the start */
   unsigned joiner;    /* by its cables to the consoles beside it, or its radio */
   bool radio;
};

/* What changes a session's membership besides a late join; all 0 for none */
struct fuzz_changes
{
   unsigned max_ports; /* of a radio */
   uint64_t idle;      /* idle_ticks */
   unsigned detach[FX_MAX], attach[FX_MAX]; /* 1 + each console's frame its core detaches, attaches in */
   unsigned quiet_from, quiet_to;           /* the frames of its own no console sends in */
   unsigned pull, pull_step, plug_step;     /* console pull's cables out from pull_step, in at plug_step */
   unsigned hold, hold_step, unhold_step;   /* console hold held from hold_step, unheld at unhold_step */
};

struct fuzz_result
{
   uint64_t hash;
   uint64_t sum[FX_MAX], frames[FX_MAX];
   unsigned late, released, waiting, clash;
   unsigned pulled, held;     /* the steps uncable and hold were taken at; 0: never */
   unsigned senders[FX_MAX];  /* the consoles each console heard from */
   bool in_frame[FX_MAX];
};

static uint32_t fuzz_rng;
static unsigned fuzz_pulls, fuzz_holds; /* in the lowest pick order */

static uint32_t fuzz_next(void)
{
   fuzz_rng ^= fuzz_rng << 13;
   fuzz_rng ^= fuzz_rng >> 17;
   fuzz_rng ^= fuzz_rng << 5;
   return fuzz_rng;
}

static void fuzz_run(const struct fuzz_session *u, const struct fuzz_changes *m,
      unsigned order, uint32_t seed, struct fuzz_result *out)
{
   static const struct fuzz_changes none;
   uint64_t targets[FX_MAX];
   unsigned c, f, j = u->joiner;
   memset(out, 0, sizeof(*out));
   if (!m)
      m = &none;
   fx_new(u->n, fx_span_run);
   for (c = 0; c < u->n; c++)
   {
      fx_list[c][0].idle_ticks = m->idle;
      if (u->radio)
         fx_join_port(c, "test-radio", u->rate[c], m->max_ports, RETRO_LINK_PORT_SHARED_MEDIUM,
               c != j || !u->late_step);
      else
         fx_join_port(c, "test-cable", u->rate[c], u->n, 0, true);
      fx_spans(c, u->span[c], u->steps[c], u->ahead[c]);
      fx_c[c].sum        = (uint64_t)seed * 64 + c;
      fx_c[c].detach_at  = m->detach[c];
      fx_c[c].attach_at  = m->attach[c];
      fx_c[c].quiet_from = m->quiet_from;
      fx_c[c].quiet_to   = m->quiet_to;
   }
   for (c = 1; !u->radio && c < u->n; c++)
      if ((c != j && c - 1 != j) || !u->late_step)
         CHECK(link_bus_cable(fx_bus, c - 1, 0, c, 0));
   if (order == 0)
      link_sched_set_pick(fx_sched, LINK_SCHED_PICK_LOWEST, 0);
   else if (order == 1)
      link_sched_set_pick(fx_sched, LINK_SCHED_PICK_REVERSED, 0);
   else
      link_sched_set_pick(fx_sched, LINK_SCHED_PICK_SHUFFLED, seed);
   for (f = 0; f < FUZZ_STEPS; f++)
   {
      enum link_sched_frame r;
      if (u->late_step && f == u->late_step)
      {
         if (u->radio)
            fx_attach_now(j);
         else
         {
            CHECK(link_bus_cable(fx_bus, j - 1, 0, j, 0));
            if (j + 1 < u->n)
               CHECK(link_bus_cable(fx_bus, j, 0, j + 1, 0));
         }
      }
      /* The host's membership changes, each tried at every step from its
       * own until the bus takes it */
      if (     m->pull_step && f >= m->pull_step && f < m->plug_step && !out->pulled
            && link_bus_uncable(fx_bus, m->pull, 0))
         out->pulled = f;
      if (out->pulled && f == m->plug_step)
      {
         if (m->pull)
            CHECK(link_bus_cable(fx_bus, m->pull - 1, 0, m->pull, 0));
         if (m->pull + 1 < u->n)
            CHECK(link_bus_cable(fx_bus, m->pull, 0, m->pull + 1, 0));
      }
      if (     m->hold_step && f >= m->hold_step && f < m->unhold_step && !out->held
            && link_bus_hold(fx_bus, m->hold))
         out->held = f;
      if (out->held && f == m->unhold_step)
         CHECK(link_bus_unhold(fx_bus, m->hold));
      link_sched_targets_to(fx_sched, 0, targets);
      r = link_sched_run(fx_sched, targets);
      if (r == LINK_SCHED_FRAME_RELEASED)
         out->released++;
      else if (r == LINK_SCHED_FRAME_WAITING)
         out->waiting++;
   }
   out->hash = link_bus_hash(fx_bus);
   if (order == 0)
   {
      fuzz_pulls += out->pulled != 0;
      fuzz_holds += out->held != 0;
   }
   for (c = 0; c < u->n; c++)
   {
      out->sum[c]      = fx_c[c].sum;
      out->frames[c]   = link_sched_frames(fx_sched, c);
      out->in_frame[c] = link_sched_in_frame(fx_sched, c);
      out->late       += fx_c[c].late;
      out->clash      += fx_c[c].clash;
      for (f = 0; f < FX_MAX; f++)
         out->senders[c] += fx_c[c].sender[f] != 0;
   }
   fx_free();
}

/* Session u under each pick order: never released, no message late, and
 * the same bus, cores and membership changes in every order; false after
 * printing it if not */
static bool fuzz_same(const struct fuzz_session *u, const struct fuzz_changes *m,
      uint32_t seed, unsigned *waiting)
{
   static const struct fuzz_changes none;
   struct fuzz_result r[FUZZ_ORDERS];
   unsigned o, c;
   bool bad = false;
   for (o = 0; o < FUZZ_ORDERS; o++)
   {
      fuzz_run(u, m, o, seed, &r[o]);
      /* A console joining between others moves their indexes, so only a
       * last joiner keeps one console under each from */
      if (r[o].released || r[o].late || (r[o].clash && u->joiner + 1 == u->n))
         bad = true;
      if (     o && (r[o].hash != r[0].hash || r[o].pulled != r[0].pulled
            || r[o].held != r[0].held
            || memcmp(r[o].sum, r[0].sum, sizeof(r[0].sum))
            || memcmp(r[o].frames, r[0].frames, sizeof(r[0].frames))
            || memcmp(r[o].in_frame, r[0].in_frame, sizeof(r[0].in_frame))))
         bad = true;
      *waiting += r[o].waiting;
   }
   if (!bad)
      return true;
   fprintf(stderr, "fuzz seed %lu: %u consoles on a %s, late step %u:", (unsigned long)seed,
         u->n, u->radio ? "radio" : "cable", u->late_step);
   if (!m)
      m = &none;
   for (c = 0; c < u->n; c++)
      fprintf(stderr, " %lu/%lu m%u L%u d%u a%u", (unsigned long)u->span[c],
            (unsigned long)u->rate[c], u->steps[c], u->ahead[c], m->detach[c], m->attach[c]);
   fprintf(stderr, "; max %u idle %lu quiet %u-%u pull %u %u-%u hold %u %u-%u\n", m->max_ports,
         (unsigned long)m->idle, m->quiet_from, m->quiet_to, m->pull, m->pull_step, m->plug_step,
         m->hold, m->hold_step, m->unhold_step);
   for (o = 0; o < FUZZ_ORDERS; o++)
   {
      fprintf(stderr, "   order %u: released %u late %u clash %u pulled %u held %u hash %08lx%08lx"
            " frames", o, r[o].released, r[o].late, r[o].clash, r[o].pulled, r[o].held,
            (unsigned long)(r[o].hash >> 32),
            (unsigned long)(r[o].hash & 0xFFFFFFFFUL));
      for (c = 0; c < u->n; c++)
         fprintf(stderr, " %lu%s", (unsigned long)r[o].frames[c], r[o].in_frame[c] ? "+" : "");
      fprintf(stderr, "\n");
   }
   return false;
}

static void fuzz_spans_never_release(void)
{
   unsigned i, c, waiting = 0, failed = 0;
   fuzz_rng = 2463534242UL;
   for (i = 0; i < FUZZ_SESSIONS; i++)
   {
      struct fuzz_session u;
      memset(&u, 0, sizeof(u));
      u.n         = 2 + fuzz_next() % 3;
      u.radio     = (fuzz_next() & 1) != 0;
      u.late_step = (fuzz_next() & 1) ? 1 + fuzz_next() % 15 : 0;
      u.joiner    = u.n > 2 && (i & 1) ? 1 : u.n - 1;
      for (c = 0; c < u.n; c++)
      {
         u.rate[c]  = fuzz_rates[fuzz_next() % 5];
         u.span[c]  = u.rate[c] / (50 + fuzz_next() % 26);
         u.steps[c] = 1 + fuzz_next() % 16;
         u.ahead[c] = fuzz_next() % 5;
      }
      if (!fuzz_same(&u, NULL, i + 1, &waiting) && failed++ >= 8)
         break;
   }
   CHECK(!failed);
   CHECK(waiting > 0); /* some steps end with a console parked */
}

/* The same with membership changing: cores detach their ports inside a
 * frame and some attach them again, radios hold fewer ports than there are
 * consoles, the host pulls a console's cables and plugs them back, and it
 * holds a console while every console keeps quiet. A change the bus refuses
 * is tried again at the next step. */
static void fuzz_membership_never_release(void)
{
   unsigned i, c, waiting = 0, failed = 0;
   fuzz_rng   = 88675123UL;
   fuzz_pulls = 0;
   fuzz_holds = 0;
   for (i = 0; i < FUZZ_SESSIONS; i++)
   {
      struct fuzz_session u;
      struct fuzz_changes m;
      memset(&u, 0, sizeof(u));
      memset(&m, 0, sizeof(m));
      u.n     = 2 + fuzz_next() % 3;
      u.radio = (fuzz_next() & 1) != 0;
      m.idle  = 1;
      if (u.radio && u.n > 2 && (fuzz_next() & 1))
         m.max_ports = 2 + fuzz_next() % (u.n - 2);
      for (c = 0; c < u.n; c++)
      {
         u.rate[c]  = fuzz_rates[fuzz_next() % 5];
         u.span[c]  = u.rate[c] / (50 + fuzz_next() % 26);
         u.steps[c] = 1 + fuzz_next() % 16;
         u.ahead[c] = fuzz_next() % 5;
         if (!(fuzz_next() % 3))
         {
            m.detach[c] = 1 + fuzz_next() % 20;
            if (fuzz_next() & 1)
               m.attach[c] = m.detach[c] + 1 + fuzz_next() % 6;
         }
      }
      if (!u.radio && (fuzz_next() & 1))
      {
         m.pull      = fuzz_next() % u.n;
         m.pull_step = 1 + fuzz_next() % 12;
         m.plug_step = m.pull_step + 1 + fuzz_next() % 12;
      }
      if (fuzz_next() & 1)
      {
         m.hold        = 1 + fuzz_next() % (u.n - 1);
         m.hold_step   = 4 + fuzz_next() % 10;
         m.unhold_step = m.hold_step + 2 + fuzz_next() % 8;
         m.quiet_from  = m.hold_step - 4;
         m.quiet_to    = m.unhold_step;
      }
      if (!fuzz_same(&u, &m, i + 1, &waiting) && failed++ >= 8)
         break;
   }
   CHECK(!failed);
   CHECK(fuzz_pulls > 0 && fuzz_holds > 0);
}

/* A radio attaches while console 0 is inside its first frame, whose span
 * it has not shown: the join waits for a step's end at which console 0's
 * first edge is known, rather than hold console 1 at its edge while the
 * joiner waits for that edge to be placed */
static void late_join_waits_for_first_span(void)
{
   static const struct fuzz_session u =
      { { 1000000, 61440, 1000000 }, { 20000, 853, 17857 }, { 2, 6, 14 }, { 1, 0, 3 }, 3, 1, 2, true };
   unsigned waiting = 0;
   CHECK(fuzz_same(&u, NULL, 491, &waiting));
}

/* Console 1 sends to console 2's radio before console 2 sees it: its from
 * is its index in the view console 2 has when the message lands, not one
 * console 0 holds */
static void late_sender_from_names_it(void)
{
   static const struct fuzz_session u =
      { { 60000, 16777216, 60000 }, { 1034, 258111, 845 }, { 7, 5, 10 }, { 3, 2, 4 }, 3, 8, 2, true };
   struct fuzz_result r;
   fuzz_run(&u, NULL, 0, 268, &r);
   CHECK(r.clash == 0);
   CHECK(r.senders[2] == 2);
   CHECK(!r.released && !r.late);
}

/* Console 1 is cabled in between its neighbours late. A message from a
 * peer it saw when the peer sent and one from a peer it saw only when the
 * message landed can share an index at one landing tick: they come out by
 * sender, not in send order across consoles */
static void middle_join_same_in_any_order(void)
{
   static const struct fuzz_session cases[3] = {
      { { 1000000, 61440, 60000, 60000 }, { 16393, 853, 1000, 1071 }, { 5, 14, 6, 1 }, { 3, 2, 2, 1 }, 4, 5, 1, false },
      { { 16777216, 16777216, 16777216, 16777216 }, { 246723, 294337, 246723, 279620 }, { 12, 7, 3, 11 }, { 1, 2, 2, 3 }, 4, 15, 1, false },
      { { 4194304, 4194304, 1000000, 61440 }, { 72315, 74898, 17241, 1097 }, { 7, 7, 5, 9 }, { 3, 1, 2, 1 }, 4, 12, 1, false }
   };
   static const uint32_t seeds[3] = { 684, 522, 1993 };
   unsigned i, waiting = 0;
   for (i = 0; i < 3; i++)
      CHECK(fuzz_same(&cases[i], NULL, seeds[i], &waiting));
}

static void flags_from_environment(void)
{
   struct retro_link_interface link;
   fx_new(2, fx_idle_run);
   link_sched_enter(fx_sched, 0);
   memset(&link, 0, sizeof(link));
   link.interface_version = RETRO_LINK_INTERFACE_VERSION;
   link.flags             = ~0u;
   CHECK(link_sched_environment(fx_sched, &link));
   link_sched_leave(fx_sched);
   CHECK(link_bus_get_flags(fx_bus, 0) == RETRO_LINK_SAVE_IN_ADVANCE);
   CHECK(link_bus_get_flags(fx_bus, 1) == 0);
   link_sched_enter(fx_sched, 0);
   link.flags = 0;
   CHECK(link_sched_environment(fx_sched, &link));
   link_sched_leave(fx_sched);
   CHECK(link_bus_get_flags(fx_bus, 0) == 0);
   fx_free();
}

/* Each console sends once it sees the other; console 1's port list sets
 * RETRO_LINK_PORT_REPLY_ONLY, and its core is handed nothing first */
static bool reply_tried[2], reply_sent[2];

static void reply_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   uint64_t t           = k->tick;
   unsigned count       = 0;
   k->runs++;
   fx_adv(k, t, t + 64, t, NULL);
   if (!reply_tried[k->index] && k->link.peers(k->h, &count) >= 0 && count == 2)
   {
      reply_tried[k->index] = true;
      reply_sent[k->index]  = k->link.send_msg(k->h, t + 64, RETRO_LINK_BROADCAST, "m", 1);
   }
   fx_end(k, 64);
   k->finished++;
}

static void reply_only_from_port_list(void)
{
   struct link_bus_counts counts;
   memset(reply_tried, 0, sizeof(reply_tried));
   memset(reply_sent, 0, sizeof(reply_sent));
   fx_new(2, reply_run);
   fx_join_port(0, "test-cable", FX_RATE, 2, 0, true);
   fx_join_port(1, "test-cable", FX_RATE, 2, RETRO_LINK_PORT_REPLY_ONLY, true);
   CHECK(link_bus_cable(fx_bus, 0, 0, 1, 0));
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(reply_tried[0] && reply_tried[1]);
   CHECK(reply_sent[0] && !reply_sent[1]);
   link_bus_get_counts(fx_bus, &counts);
   CHECK(counts.refused_reply == 1);
   fx_free();
}

/* sv_run: a core whose state a frontend can save inside an advance. Its
 * frame of span ticks makes a frame-start advance promising promise ticks
 * ahead, an advance requesting request, which asks for reports unless the
 * core is a spinner, then for a spinner one advance at request repeated
 * until its scheduler has seen it LINK_SCHED_SPIN_LIMIT times again, the
 * last asking for reports, in its first frame, and the frame-end publish.
 * Its state is its frame's start, the advance it is inside and what each
 * advance that asked returned. */
#define SV_LOG 8
#define SV_FAR 1000000

struct sv_state
{
   uint64_t tick, span, promise, request;
   uint64_t grant[SV_LOG];
   uint32_t flags[SV_LOG];
   unsigned at;      /* 0 frame start, 1 the request, 2 the spin, 3 frame end, 4 done */
   unsigned spins;
   unsigned asked;
   bool spinner, spun;
   bool resume;      /* the next retro_run makes advance at again */
};

struct sv_result
{
   struct sv_state v[FX_MAX];
   struct link_bus_counts counts;
   uint64_t hash;
};

static struct sv_state sv[FX_MAX], sv_saved[FX_MAX];
static unsigned char sv_blob[4096];
static size_t sv_blob_len;

static void sv_make(struct fx_console *k, struct sv_state *v, uint64_t local,
      uint64_t safe, uint64_t request, bool ask)
{
   uint32_t flags = 0;
   uint64_t g     = fx_adv(k, local, safe, request, ask ? &flags : NULL);
   if (!ask)
      return;
   if (v->asked < SV_LOG)
   {
      v->grant[v->asked] = g;
      v->flags[v->asked] = flags;
   }
   v->asked++;
}

static void sv_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   struct sv_state *v   = &sv[k->index];
   uint64_t t           = v->tick;
   k->runs++;
   if (!v->resume)
   {
      v->at    = 0;
      v->spins = 0;
   }
   v->resume = false;
   for (; v->at < 4; v->at++)
   {
      if (v->at == 0)
         sv_make(k, v, t, t + v->promise, t, false);
      else if (v->at == 1)
         sv_make(k, v, t, t + v->promise, t + v->request, !v->spinner);
      else if (v->at == 2 && v->spinner && !v->spun)
      {
         for (; v->spins <= LINK_SCHED_SPIN_LIMIT; v->spins++)
            sv_make(k, v, t + v->request, t + v->promise, t + v->request,
                  v->spins == LINK_SCHED_SPIN_LIMIT);
         v->spun = true;
      }
      else if (v->at == 3)
         sv_make(k, v, t + v->span, t + v->span + v->promise, t + v->span, false);
   }
   v->tick = t + v->span;
   k->finished++;
}

/* n consoles on one radio at 61440. Console 0 promises 64 ticks ahead and
 * requests 32; console 1, flagged, has a frame of 2048 ticks and requests
 * 1500, past console 0's promise at its edge 1; console 2, flagged, spins
 * at 512 */
static void sv_session(unsigned n)
{
   unsigned c;
   fx_new(n, sv_run);
   memset(sv, 0, sizeof(sv));
   for (c = 0; c < n; c++)
   {
      struct fx_console *k           = &fx_c[c];
      struct retro_link_port_info *e = &fx_list[c][0];
      e->port        = 0;
      e->protocol_id = "test-radio";
      e->desc        = "Link";
      e->clock_rate  = FX_RATE;
      e->max_ports   = n;
      e->flags       = RETRO_LINK_PORT_SHARED_MEDIUM;
      fx_ptrs[c][0]  = e;
      link_sched_enter(fx_sched, c);
      k->link.interface_version = RETRO_LINK_INTERFACE_VERSION;
      k->link.ports             = fx_ptrs[c];
      k->link.flags             = c ? RETRO_LINK_SAVE_IN_ADVANCE : 0;
      CHECK(link_sched_environment(fx_sched, &k->link));
      if (fx_linked(&k->link))
         k->h = k->link.attach(0, "test-radio", FX_RATE);
      CHECK(k->h != NULL);
      link_sched_leave(fx_sched);
      sv[c].span    = c == 1 ? 2048 : 1024;
      sv[c].promise = c ? SV_FAR : 64;
      sv[c].request = c == 0 ? 32 : c == 1 ? 1500 : 512;
      sv[c].spinner = c == 2;
   }
}

static enum link_sched_frame fx_run3(uint64_t t0, uint64_t t1, uint64_t t2)
{
   uint64_t targets[3];
   targets[0] = t0;
   targets[1] = t1;
   targets[2] = t2;
   return link_sched_run(fx_sched, targets);
}

/* The bus and every core's state, as a frontend saves them */
static void sv_save(void)
{
   sv_blob_len = link_bus_save_size(fx_bus);
   CHECK(sv_blob_len <= sizeof(sv_blob));
   CHECK(link_bus_save(fx_bus, sv_blob, sizeof(sv_blob)));
   memcpy(sv_saved, sv, sizeof(sv));
}

/* A new session of n consoles loads them; a core saved inside an advance
 * makes it again, and its console is inside a frame until it has */
static void sv_load(unsigned n)
{
   unsigned c;
   sv_session(n);
   CHECK(link_bus_load(fx_bus, sv_blob, sv_blob_len));
   memcpy(sv, sv_saved, sizeof(sv));
   for (c = 0; c < n; c++)
   {
      sv[c].resume = sv[c].at < 4;
      CHECK(link_sched_in_frame(fx_sched, c) == sv[c].resume);
   }
}

static void sv_result(struct sv_result *r)
{
   memcpy(r->v, sv, sizeof(sv));
   memset(&r->counts, 0, sizeof(r->counts));
   link_bus_get_counts(fx_bus, &r->counts);
   r->counts.blocks = 0;
   r->hash          = link_bus_hash(fx_bus);
}

static bool sv_same(const struct sv_result *a, const struct sv_result *b, unsigned n)
{
   unsigned c;
   if (a->hash != b->hash || memcmp(&a->counts, &b->counts, sizeof(a->counts)))
      return false;
   for (c = 0; c < n; c++)
   {
      const struct sv_state *x = &a->v[c], *y = &b->v[c];
      if (     x->tick != y->tick || x->at != y->at || x->asked != y->asked
            || x->spun != y->spun || memcmp(x->grant, y->grant, sizeof(x->grant))
            || memcmp(x->flags, y->flags, sizeof(x->flags)))
         return false;
   }
   return true;
}

/* Two consoles: console 0 at its target 1, console 1 parked inside its
 * advance requesting 1500 */
static void sv_parked(void)
{
   sv_session(2);
   CHECK(fx_run2(1, 1) == LINK_SCHED_FRAME_WAITING);
   CHECK(fx_frames2(1, 0) && sv[1].at == 1);
   CHECK(!link_sched_in_frame(fx_sched, 0) && link_sched_in_frame(fx_sched, 1));
}

/* A no-progress park comes before the grant: the spinner, saved there,
 * still has its report pending, and loaded into a new session it makes the
 * advance again and gets it */
static void stalled_save_and_load(void)
{
   struct sv_result a, b;
   sv_session(3);
   CHECK(fx_run3(1, 1, 1) == LINK_SCHED_FRAME_WAITING);
   CHECK(fx_stats().spin_parks == 1);
   CHECK(link_sched_in_frame(fx_sched, 1) && link_sched_in_frame(fx_sched, 2));
   CHECK(sv[2].at == 2 && sv[2].spins == LINK_SCHED_SPIN_LIMIT && sv[2].asked == 0);
   sv_save();
   CHECK(fx_run3(2, 1, 2) == LINK_SCHED_FRAME_DONE);
   CHECK(sv[2].asked == 1 && sv[2].grant[0] == 512);
   CHECK(sv[2].flags[0] == RETRO_LINK_WAKE_TOPOLOGY);
   sv_result(&a);
   fx_free();

   sv_load(3);
   CHECK(fx_run3(1, 1, 2) == LINK_SCHED_FRAME_DONE);
   CHECK(link_sched_frames(fx_sched, 2) == 2);
   sv_result(&b);
   CHECK(sv_same(&a, &b, 3));
   fx_free();
}

/* Console 1's entry points, called inside link_sched_enter while it is
 * parked, make no link call: each call is answered as misplaced and
 * counted, the bus is as it was, and the run goes on as without them */
static void sv_misplaced(struct fx_console *k)
{
   struct link_bus_counts before, after;
   struct retro_link_wait w;
   struct retro_link_wait *list = &w;
   unsigned char buf[4];
   uint64_t hash  = link_bus_hash(fx_bus);
   size_t len     = sizeof(buf);
   uint32_t flags = 0;
   memset(&before, 0, sizeof(before));
   memset(&after, 0, sizeof(after));
   link_bus_get_counts(fx_bus, &before);
   link_sched_enter(fx_sched, k->index);
   CHECK(!k->link.send_msg(k->h, 1500, RETRO_LINK_BROADCAST, "x", 1));
   CHECK(!k->link.recv_msg(k->h, NULL, NULL, buf, &len) && len == 0);
   len = sizeof(buf);
   CHECK(!k->link.peek(k->h, NULL, NULL, &len) && len == 0);
   CHECK(fx_adv(k, 0, SV_FAR, 1600, &flags) == RETRO_LINK_UNBOUNDED);
   CHECK(flags == RETRO_LINK_WAKE_DETACHED);
   fx_wait(&w, k->h, 0, SV_FAR, 1600, FX_ASK);
   k->link.advance_multi(&list, 1);
   CHECK(w.grant == RETRO_LINK_UNBOUNDED && w.wake_flags == RETRO_LINK_WAKE_DETACHED);
   link_sched_leave(fx_sched);
   link_bus_get_counts(fx_bus, &after);
   CHECK(after.misplaced_call == before.misplaced_call + 5);
   CHECK(link_bus_hash(fx_bus) == hash);
}

static void entry_point_while_parked_misplaced(void)
{
   struct sv_result r[2];
   unsigned run;
   for (run = 0; run < 2; run++)
   {
      sv_parked();
      if (run)
         sv_misplaced(&fx_c[1]);
      CHECK(fx_run2(2, 1) == LINK_SCHED_FRAME_DONE);
      sv_result(&r[run]);
      fx_free();
   }
   CHECK(r[0].v[1].asked == 1 && r[0].v[1].grant[0] == 1500);
   r[1].counts.misplaced_call -= 5;
   CHECK(sv_same(&r[0], &r[1], 2));
}

static unsigned sv_done;

static void sv_done_hook(void *user)
{
   (void)user;
   sv_done++;
}

/* The parked advance returns as on a release and console 1 finishes its
 * frame, uncounted; the bus stays released until a load, which leaves
 * console 1 inside its frame again, and abandoning that frame runs it */
static void abandon_finishes_frames(void)
{
   sv_done = 0;
   sv_parked();
   link_sched_set_done(fx_sched, sv_done_hook);
   sv_save();
   link_sched_abandon(fx_sched);
   CHECK(sv[1].asked == 1 && sv[1].grant[0] == RETRO_LINK_UNBOUNDED);
   CHECK(sv[1].flags[0] == RETRO_LINK_WAKE_DETACHED);
   CHECK(sv[1].at == 4 && fx_c[1].finished == 1);
   CHECK(!link_sched_in_frame(fx_sched, 0) && !link_sched_in_frame(fx_sched, 1));
   CHECK(fx_frames2(1, 0) && sv_done == 0);
   CHECK(link_bus_released(fx_bus));
   CHECK(link_bus_load(fx_bus, sv_blob, sv_blob_len));
   CHECK(!link_bus_released(fx_bus));
   CHECK(link_sched_in_frame(fx_sched, 1));
   memcpy(sv, sv_saved, sizeof(sv));
   sv[1].resume = true;
   link_sched_abandon(fx_sched);
   CHECK(fx_c[1].runs == 2 && fx_c[1].finished == 2);
   CHECK(sv[1].asked == 1 && sv[1].grant[0] == RETRO_LINK_UNBOUNDED);
   CHECK(!link_sched_in_frame(fx_sched, 1) && !link_bus_resume_pending(fx_bus, 1));
   CHECK(fx_frames2(1, 0) && sv_done == 0 && link_bus_released(fx_bus));
   fx_free();
}

/* Loaded into a new session with console 1 inside its advance, the next
 * run resumes its frame, which ends once, as it did where it was saved */
static void resume_after_load(void)
{
   struct sv_result a, b;
   sv_parked();
   sv_save();
   CHECK(fx_run2(2, 1) == LINK_SCHED_FRAME_DONE);
   CHECK(fx_frames2(2, 1));
   CHECK(sv[1].asked == 1 && sv[1].grant[0] == 1500);
   CHECK(sv[1].flags[0] == RETRO_LINK_WAKE_TOPOLOGY);
   sv_result(&a);
   fx_free();

   sv_load(2);
   CHECK(link_bus_resume_pending(fx_bus, 1));
   /* Its retro_unserialize may attach the ports its state has; a send
    * before its frame resumes is misplaced */
   link_sched_enter(fx_sched, 1);
   CHECK(fx_c[1].link.attach(0, "test-radio", FX_RATE) == fx_c[1].h);
   CHECK(!fx_c[1].link.send_msg(fx_c[1].h, 1500, RETRO_LINK_BROADCAST, "x", 1));
   link_sched_leave(fx_sched);
   CHECK(fx_run2(1, 1) == LINK_SCHED_FRAME_DONE);
   CHECK(fx_frames2(1, 1) && fx_c[1].runs == 1 && fx_c[1].finished == 1);
   CHECK(!link_sched_in_frame(fx_sched, 1) && !link_bus_resume_pending(fx_bus, 1));
   sv_result(&b);
   CHECK(b.counts.misplaced_call == a.counts.misplaced_call + 1);
   b.counts.misplaced_call = a.counts.misplaced_call;
   CHECK(sv_same(&a, &b, 2));
   fx_free();
}

/* The resume hook's calls: each one's user, and whether any came off the
 * context the scheduler was driven from */
#define HOOK_LOG 96
static const void *hook_log[HOOK_LOG];
static unsigned hook_len;
static cothread_t hook_main;
static bool hook_off_main;

static void hook_start(void)
{
   memset(hook_log, 0, sizeof(hook_log));
   hook_len      = 0;
   hook_main     = co_active();
   hook_off_main = false;
}

static void hook_note(void *user)
{
   if (co_active() != hook_main)
      hook_off_main = true;
   if (hook_len < HOOK_LOG)
      hook_log[hook_len] = user;
   hook_len++;
}

static const void *hook_last(void)
{
   return hook_len && hook_len <= HOOK_LOG ? hook_log[hook_len - 1] : NULL;
}

static unsigned hook_calls(const void *user)
{
   unsigned i, n = 0;
   for (i = 0; i < hook_len && i < HOOK_LOG; i++)
      if (hook_log[i] == user)
         n++;
   return n;
}

/* Two steps of half a frame, each promising 64 ticks past its request,
 * which the others' promises do not reach until they have run: wherever
 * this console's code starts or goes on, the hook's last call was its own */
static void hook_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   uint64_t t           = k->tick;
   k->runs++;
   CHECK(hook_last() == k);
   fx_adv(k, t, t + 576, t + 512, NULL);
   CHECK(hook_last() == k);
   fx_adv(k, t + 512, t + 1088, t + 1024, NULL);
   CHECK(hook_last() == k);
   fx_end(k, 64);
   CHECK(hook_last() == k);
   k->finished++;
}

static void resume_hook_precedes_every_switch(void)
{
   unsigned o, c, f;
   struct link_sched_stats st;
   for (o = 0; o < 3; o++)
   {
      hook_start();
      fx_session(3, hook_run);
      fx_set_pick(o);
      link_sched_set_resume(fx_sched, hook_note);
      for (f = 0; f < 3; f++)
         CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
      st = fx_stats();
      CHECK(hook_len == st.switches);
      CHECK(hook_len <= HOOK_LOG && !hook_off_main);
      for (c = 0; c < 3; c++)
      {
         CHECK(fx_c[c].finished == 3);
         CHECK(hook_calls(&fx_c[c]) > 3); /* it parked, and was switched to again */
      }
      fx_free();
   }
}

static void resume_hook_on_enter(void)
{
   hook_start();
   fx_new(2, fx_idle_run);
   link_sched_set_resume(fx_sched, hook_note);
   link_sched_enter(fx_sched, 1);
   CHECK(hook_len == 1 && hook_last() == &fx_c[1]);
   link_sched_leave(fx_sched);
   CHECK(hook_len == 1);
   link_sched_enter(fx_sched, 2);
   link_sched_leave(fx_sched);
   link_sched_enter(NULL, 0);
   CHECK(hook_len == 1 && !hook_off_main);
   fx_free();
}

static void resume_hook_cleared(void)
{
   unsigned calls;
   hook_start();
   fx_session(2, fx_plain_run);
   link_sched_set_resume(fx_sched, hook_note);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   calls = hook_len;
   CHECK(calls >= 2);
   link_sched_set_resume(fx_sched, NULL);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   link_sched_enter(fx_sched, 0);
   link_sched_leave(fx_sched);
   CHECK(hook_len == calls);
   link_sched_set_resume(NULL, hook_note);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(hook_len == calls);
   CHECK(fx_c[0].finished == 3 && fx_c[1].finished == 3);
   fx_free();
}

/* Consoles 1 and 2 park on console 0, which stands at its target; the
 * abandon switches to each to finish its frame */
static void resume_hook_in_abandon(void)
{
   struct link_sched_stats st;
   uint64_t before;
   hook_start();
   fx_session(3, hook_run);
   link_sched_set_resume(fx_sched, hook_note);
   CHECK(fx_run3(0, 1, 1) == LINK_SCHED_FRAME_WAITING);
   CHECK(link_sched_in_frame(fx_sched, 1) && link_sched_in_frame(fx_sched, 2));
   st     = fx_stats();
   before = st.switches;
   CHECK(hook_len == before);
   link_sched_abandon(fx_sched);
   st = fx_stats();
   CHECK(st.switches >= before + 2);
   CHECK(hook_len == st.switches && !hook_off_main);
   CHECK(hook_calls(&fx_c[0]) == 0);
   CHECK(fx_c[0].runs == 0 && fx_c[1].finished == 1 && fx_c[2].finished == 1);
   CHECK(!link_sched_in_frame(fx_sched, 1) && !link_sched_in_frame(fx_sched, 2));
   fx_free();
}

#ifdef HAVE_THREADS
struct foreign_got
{
   retro_link_port_t *attached;
   uint64_t asked, bare, multi;
   uint32_t asked_flags, multi_flags;
   size_t recv_len, peek_len;
   unsigned count;
   int peers;
   bool sent, received, peeked;
};
static struct foreign_got foreign;
static unsigned foreign_frame; /* console 0 makes the calls when runs + 1 == this */

static void foreign_on_thread(void (*fn)(void*), void *data)
{
   sthread_t *t = sthread_create(fn, data);
   CHECK(t != NULL);
   if (t)
      sthread_join(t);
}

/* Every interface call on console 0's port, as a core's own thread would
 * make them. Each advance asks no further than its local tick, so a
 * scheduler that took them would grant at once and never park here. */
static void foreign_calls(void *data)
{
   struct fx_console *k = (struct fx_console*)data;
   struct retro_link_wait w;
   struct retro_link_wait *list = &w;
   unsigned char buf[16];
   uint64_t tick = 0;
   unsigned from = 0;
   if (!fx_linked(&k->link))
   {
      CHECK(fx_linked(&k->link));
      return;
   }
   foreign.attached    = k->link.attach(0, "test-cable", FX_RATE);
   foreign.count       = 7;
   foreign.peers       = k->link.peers(k->h, &foreign.count);
   foreign.sent        = k->link.send_msg(k->h, k->tick + 64, RETRO_LINK_BROADCAST, "x", 1);
   foreign.recv_len    = sizeof(buf);
   foreign.received    = k->link.recv_msg(k->h, &tick, &from, buf, &foreign.recv_len);
   foreign.peek_len    = sizeof(buf);
   foreign.peeked      = k->link.peek(k->h, &tick, &from, &foreign.peek_len) != NULL;
   foreign.asked       = fx_adv(k, k->tick, k->tick + 64, k->tick, &foreign.asked_flags);
   foreign.bare        = fx_adv(k, k->tick, k->tick + 64, k->tick, NULL);
   w.handle            = k->h;
   w.local_tick        = k->tick;
   w.safe_tick         = k->tick + 64;
   w.request_tick      = k->tick;
   w.grant             = 0;
   w.wake_flags        = FX_ASK;
   k->link.advance_multi(&list, 1);
   foreign.multi       = w.grant;
   foreign.multi_flags = w.wake_flags;
   k->link.detach(k->h);
}

static void foreign_send(void *data)
{
   struct fx_console *k = (struct fx_console*)data;
   if (fx_linked(&k->link))
      foreign.sent = k->link.send_msg(k->h, k->tick + 64, RETRO_LINK_BROADCAST, "x", 1);
}

static void foreign_run(void *user)
{
   struct fx_console *k = (struct fx_console*)user;
   if (k->index == 0 && k->runs + 1 == foreign_frame)
   {
      uint64_t hash = link_bus_hash(fx_bus);
      foreign_on_thread(foreign_calls, k);
      CHECK(link_bus_hash(fx_bus) == hash);
   }
   fx_plain_run(user);
}

static void foreign_calls_refused(void)
{
   struct link_bus_counts before, after;
   unsigned count = 0;
   memset(&foreign, 0, sizeof(foreign));
   foreign_frame = 2;
   fx_session(2, foreign_run);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   CHECK(fx_stats().foreign_calls == 0);
   CHECK(link_sched_foreign_console(fx_sched) == -1);
   link_bus_get_counts(fx_bus, &before);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_RELEASED);
   link_bus_get_counts(fx_bus, &after);
   CHECK(!foreign.attached);
   CHECK(foreign.peers == -1 && foreign.count == 0);
   CHECK(!foreign.sent);
   CHECK(!foreign.received && foreign.recv_len == 0);
   CHECK(!foreign.peeked && foreign.peek_len == 0);
   CHECK(foreign.asked == RETRO_LINK_UNBOUNDED && foreign.asked_flags == RETRO_LINK_WAKE_DETACHED);
   CHECK(foreign.bare == RETRO_LINK_UNBOUNDED);
   CHECK(foreign.multi == RETRO_LINK_UNBOUNDED && foreign.multi_flags == RETRO_LINK_WAKE_DETACHED);
   CHECK(fx_stats().foreign_calls == 9);
   CHECK(link_sched_foreign_console(fx_sched) == 0);
   CHECK(after.misplaced_call == before.misplaced_call);
   CHECK(link_bus_peers(fx_bus, 0, fx_c[0].h, &count) == 0 && count == 2); /* the detach was refused */
   CHECK(fx_c[0].finished == 2 && fx_c[1].finished == 2);
   fx_free();
}

/* Inside an entry point outside a frame: refused, and the next run
 * releases naming the entered console */
static void foreign_call_while_entered(void)
{
   memset(&foreign, 0, sizeof(foreign));
   fx_session(2, fx_plain_run);
   link_sched_enter(fx_sched, 1);
   foreign_on_thread(foreign_send, &fx_c[1]);
   link_sched_leave(fx_sched);
   CHECK(!foreign.sent);
   CHECK(fx_stats().foreign_calls == 1);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_RELEASED);
   CHECK(link_sched_foreign_console(fx_sched) == 1);
   fx_free();
}

/* A load abandons a released run's frames: neither the abandon nor a stall
 * release after the load names a console */
static void abandon_forgets_foreign_console(void)
{
   memset(&foreign, 0, sizeof(foreign));
   stall_calls = 0;
   fx_session(2, stall_run);
   sv_save();
   link_sched_enter(fx_sched, 1);
   foreign_on_thread(foreign_send, &fx_c[1]);
   link_sched_leave(fx_sched);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_RELEASED);
   CHECK(link_sched_foreign_console(fx_sched) == 1);
   link_sched_abandon(fx_sched);
   CHECK(link_sched_foreign_console(fx_sched) == -1);
   CHECK(link_bus_load(fx_bus, sv_blob, sv_blob_len));
   fx_c[1].tick = 0;
   stall_calls  = 0;
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_RELEASED);
   CHECK(link_sched_stuck_report(fx_sched, NULL, 0) == 1);
   CHECK(link_sched_foreign_console(fx_sched) == -1);
   fx_free();
}

static void foreign_attach(void *data)
{
   struct fx_console *k = (struct fx_console*)data;
   if (fx_linked(&k->link))
      foreign.attached = k->link.attach(1, "test-cable", FX_RATE);
}

/* Between runs, with no scheduler active, the one last made active takes
 * the call: refused, counted, and its next run releases naming the
 * console of the call's port, not console 1, whose code ran last. A
 * freed scheduler takes none. */
static void foreign_call_with_none_active(void)
{
   memset(&foreign, 0, sizeof(foreign));
   fx_session(2, fx_plain_run);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   foreign_on_thread(foreign_send, &fx_c[0]);
   CHECK(!foreign.sent);
   CHECK(fx_stats().foreign_calls == 1);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_RELEASED);
   CHECK(link_sched_foreign_console(fx_sched) == 0);
   fx_free();
   foreign_on_thread(foreign_send, &fx_c[0]);
   CHECK(!foreign.sent);
}

/* Refused calls on console 0's port, then console 1's: the first names
 * the console, not console 1, whose code ran last. An attach, which has
 * no port yet, names the console whose code ran last. */
static void foreign_call_names_its_port(void)
{
   memset(&foreign, 0, sizeof(foreign));
   fx_session(2, fx_plain_run);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   foreign_on_thread(foreign_send, &fx_c[0]);
   foreign_on_thread(foreign_send, &fx_c[1]);
   CHECK(fx_stats().foreign_calls == 2);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_RELEASED);
   CHECK(link_sched_foreign_console(fx_sched) == 0);
   fx_free();
   memset(&foreign, 0, sizeof(foreign));
   fx_session(2, fx_plain_run);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_DONE);
   foreign_on_thread(foreign_attach, &fx_c[0]);
   CHECK(!foreign.attached);
   CHECK(link_sched_run_frame(fx_sched) == LINK_SCHED_FRAME_RELEASED);
   CHECK(link_sched_foreign_console(fx_sched) == 1);
   fx_free();
}
#endif

static const struct
{
   const char *name;
   void (*run)(void);
} tests[] = {
   { "env_call_versions",                 env_call_versions },
   { "env_needs_a_console",               env_needs_a_console },
   { "enter_leave_attach",                enter_leave_attach },
   { "calls_outside_entry_points",        calls_outside_entry_points },
   { "single_advance_is_one_entry_multi", single_advance_is_one_entry_multi },
   { "park_and_resume",                   park_and_resume },
   { "pick_orders_same_result",           pick_orders_same_result },
   { "stuck_and_release",                 stuck_and_release },
   { "no_progress_park",                  no_progress_park },
   { "no_progress_stuck",                 no_progress_stuck },
   { "held_console_not_run",              held_console_not_run },
   { "targets_reach_own_edges",           targets_reach_own_edges },
   { "waiting_on_console_at_target",      waiting_on_console_at_target },
   { "next_frame_starts_at_once",         next_frame_starts_at_once },
   { "release_only_on_real_stall",        release_only_on_real_stall },
   { "done_hook_on_main",                 done_hook_on_main },
   { "targets_to_first_edge_at_or_after", targets_to_first_edge_at_or_after },
   { "run_frame_resets_journal",          run_frame_resets_journal },
   { "advance_multi_list_out_of_order",   advance_multi_list_out_of_order },
   { "fuzz_spans_never_release",          fuzz_spans_never_release },
   { "fuzz_membership_never_release",     fuzz_membership_never_release },
   { "middle_join_same_in_any_order",     middle_join_same_in_any_order },
   { "late_join_waits_for_first_span",    late_join_waits_for_first_span },
   { "late_sender_from_names_it",         late_sender_from_names_it },
   { "flags_from_environment",            flags_from_environment },
   { "reply_only_from_port_list",         reply_only_from_port_list },
   { "stalled_save_and_load",             stalled_save_and_load },
   { "entry_point_while_parked_misplaced", entry_point_while_parked_misplaced },
   { "abandon_finishes_frames",           abandon_finishes_frames },
   { "resume_after_load",                 resume_after_load },
   { "resume_hook_precedes_every_switch", resume_hook_precedes_every_switch },
   { "resume_hook_on_enter",              resume_hook_on_enter },
   { "resume_hook_cleared",               resume_hook_cleared },
   { "resume_hook_in_abandon",            resume_hook_in_abandon },
#ifdef HAVE_THREADS
   { "foreign_calls_refused",             foreign_calls_refused },
   { "foreign_call_while_entered",        foreign_call_while_entered },
   { "abandon_forgets_foreign_console",   abandon_forgets_foreign_console },
   { "foreign_call_with_none_active",     foreign_call_with_none_active },
   { "foreign_call_names_its_port",       foreign_call_names_its_port }
#endif
};

int main(void)
{
   unsigned i;
   for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
   {
      int before = failures;
      tests[i].run();
      printf("%s %s\n", failures == before ? "PASS" : "FAIL", tests[i].name);
   }
   return failures ? 1 : 0;
}
