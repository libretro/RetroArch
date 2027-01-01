/* The PipeWire MIDI driver in a stand-in for the graph: the device asked
 * for is the one linked, one that is not there is refused, all sound off
 * reaches a device that is let go of, messages keep their time at any
 * quantum, and a device unplugged is linked again when it is back.
 * Needs PipeWire's headers, and neither its library nor a daemon. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <pipewire/pipewire.h>
#include <pipewire/filter.h>
#include <spa/control/control.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>

#include <rthreads/rthreads.h>
#include <retro_atomic.h>

#include "../../../audio/common/pipewire.h"
#include "../../../configuration.h"
#include "../../../midi_driver.h"

/* Macros in some versions of PipeWire, inline functions in others. */
#undef pw_core_get_registry
#undef pw_core_create_object
#undef pw_registry_add_listener
#undef pw_loop_add_event
#undef pw_loop_signal_event
#undef pw_loop_destroy_source
#define pw_core_get_registry(c, v, s)           ((struct pw_registry*)&g)
#define pw_core_create_object(c, f, t, v, p, s) fake_link(p)
#define pw_registry_add_listener(r, h, e, d) \
   ((void)(h), g.reg = (e), g.reg_data = (d))
#define pw_loop_add_event(l, f, d) \
   (g.event = (f), g.event_data = (d), g.sources++, (struct spa_source*)&g)
#define pw_loop_signal_event(l, s) \
   ((void)(l), (void)(s), retro_atomic_store_release_int(&g.signalled, 1))
#define pw_loop_destroy_source(l, s)            (g.sources--)

static unsigned failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; \
   printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

#define MAX_OBJECTS 32
#define MAX_EVENTS  4096

typedef struct
{
   uint32_t id, node;
   const char *name, *format;
   int out;
} fake_device_t;

typedef struct
{
   const struct pw_filter_events *events;
   void *data;
   int used, dir, linked;    /* linked: the device's id */
   uint32_t node, port;
} fake_filter_t;

typedef struct { uint32_t device; uint64_t at; uint32_t size; uint8_t b[3]; } heard_t;

static struct
{
   const struct pw_registry_events *reg;
   void *reg_data;
   void (*event)(void *data, uint64_t count);
   void *event_data;
   retro_atomic_int_t signalled;
   slock_t *graph;           /* the cycle, against what changes the graph */
   fake_device_t dev[MAX_OBJECTS];
   unsigned devs;
   fake_filter_t filter[MAX_OBJECTS];
   struct { fake_filter_t *f; } link[MAX_OBJECTS];
   heard_t heard[MAX_EVENTS];
   unsigned nheard;
   uint8_t send[5000];       /* what the input device says next */
   uint32_t send_size, send_type, send_at;
   uint32_t duration, max_size;
   uint64_t now;
   uint32_t next_id;
   int sources, cores, links, props, waits, no_daemon;
} g;

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }
void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }
size_t midi_driver_get_event_size(uint8_t status)
{ return (status >> 5) == 6 ? 2 : status < 0xF0 ? 3 : 1; }

static char names[4096];
static size_t names_len;
bool midi_device_names_append(struct midi_device_names *n, const char *name)
{
   strcpy(names + names_len, name);
   names_len += strlen(name) + 1;
   n->count++;
   return true;
}

typedef struct
{
   struct pw_properties p;
   struct spa_dict_item items[16];
   char text[16][64];
} fake_props_t;

struct pw_properties *pw_properties_new(const char *key, ...)
{
   va_list ap;
   fake_props_t *f = (fake_props_t*)calloc(1, sizeof(*f));
   va_start(ap, key);
   while (key)
   {
      unsigned n = f->p.dict.n_items++;
      snprintf(f->text[n], sizeof(f->text[n]), "%s", va_arg(ap, const char*));
      f->items[n].key   = key;
      f->items[n].value = f->text[n];
      key               = va_arg(ap, const char*);
   }
   va_end(ap);
   f->p.dict.items = f->items;
   g.props++;
   return &f->p;
}
void pw_properties_free(struct pw_properties *p) { free(p); g.props--; }

