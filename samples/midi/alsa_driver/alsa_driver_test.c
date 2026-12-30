/* The ALSA sequencer driver over a stand-in for the sequencer's calls:
 * what is sent and received means the same on both sides, and choosing
 * another device leaves the last one, with its port and queue, behind.
 * Needs ALSA's headers and library, and no sequencer. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <alsa/asoundlib.h>

static unsigned failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; \
   printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static int ports, queues, next_id, refuse_connect, silenced;
static snd_seq_real_time_t t_now;
static snd_seq_event_t wire;
static int t_client, t_port;

#define snd_seq_open                    t_open
#define snd_seq_close(s)                (0)
#define snd_seq_client_id(s)            (77)
#define snd_seq_query_next_client(s, c) (t_client++ ? -1 : 0)
#define snd_seq_query_next_port(s, p)   (t_port++ < 2 ? 0 : -1)
#define snd_seq_client_info_set_client(c, v) (void)(c, t_client = 0)
#define snd_seq_client_info_get_client(c)    (20)
#define snd_seq_port_info_set_client(p, v)   (void)(p)
#define snd_seq_port_info_set_port(p, v)     (void)(t_port = 0)
#define snd_seq_port_info_get_port(p)        (t_port)
#define snd_seq_port_info_get_capability(p)  (~0u)
#define snd_seq_port_info_get_type(p)        (~0u)
#define snd_seq_port_info_get_name(p)        (t_port == 1 ? "One" : "Two")
#define snd_seq_create_simple_port(s, n, c, t) (ports++, ++next_id)
#define snd_seq_delete_simple_port(s, p)     (--ports)
#define snd_seq_subscribe_port(s, p)         (refuse_connect ? -1 : 0)
#define snd_seq_connect_to(s, a, b, c)       (refuse_connect ? -1 : 0)
#define snd_seq_alloc_queue(s)               (queues++, ++next_id)
#define snd_seq_free_queue(s, q)             (--queues)
#undef  snd_seq_start_queue
#undef  snd_seq_stop_queue
#define snd_seq_start_queue(s, q, e)         (0)
#define snd_seq_stop_queue(s, q, e)          (0)
#define snd_seq_event_output(s, e)           (wire = *(e), 0)
#define snd_seq_event_input(s, e)            (*(e) = &wire, 1)
#define snd_seq_free_event(e)                (0)
#define snd_seq_drain_output(s)              (0)
#define snd_seq_drop_output(s)               (0)
#define snd_seq_set_output_buffer_size(s, n) (0)
#define snd_seq_set_client_pool_output(s, n) (0)
#define snd_seq_event_output_direct(s, e) \
   (silenced += (e)->type == SND_SEQ_EVENT_CONTROLLER \
      && (e)->data.control.param == 120 && ports > 0)
#define snd_seq_get_queue_status(s, q, t)    (0)
#define snd_seq_queue_status_get_real_time(t) (&t_now)

static int t_open(snd_seq_t **s, const char *n, int a, int b)
{
   (void)n; (void)a; (void)b;
   *s = (snd_seq_t*)&wire;
   return 0;
}

#include "../../../midi/drivers/alsa_midi.c"

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }
bool midi_device_names_append(struct midi_device_names *names, const char *name)
{
   (void)names;
   (void)name;
   return true;
}

int main(void)
{
   static const uint8_t sent[][3] = {
      { 0x81, 60, 64 }, { 0x92, 61, 100 }, { 0xA3, 62, 30 }, { 0xB4, 7, 99 },
      { 0xC5, 12, 0 }, { 0xD6, 33, 0 },
      { 0xE7, 0, 0 }, { 0xE7, 0, 64 }, { 0xE7, 127, 127 }, { 0xE7, 5, 40 }
   };
   static uint8_t big[64];
   uint8_t data[32];
   int old_port, old_queue;
   unsigned i;
   midi_event_t ev;
   alsa_midi_t *d = (alsa_midi_t*)midi_alsa.init("One", "One");

   CHECK(d && ports == 2 && queues == 1, "%d ports, %d queues", ports, queues);
   if (!d)
      return 1;

   for (i = 0; i < sizeof(sent) / sizeof(sent[0]); i++)
   {
      size_t size = (sent[i][0] >> 5) == 6 ? 2 : 3;
      memcpy(data, sent[i], 3);
      ev.data       = data;
      ev.data_size  = size;
      ev.delta_time = 0;
      CHECK(midi_alsa.write(d, &ev), "message %u not sent", i);
      memset(data, 0xEE, sizeof(data));
      ev.data_size  = sizeof(data);
      CHECK(midi_alsa.read(d, &ev) && ev.data_size == size
            && !memcmp(data, sent[i], size),
            "%02X %u %u came back as %02X %u %u", sent[i][0], sent[i][1],
            sent[i][2], data[0], data[1], data[2]);
   }

   snd_seq_ev_set_sysex(&wire, sizeof(big), big);
   ev.data_size = sizeof(data);
   CHECK(!midi_alsa.read(d, &ev), "a SysEx larger than its buffer was read");

   /* The time between events is kept to, after a pause too, and while the
    * core runs far ahead nothing is put off further. */
   {
      static const struct { unsigned now_ms, delta_ms, want_ms; } step[] = {
         { 1000, 0, 1000 }, { 1016, 10, 1016 }, { 1020, 20, 1036 },
         { 9000, 5, 9000 }, { 9001, 200, 9200 }, { 9002, 50, 9200 },
         { 9003, 50, 9200 }, { 9200, 10, 9210 }
      };
      for (i = 0; i < sizeof(step) / sizeof(step[0]); i++)
      {
         unsigned at;
         midi_alsa.flush(d);
         t_now.tv_sec  = step[i].now_ms / 1000;
         t_now.tv_nsec = step[i].now_ms % 1000 * 1000000;
         memcpy(data, sent[1], 3);
         ev.data       = data;
         ev.data_size  = 3;
         ev.delta_time = step[i].delta_ms * 1000;
         midi_alsa.write(d, &ev);
         at = wire.time.time.tv_sec * 1000 + wire.time.time.tv_nsec / 1000000;
         CHECK(at == step[i].want_ms, "step %u at %u ms, not %u", i, at,
               step[i].want_ms);
      }
   }

   old_port  = d->out_src.port;
   old_queue = d->out_queue;
   CHECK(midi_alsa.set_input(d, "Two") && midi_alsa.set_output(d, "Two"),
         "the other device");
   CHECK(ports == 2 && queues == 1, "%d ports, %d queues after a change",
         ports, queues);
   CHECK(silenced == 16, "%d channels silenced on the last device", silenced);
   CHECK(d->out_src.port != old_port && d->out_queue != old_queue
         && d->out.port == 2 && d->in.port == 2, "still on the last device");

   refuse_connect = 1;
   old_port       = d->out_src.port;
   CHECK(!midi_alsa.set_input(d, "One") && !midi_alsa.set_output(d, "One")
         && ports == 2 && queues == 1 && d->out_src.port == old_port
         && d->in.port == 2, "a device that refuses took the last one along");

   CHECK(midi_alsa.set_input(d, NULL) && midi_alsa.set_output(d, NULL)
         && !ports && !queues, "%d ports, %d queues when off", ports, queues);
   midi_alsa.free(d);

   if (failures)
      return 1;
   puts("PASS");
   return 0;
}