static void announce(uint32_t id, uint32_t node, const char *name,
      const char *format, int out)
{
   char node_s[16];
   struct spa_dict_item items[5];
   struct spa_dict dict = SPA_DICT_INIT(items, 5);
   snprintf(node_s, sizeof(node_s), "%u", node);
   items[0] = SPA_DICT_ITEM_INIT(PW_KEY_FORMAT_DSP, format);
   items[1] = SPA_DICT_ITEM_INIT(PW_KEY_PORT_DIRECTION, out ? "out" : "in");
   items[2] = SPA_DICT_ITEM_INIT(PW_KEY_NODE_ID, node_s);
   items[3] = SPA_DICT_ITEM_INIT(PW_KEY_PORT_ALIAS, name);
   items[4] = SPA_DICT_ITEM_INIT(PW_KEY_PORT_NAME, out ? "capture" : "playback");
   if (g.reg)
      g.reg->global(g.reg_data, id, 0, PW_TYPE_INTERFACE_Port, 3, &dict);
}

static uint32_t plug_as(const char *name, const char *format, int out)
{
   fake_device_t *d = &g.dev[g.devs++];
   d->id     = ++g.next_id;
   d->node   = ++g.next_id;
   d->name   = name;
   d->format = format;
   d->out    = out;
   announce(d->id, d->node, name, format, out);
   return d->id;
}
static uint32_t plug(const char *name, int out)
{ return plug_as(name, "8 bit raw midi", out); }

static void unplug(uint32_t id)
{
   unsigned i;
   for (i = 0; i < g.devs; i++)
      if (g.dev[i].id == id)
      {
         memmove(&g.dev[i], &g.dev[i + 1], (--g.devs - i) * sizeof(g.dev[i]));
         break;
      }
   if (g.reg)
      g.reg->global_remove(g.reg_data, id);
}

bool pipewire_core_init(pipewire_core_t **pw, const char *name,
      const struct pw_registry_events *events)
{
   (void)name; (void)events;
   *pw                = (pipewire_core_t*)calloc(1, sizeof(**pw));
   (*pw)->thread_loop = (struct pw_thread_loop*)&g;
   g.cores++;
   return !g.no_daemon;
}
void pipewire_core_deinit(pipewire_core_t *pw)
{ free(pw); g.cores--; g.reg = NULL; }
bool pipewire_core_wait_resync(pipewire_core_t *pw)
{
   unsigned i;
   (void)pw;
   for (i = 0; i < g.devs; i++)
      announce(g.dev[i].id, g.dev[i].node, g.dev[i].name, g.dev[i].format,
            g.dev[i].out);
   return true;
}
void pw_thread_loop_lock(struct pw_thread_loop *l)   { (void)l; }
void pw_thread_loop_unlock(struct pw_thread_loop *l) { (void)l; }
void pw_thread_loop_signal(struct pw_thread_loop *l, bool w) { (void)l; (void)w; }
struct pw_loop *pw_thread_loop_get_loop(struct pw_thread_loop *l)
{ return (struct pw_loop*)l; }

struct pw_filter *pw_filter_new(struct pw_core *core, const char *name,
      struct pw_properties *props)
{
   unsigned i = 0;
   (void)core; (void)name;
   pw_properties_free(props);
   slock_lock(g.graph);
   while (g.filter[i].used)
      i++;
   memset(&g.filter[i], 0, sizeof(g.filter[i]));
   g.filter[i].used = 1;
   g.filter[i].node = SPA_ID_INVALID;
   slock_unlock(g.graph);
   return (struct pw_filter*)&g.filter[i];
}
void pw_filter_add_listener(struct pw_filter *filter, struct spa_hook *hook,
      const struct pw_filter_events *events, void *data)
{
   (void)hook;
   ((fake_filter_t*)filter)->events = events;
   ((fake_filter_t*)filter)->data   = data;
}
void *pw_filter_add_port(struct pw_filter *filter, enum pw_direction dir,
      enum pw_filter_port_flags flags, size_t size, struct pw_properties *props,
      const struct spa_pod **params, uint32_t n)
{
   (void)flags; (void)size; (void)params; (void)n;
   pw_properties_free(props);
   ((fake_filter_t*)filter)->dir = dir;
   return filter;
}
/* The graph tells of the node and its port later: see settle(). */
int pw_filter_connect(struct pw_filter *filter, enum pw_filter_flags flags,
      const struct spa_pod **params, uint32_t n)
{ (void)filter; (void)flags; (void)params; (void)n; return 0; }
uint32_t pw_filter_get_node_id(struct pw_filter *filter)
{ return ((fake_filter_t*)filter)->node; }
void pw_filter_destroy(struct pw_filter *filter)
{
   fake_filter_t *f = (fake_filter_t*)filter;
   CHECK(!f->linked, "a port destroyed before its link");
   slock_lock(g.graph);
   f->used = 0;
   slock_unlock(g.graph);
   if (f->port && g.reg)
      g.reg->global_remove(g.reg_data, f->port);
}

static struct pw_proxy *fake_link(const struct spa_dict *props)
{
   unsigned i, slot = 0;
   uint32_t out = atoi(spa_dict_lookup(props, "link.output.port"));
   uint32_t in  = atoi(spa_dict_lookup(props, "link.input.port"));
   while (g.link[slot].f)
      slot++;
   slock_lock(g.graph);
   for (i = 0; i < MAX_OBJECTS; i++)
   {
      fake_filter_t *f = &g.filter[i];
      if (f->used && f->port && (f->port == out || f->port == in))
      {
         f->linked      = f->port == out ? in : out;
         g.link[slot].f = f;
      }
   }
   slock_unlock(g.graph);
   CHECK(g.link[slot].f, "a link from %u to %u is none of ours", out, in);
   g.links++;
   return (struct pw_proxy*)&g.link[slot];
}
void pw_proxy_destroy(struct pw_proxy *proxy)
{
   fake_filter_t **f = (fake_filter_t**)proxy;
   slock_lock(g.graph);
   (*f)->linked = 0;
   slock_unlock(g.graph);
   *f = NULL;
   g.links--;
}

static uint8_t buf_mem[32768] __attribute__((aligned(8)));
static struct spa_chunk buf_chunk;
static struct spa_data buf_data;
static struct spa_buffer buf_spa;
static struct pw_buffer buf_pw;
struct pw_buffer *pw_filter_dequeue_buffer(void *port) { (void)port; return &buf_pw; }
int pw_filter_queue_buffer(void *port, struct pw_buffer *b) { (void)port; (void)b; return 0; }

/* One cycle of the graph: only what is linked runs. */
static void cycle(void)
{
   unsigned i;
   struct spa_io_position pos;
   slock_lock(g.graph);
   memset(&pos, 0, sizeof(pos));
   pos.clock.rate.num   = 1;
   pos.clock.rate.denom = 48000;
   pos.clock.duration   = g.duration;
   buf_pw.buffer        = &buf_spa;
   buf_spa.n_datas      = 1;
   buf_spa.datas        = &buf_data;
   buf_data.data        = buf_mem;
   buf_data.chunk       = &buf_chunk;
   buf_data.maxsize     = g.max_size;
   for (i = 0; i < MAX_OBJECTS; i++)
   {
      struct spa_pod_control *c;
      struct spa_pod_builder b;
      struct spa_pod_frame frame;
      fake_filter_t *f = &g.filter[i];
      if (!f->used || !f->linked)
         continue;
      buf_chunk.offset = buf_chunk.size = 0;
      if (f->dir == PW_DIRECTION_INPUT)
      {
         spa_pod_builder_init(&b, buf_mem, sizeof(buf_mem));
         spa_pod_builder_push_sequence(&b, &frame, 0);
         if (g.send_size)
         {
            spa_pod_builder_control(&b, g.send_at, g.send_type);
            spa_pod_builder_bytes(&b, g.send, g.send_size);
            g.send_size = 0;
         }
         spa_pod_builder_pop(&b, &frame);
         buf_chunk.size = b.state.offset;
      }
      f->events->process(f->data, &pos);
      if (f->dir == PW_DIRECTION_INPUT)
         continue;
      CHECK(buf_chunk.size >= 16 && buf_chunk.size <= g.max_size,
            "%u bytes in a buffer of %u", buf_chunk.size, g.max_size);
      SPA_POD_SEQUENCE_FOREACH((struct spa_pod_sequence*)(void*)buf_mem, c)
      {
         heard_t *h = &g.heard[g.nheard++ % MAX_EVENTS];
         CHECK(c->offset < g.duration, "offset %u of %u", c->offset, g.duration);
         h->device  = f->linked;
         h->at      = g.now + c->offset;
         h->size    = SPA_POD_BODY_SIZE(&c->value);
         memcpy(h->b, SPA_POD_BODY(&c->value), h->size < 3 ? h->size : 3);
      }
   }
   g.now += g.duration;
   slock_unlock(g.graph);
}
/* The thread loop's turn. */
static void dispatch(void)
{
   if (retro_atomic_load_acquire_int(&g.signalled))
   {
      retro_atomic_store_release_int(&g.signalled, 0);
      if (g.sources)
         g.event(g.event_data, 1);
   }
}
bool pipewire_loop_wait_ms(pipewire_core_t *pw, unsigned ms)
{ (void)pw; (void)ms; g.waits++; cycle(); dispatch(); return g.waits < 100; }
/* New ports of ours get their ids. */
static void settle(void)
{
   unsigned i;
   for (i = 0; i < MAX_OBJECTS; i++)
   {
      fake_filter_t *f = &g.filter[i];
      if (f->used && !f->port)
      {
         f->node = ++g.next_id;
         f->port = ++g.next_id;
         announce(f->port, f->node, "RetroArch:ours", "8 bit raw midi",
               f->dir == PW_DIRECTION_OUTPUT);
      }
   }
}

#include "../../../midi/drivers/pipewire_midi.c"

#define LONG_NAME "Midi Through:(playback_0) Midi Through Port-0, and more"

static bool put(void *d, uint8_t a, uint8_t b, uint8_t c, uint32_t delta)
{
   uint8_t data[3];
   midi_event_t ev;
   data[0]       = a;
   data[1]       = b;
   data[2]       = c;
   ev.data       = data;
   ev.data_size  = 3;
   ev.delta_time = delta;
   return midi_pipewire.write(d, &ev);
}
static unsigned heard(uint32_t device, uint8_t status, uint8_t data)
{
   unsigned i, n = 0;
   for (i = 0; i < g.nheard && i < MAX_EVENTS; i++)
      n += g.heard[i].device == device && (g.heard[i].b[0] & 0xF0) == status
         && g.heard[i].b[1] == data;
   return n;
}
static void all_sound_off(void *d)
{
   unsigned i;
   for (i = 0; i < 16; i++)
      put(d, 0xB0 | i, 120, 0, 0);
}
static size_t take(void *d, uint8_t *out, size_t cap, uint32_t *delta)
{
   size_t n = 0;
   static uint8_t own[4096];
   midi_event_t ev;
   for (;;)
   {
      ev.data      = own;
      ev.data_size = sizeof(own);
      if (!midi_pipewire.read(d, &ev) || n + ev.data_size > cap)
         return n;
      memcpy(out + n, ev.data, ev.data_size);
      n += ev.data_size;
      if (delta)
         *delta = ev.delta_time;
   }
}

static void test_devices(void)
{
   unsigned i;
   struct midi_device_names out = {0}, in = {0};
   uint32_t ten, one, twin, keys, far_off;
   void *d;

   CHECK(sizeof(((settings_t*)0)->arrays.midi_output) >= NAME_MAX_LENGTH
         && sizeof(((settings_t*)0)->arrays.midi_input) >= NAME_MAX_LENGTH,
         "a device's name does not fit its setting");

   ten     = plug("Synth:Port 10", 0);
   one     = plug("Synth:Port 1", 0);
   twin    = plug("Synth:Port 1", 0);
   far_off = plug(LONG_NAME, 0);
   keys    = plug_as("Keys:out", "32 bit raw UMP", 1);
   plug_as("Speakers:left", "32 bit float mono audio", 0);

   names_len = 0;
   CHECK(midi_pipewire.get_avail_outputs(&out) && out.count == 4,
         "%u outputs", (unsigned)out.count);
   CHECK(!memcmp(names, "Synth:Port 10\0Synth:Port 1\0Synth:Port 1 #2\0"
            LONG_NAME, 43 + sizeof(LONG_NAME)), "the outputs' names");
   names_len = 0;
   CHECK(midi_pipewire.get_avail_inputs(&in) && in.count == 1
         && !strcmp(names, "Keys:out"), "the inputs");

   /* The second time nothing has been listed since the last one. */
   for (i = 0; i < 2; i++)
   {
      g.nheard = 0;
      d        = midi_pipewire.init(NULL, "Synth:Port 1");
      CHECK(d, "no driver");
      CHECK(put(d, 0x90, 60, 1, 0), "a note before there is a link");
      settle();
      cycle();
      CHECK(heard(one, 0x90, 60) == 1 && g.nheard == 1,
            "time %u: played on another device", i);
      midi_pipewire.free(d);
   }
   d = midi_pipewire.init(NULL, "Synth:Port 1 #2");
   settle();
   put(d, 0x90, 61, 1, 0);
   cycle();
   CHECK(heard(twin, 0x90, 61) == 1, "the second of two alike");

   /* One that is not there. */
   CHECK(!midi_pipewire.set_output(d, "Synth:Port"), "half a name taken");
   put(d, 0x90, 62, 1, 0);
   cycle();
   CHECK(heard(twin, 0x90, 62) == 1, "the last device was not kept");
   midi_pipewire.free(d);
   CHECK(!midi_pipewire.init(NULL, "Gone"), "opened an output not there");
   CHECK(!midi_pipewire.init("Gone", NULL), "opened an input not there");
   (void)ten;
   (void)keys;
   (void)far_off;
}

static void test_silence(void)
{
   uint32_t ten = g.dev[0].id, one = g.dev[1].id;
   void *d      = midi_pipewire.init(NULL, "Synth:Port 1");

   settle();
   g.nheard = g.waits = 0;
   put(d, 0x90, 60, 1, 0);
   put(d, 0x90, 61, 1, 90000);      /* not due for a while */
   cycle();
   all_sound_off(d);
   CHECK(midi_pipewire.set_output(d, "Synth:Port 10"), "another device");
   CHECK(!g.waits, "changing devices waited");
   settle();
   put(d, 0x90, 62, 1, 0);
   cycle();
   CHECK(heard(one, 0xB0, 120) == 16, "%u of 16 channels silenced on a change",
         heard(one, 0xB0, 120));
   CHECK(heard(ten, 0x90, 62) == 1, "the new device is not heard");
   cycle();
   dispatch();
   CHECK(g.links == 1, "%d links once the last device is done", g.links);

   all_sound_off(d);
   midi_pipewire.free(d);
   CHECK(heard(ten, 0xB0, 120) == 16, "%u of 16 channels silenced on close",
         heard(ten, 0xB0, 120));
   CHECK(g.waits <= 3, "%d waits to close", g.waits);

   /* Off, and closed while nothing is linked yet. */
   d = midi_pipewire.init(NULL, "Synth:Port 1");
   all_sound_off(d);
   CHECK(midi_pipewire.set_output(d, NULL), "output off");
   CHECK(!put(d, 0x90, 1, 1, 0), "a note written to no device");
   midi_pipewire.free(d);
}

static void test_time(void)
{
   static const uint32_t quantum[] = { 32, 64, 256, 1024, 4096 };
   unsigned q, i;
   void *d = midi_pipewire.init(NULL, "Synth:Port 1");
   settle();

   for (q = 0; q < sizeof(quantum) / sizeof(quantum[0]); q++)
   {
      g.duration = quantum[q];
      g.nheard   = 0;
      /* After a rest, a frame's worth of notes 2 ms apart. */
      for (i = 0; i < 48000 / quantum[q]; i++)
         cycle();
      for (i = 0; i < 8; i++)
         put(d, 0x90, i, 1, i ? 2000 : 500000);
      for (i = 0; i < 4096 / quantum[q]; i++)
         cycle();
      CHECK(g.nheard == 8, "%u notes at a quantum of %u", g.nheard, quantum[q]);
      for (i = 0; i < 8; i++)
         CHECK(g.heard[i].b[1] == i && g.heard[i].at - g.heard[0].at == i * 96,
               "quantum %u: note %u at %u frames, not %u", quantum[q], i,
               (unsigned)(g.heard[i].at - g.heard[0].at), i * 96);
   }

   /* Ten seconds written at once, as in fast-forward: no more than a tenth
    * of one is left to wait for, and what is written is not lost. */
   g.duration = 256;
   g.nheard   = 0;
   for (i = 0; i < 1000; i++)
      CHECK(put(d, 0x90, i & 127, 1, 10000), "note %u lost", i);
   for (i = 0; i < 48000 / 256 / 2; i++)
      cycle();
   CHECK(g.nheard == 1000, "%u of 1000 notes after half a second", g.nheard);
   midi_pipewire.free(d);
}

static void test_replug(void)
{
   void *d = midi_pipewire.init("Keys:out", LONG_NAME);
   uint32_t id = g.dev[3].id;
   settle();
   put(d, 0x90, 1, 1, 0);
   cycle();
   put(d, 0x90, 2, 1, 50000);
   unplug(id);
   CHECK(!put(d, 0x90, 3, 1, 0) && !midi_pipewire.flush(d),
         "written to a device that is gone");
   id       = plug(LONG_NAME, 0);
   g.nheard = 0;
   cycle();
   CHECK(put(d, 0x90, 4, 1, 0) && midi_pipewire.flush(d), "it is back");
   cycle();
   CHECK(heard(id, 0x90, 4) == 1 && g.nheard == 1,
         "%u notes after it came back, not the new one", g.nheard);
   midi_pipewire.free(d);
}

static void test_sizes(void)
{
   static const uint32_t note2[2]  = { 0x40903C00, 0x80000000 };
   static const uint32_t quiet2[2] = { 0x40903C00, 0x00010000 };
   static const uint32_t prog2[2]  = { 0x40C30001, 0x05000102 };
   static const uint32_t bend2[2]  = { 0x40E20000, 0x80000000 };
   static const uint32_t note1[1]  = { 0x20913C40 };
   static const uint32_t sysex[4]  = { 0x30160102, 0x03040506,
                                       0x30320708, 0x00000000 };
   static const struct
   { const uint32_t *ump; size_t words, size; uint8_t want[10]; } t[] = {
      { note1,  1, 3, { 0x91, 0x3C, 0x40 } },
      { note2,  2, 3, { 0x90, 0x3C, 0x40 } },
      { quiet2, 2, 3, { 0x90, 0x3C, 1 } },
      { prog2,  2, 8, { 0xB3, 0, 1, 0xB3, 32, 2, 0xC3, 5 } },
      { bend2,  2, 3, { 0xE2, 0, 0x40 } },
      { sysex,  4, 10, { 0xF0, 1, 2, 3, 4, 5, 6, 7, 8, 0xF7 } },
      { sysex,  3, 7, { 0xF0, 1, 2, 3, 4, 5, 6 } }     /* cut short */
   };
   static uint8_t big[5000], got[8192];
   unsigned i;
   uint32_t delta;
   midi_event_t ev;
   void *d = midi_pipewire.init("Keys:out", "Synth:Port 1");
   settle();

   memset(big, 1, sizeof(big));
   big[0]        = 0xF0;
   g.nheard      = 0;
   ev.data       = big;
   ev.delta_time = 0;
   ev.data_size  = 600;
   CHECK(midi_pipewire.write(d, &ev), "a SysEx of 600 bytes");
   ev.data_size  = 4096;
   CHECK(midi_pipewire.write(d, &ev), "a SysEx of 4096 bytes");
   ev.data_size  = 4097;
   CHECK(!midi_pipewire.write(d, &ev), "a SysEx too large");
   cycle();
   CHECK(g.nheard == 1 && g.heard[0].size == 600,
         "more in a cycle than older versions pass on");
   cycle();
   CHECK(g.nheard == 2 && g.heard[1].size == 4096, "the larger SysEx");
   /* A buffer it cannot fit costs that event alone. */
   g.max_size    = 4096;
   ev.data_size  = 4096;
   midi_pipewire.write(d, &ev);
   put(d, 0x90, 1, 1, 0);
   cycle();
   CHECK(g.nheard == 3 && g.heard[2].size == 3, "stuck on a large SysEx");
   g.max_size    = 16384;

   /* Round the ring a few times. */
   for (i = 0; i < 100; i++)
   {
      unsigned size = 3 + i * 41;
      memset(g.send, i & 127, size);
      g.send_type = SPA_CONTROL_Midi;
      g.send_size = size;
      cycle();
      CHECK(take(d, got, sizeof(got), NULL) == size
            && got[0] == (i & 127) && got[size - 1] == (i & 127),
            "a message of %u bytes in", size);
   }

   memset(g.send, 1, 3);
   g.duration  = 480;
   g.send_size = 3;
   g.send_at   = 240;
   cycle();
   take(d, got, sizeof(got), NULL);
   cycle();
   g.send_size = 3;
   cycle();
   delta       = 0;
   take(d, got, sizeof(got), &delta);
   CHECK(delta == 20000, "%u us since the last message, not 20000", delta);

   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
   {
      memcpy(g.send, t[i].ump, t[i].words * 4);
      g.send_type = 4;
      g.send_size = t[i].words * 4;
      cycle();
      CHECK(take(d, got, sizeof(got), NULL) == t[i].size
            && !memcmp(got, t[i].want, t[i].size), "packet %u", i);
   }

   /* What was read stays good through a change of device; what was not
    * read goes with the last one. */
   g.send_type = SPA_CONTROL_Midi;
   memset(g.send, 7, 3);
   g.send_size = 3;
   cycle();
   g.send_size = 3;
   cycle();
   ev.data      = got;
   ev.data_size = 4096;
   CHECK(midi_pipewire.read(d, &ev) && midi_pipewire.set_input(d, NULL)
         && ev.data[2] == 7, "the message read last");
   CHECK(!take(d, got, sizeof(got), NULL), "heard the last device");
   midi_pipewire.free(d);
}

static retro_atomic_int_t stop;
static void graph_thread(void *data)
{
   (void)data;
   while (!retro_atomic_load_acquire_int(&stop))
   {
      slock_lock(g.graph);
      if (!g.send_size)
      {
         g.send[0]   = 0x90;
         g.send_type = SPA_CONTROL_Midi;
         g.send_size = 3;
      }
      slock_unlock(g.graph);
      cycle();
   }
}
static void test_threads(void)
{
   unsigned i, sent = 0;
   static uint8_t got[65536];
   sthread_t *t;
   void *d  = midi_pipewire.init("Keys:out", "Synth:Port 1");
   settle();
   g.nheard = 0;
   retro_atomic_int_init(&stop, 0);
   t        = sthread_create(graph_thread, NULL);
   for (i = 0; i < 20000; i++)
   {
      sent += put(d, 0x90, 5, 1, 0);
      take(d, got, sizeof(got), NULL);
      if (i % 1000 == 999)
      {
         midi_pipewire.set_output(d, i & 1024 ? "Synth:Port 1" : "Synth:Port 10");
         settle();
         dispatch();
      }
   }
   midi_pipewire.free(d);
   retro_atomic_store_release_int(&stop, 1);
   sthread_join(t);
   CHECK(g.nheard >= sent, "%u of %u notes heard", g.nheard, sent);
}

int main(void)
{
   struct midi_device_names out = {0};

   g.graph    = slock_new();
   g.duration = 1024;
   g.max_size = 16384;
   retro_atomic_int_init(&g.signalled, 0);

   g.no_daemon = 1;
   CHECK(!midi_pipewire.get_avail_outputs(&out)
         && !midi_pipewire.init(NULL, "One"), "opened without a daemon");
   CHECK(!g.cores, "%d connections left without a daemon", g.cores);
   g.no_daemon = 0;

   test_devices();
   test_silence();
   test_time();
   test_sizes();
   test_replug();
   test_threads();

   CHECK(!g.cores && !g.links && !g.sources && !g.props,
         "left behind: %d connections, %d links, %d sources, %d properties",
         g.cores, g.links, g.sources, g.props);
   slock_free(g.graph);
   if (failures)
      return 1;
   puts("PASS");
   return 0;
}
