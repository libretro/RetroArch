/* The core for the frontend-overhead harness: the cheapest thing a
 * real core does every frame, and nothing else. One 320x240 RGB565
 * frame, one 735-frame stereo audio batch (NTSC at 44.1 kHz), one
 * input poll, one input read. Every other cost in the run is the
 * frontend's.
 *
 * For the input lanes the harness switches it to measuring: each frame
 * it times its own input_poll and a set number of input_state queries
 * spread over the joypad buttons of the ports it is told to read - the
 * frontend's input cost as a core sees it, from the core's side of the
 * libretro calls. */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#ifndef _WIN32
#include <pthread.h>
#include <sys/mman.h>
#endif
#include <libretro.h>

#include "harness_core_entries.h"

#define W 320
#define H 240
#define AUDIO_FRAMES 735

static retro_video_refresh_t       video_cb;
static retro_audio_sample_t        sample_cb;
static retro_audio_sample_batch_t  audio_cb;
static retro_input_poll_t          poll_cb;
static retro_input_state_t         state_cb;
static retro_environment_t         environ_cb;
static uint16_t frame[W * H];
static int16_t  audio[AUDIO_FRAMES * 2];
/* retro_run's count, read through dlsym in each console's image */
unsigned harness_runs;
/* HARNESS_CORE_SESSION: retro_run's frame, from this buffer, and its
 * audio; the frame-time callback's calls and last delta */
#define SESSION_W 64
#define SESSION_H 64
#define SESSION_AUDIO_FRAMES 2
static int session_mode;
uint16_t harness_frame[SESSION_W * SESSION_H];
unsigned harness_frame_time_calls;
retro_usec_t harness_frame_time_last;
unsigned harness_buffer_status_calls;
/* retro_reset's calls, each sending as retro_run does; set by the
 * harness: the run on which retro_run asks for SHUTDOWN (0: none) */
unsigned harness_resets;
unsigned harness_shutdown_at;
/* set by the harness: retro_run sends its frame from a mapping that
 * retro_reset replaces and makes unreadable, as a core may free its
 * frame buffer there, and the run after a reset sends a dupe; the dupes
 * sent */
int harness_reset_unmaps;
unsigned harness_reset_dupes;
static uint16_t *harness_mapped_frame;
static uint16_t *harness_retired_frame;
static int harness_dupe_next;
/* retro_unserialize's calls. With HARNESS_CORE_SESSION a state holds "HSTA",
 * the client id and harness_runs; only the console that saved it takes
 * it back. */
unsigned harness_unserialized;
/* The batch callback last set: rewind's audio swap rebinds it */
retro_audio_sample_batch_t harness_audio_batch;
/* HARNESS_CORE_SESSION: the path retro_load_game was given, and what
 * GET_SAVE_DIRECTORY and GET_INPUT_MAX_USERS answered there */
char harness_game_path[256];
bool harness_save_dir_ok;
char harness_save_dir[256];
unsigned harness_max_users;
/* HARNESS_CORE_SAVE_API: bit 0, GET_SAVE_FRONTEND_INTERFACE was answered at
 * load; bit 1, a SET_SAVE_INTERFACE that takes the save RAM over was */
unsigned harness_save_api = ~0u;
/* HARNESS_CORE_BIG: given b.bin, the max is 400x300, as for a core whose
 * max depends on its content */
static int session_big;
/* HARNESS_CORE_SESSION: what retro_run read of port 0, and the keyboard
 * callback's calls */
int16_t harness_last_b;
int16_t harness_last_a;
int16_t harness_last_key;
int16_t harness_last_offscreen;
unsigned harness_key_calls;
/* set by the harness: retro_run asks for rumble on port 1, past the
 * session's one port, and keeps the answer */
int harness_rumble_past;
bool harness_rumble_past_answer;
/* set by the harness: retro_run starts a thread that makes its frame,
 * a batch, a read of port 0's B, a log line, a rumble and a sensor read,
 * and joins it */
int harness_thread_calls;
uint16_t harness_thread_frame[SESSION_W * SESSION_H];
int16_t harness_thread_b;
/* HARNESS_CORE_SESSION: the netpacket link. start's client id and send
 * function; set by the harness: where retro_run sends (-1: nowhere), a
 * poll after it, where a thread it starts and joins sends (-1: none), a
 * reply from receive to the sender, and the size of one packet sent from
 * the next receive. What receive saw: its calls, the last sender, calls
 * made inside this image's own send, packets out of sequence or with the
 * wrong sender or bytes, and the large packets and the last one's size. */
uint16_t harness_client_id = 0xffff;
retro_netpacket_send_t harness_send_fn;
int harness_send_to = -1;
int harness_poll_in_run;
int harness_thread_send_to = -1;
int harness_reply;
size_t harness_big_send;
unsigned harness_recv_count;
uint16_t harness_recv_from = 0xffff;
unsigned harness_reentered;
unsigned harness_recv_bad;
unsigned harness_recv_big;
size_t harness_recv_big_len;
int harness_wait_reply_in_run;
unsigned harness_wait_expect;
unsigned harness_wait_cap;
unsigned harness_wait_polls;
unsigned harness_wait_timed_out;
unsigned harness_empty_polls;
int harness_poll_in_recv;
static unsigned harness_wait_seen_recv;
static retro_netpacket_poll_receive_t harness_poll_fn;
static unsigned harness_in_send;
/* the buffer of the last send and of the last receive: the same when a
 * packet is taken on the sender's buffer */
uintptr_t harness_sent_buf;
uintptr_t harness_recv_buf;
/* {sender, sequence, broadcast}: a sequence per receiver and one for
 * broadcasts, so a receiver sees each of a sender's streams gapless */
#define HARNESS_LINK_IDS 8
static uint32_t harness_seq_to[HARNESS_LINK_IDS];
static uint32_t harness_seq_all;
static uint32_t harness_seq_expect[2][HARNESS_LINK_IDS];
static uint8_t  harness_big[80 * 1024];
/* HARNESS_CORE_LINK=attach or late: the messages received */
unsigned harness_link_received;
static struct retro_link_interface harness_link;
static retro_link_port_t *harness_link_port;
static uint64_t harness_link_tick;
static int harness_link_attach;
/* the frame port 0 attaches in */
static uint64_t harness_link_late;
/* "order": b.bin's and c.bin's list, port 0 of max_ports 2 */
static struct retro_link_port_info harness_link_info;
static const struct retro_link_port_info *harness_link_list[2];
/* set by the harness: the next retro_run sends SET_SYSTEM_AV_INFO with
 * base and max at grow (W x H when only grow_rate is set) at grow_rate
 * Hz (else 44100), or SET_GEOMETRY with base at geom, and clears them */
unsigned harness_grow_w;
unsigned harness_grow_h;
unsigned harness_grow_rate;
unsigned harness_geom_w;
unsigned harness_geom_h;
/* HARNESS_CORE_SRAM: save RAM that the first retro_runs change, for
 * autosave, which waits for it to settle */
#define SRAM_RUNS 8
static int     sram_mode;
static uint8_t sram[64];
/* HARNESS_CORE_SESSION without it: save RAM holding the client id and
 * harness_runs, zeroed at unload, and what it held before the first run */
static uint8_t session_sram[8];
uint8_t harness_sram_loaded[8];

/* Logged first by each entry point in instance mode. */
#define HARNESS_ENTRY_FMT(name) "harness entry: " #name "\n",
const char *const harness_core_entry_fmt[HARNESS_ENTRY_COUNT] = {
   HARNESS_CORE_ENTRIES(HARNESS_ENTRY_FMT)
};
#undef HARNESS_ENTRY_FMT
static retro_log_printf_t entry_log;

static void log_entry(enum harness_core_entry entry)
{
   if (entry_log)
      entry_log(RETRO_LOG_DEBUG, harness_core_entry_fmt[entry]);
}

/* Callbacks the frontend calls outside the core's own entry points. */
static void RETRO_CALLCONV entry_frame_time(retro_usec_t usec)
{
   harness_frame_time_calls++;
   harness_frame_time_last = usec;
   log_entry(HARNESS_ENTRY_frame_time);
}

static void RETRO_CALLCONV entry_audio_buffer_status(bool active,
      unsigned occupancy, bool underrun_likely)
{
   (void)active;
   (void)occupancy;
   (void)underrun_likely;
   harness_buffer_status_calls++;
   log_entry(HARNESS_ENTRY_audio_buffer_status);
}

static bool RETRO_CALLCONV entry_options_update_display(void)
{
   log_entry(HARNESS_ENTRY_options_update_display);
   return false;
}

static void RETRO_CALLCONV entry_keyboard(bool down, unsigned keycode,
      uint32_t character, uint16_t key_modifiers)
{
   (void)down;
   (void)keycode;
   (void)character;
   (void)key_modifiers;
   harness_key_calls++;
   log_entry(HARNESS_ENTRY_keyboard);
}

static unsigned RETRO_CALLCONV entry_disk_get_num_images(void)
{
   log_entry(HARNESS_ENTRY_disk_get_num_images);
   return 1;
}

static unsigned RETRO_CALLCONV entry_disk_get_image_index(void)
{
   log_entry(HARNESS_ENTRY_disk_get_image_index);
   return 0;
}

/* While set_state has the audio callback on, retro_run writes no
 * audio, as a callback core does. The callback's first call after each
 * enable writes one batch; later calls write nothing, so the audio
 * thread waits between them instead of calling again at once. */
static int audio_cb_enabled;
static int audio_cb_fresh;
static int audio_cb_wanted;

static void RETRO_CALLCONV entry_audio_callback(void)
{
   if (!audio_cb_fresh)
      return;
   audio_cb_fresh = 0;
   log_entry(HARNESS_ENTRY_audio_callback);
   audio_cb(audio, AUDIO_FRAMES);
}

static void RETRO_CALLCONV entry_audio_set_state(bool enabled)
{
   log_entry(HARNESS_ENTRY_audio_set_state);
   audio_cb_enabled = enabled;
   audio_cb_fresh   = enabled;
}

static void harness_send(const void *buf, size_t len, uint16_t to)
{
   harness_in_send++;
   harness_sent_buf = (uintptr_t)buf;
   harness_send_fn(RETRO_NETPACKET_RELIABLE, buf, len, to);
   harness_in_send--;
}

static void harness_send_seq_to(uint16_t to)
{
   uint32_t msg[3];
   msg[0] = harness_client_id;
   msg[2] = to == RETRO_NETPACKET_BROADCAST;
   if (msg[2])
      msg[1] = harness_seq_all++;
   else
      msg[1] = to < HARNESS_LINK_IDS ? harness_seq_to[to]++ : 0;
   harness_send(msg, sizeof(msg), to);
}

static void RETRO_CALLCONV entry_netpacket_start(uint16_t client_id,
      retro_netpacket_send_t send_fn,
      retro_netpacket_poll_receive_t poll_receive_fn)
{
   harness_client_id = client_id;
   harness_send_fn   = send_fn;
   harness_poll_fn   = poll_receive_fn;
}

static void RETRO_CALLCONV entry_netpacket_receive(const void *buf,
      size_t len, uint16_t client_id)
{
   uint32_t msg[3];
   log_entry(HARNESS_ENTRY_netpacket_receive);
   harness_recv_count++;
   harness_recv_from = client_id;
   harness_recv_buf  = (uintptr_t)buf;
   if (harness_in_send)
      harness_reentered++;
   if (len == sizeof(msg) && client_id < HARNESS_LINK_IDS)
   {
      uint32_t *expect;
      memcpy(msg, buf, sizeof(msg));
      expect = &harness_seq_expect[msg[2] ? 1 : 0][client_id];
      if (msg[0] != client_id || msg[1] != *expect)
         harness_recv_bad++;
      *expect = msg[1] + 1;
   }
   else if (   len > sizeof(msg) && len <= sizeof(harness_big)
            && !memcmp(buf, harness_big, len))
   {
      harness_recv_big++;
      harness_recv_big_len = len;
   }
   else
      harness_recv_bad++;
   if (harness_poll_in_recv && harness_poll_fn)
      harness_poll_fn();
   if (!harness_send_fn)
      return;
   if (harness_big_send)
   {
      size_t n = harness_big_send < sizeof(harness_big)
         ? harness_big_send : sizeof(harness_big);
      harness_big_send = 0;
      harness_send(harness_big, n, client_id);
   }
   if (harness_reply)
      harness_send_seq_to(client_id);
}

static void RETRO_CALLCONV entry_netpacket_stop(void)
{
   log_entry(HARNESS_ENTRY_netpacket_stop);
   harness_send_fn           = NULL;
   harness_poll_fn           = NULL;
   harness_wait_seen_recv    = 0;
   harness_wait_reply_in_run = 0;
   harness_wait_expect       = 0;
   harness_wait_cap          = 0;
   harness_empty_polls       = 0;
   harness_poll_in_recv      = 0;
}

#ifndef _WIN32
/* A thread of the core's own sends while retro_run waits for it */
static void *harness_thread_send(void *arg)
{
   (void)arg;
   harness_send_seq_to((uint16_t)harness_thread_send_to);
   return NULL;
}
#endif

/* HARNESS_SESSION_REFUSE=k: console k is refused */
static bool RETRO_CALLCONV entry_netpacket_connected(uint16_t client_id)
{
   const char *refuse = getenv("HARNESS_SESSION_REFUSE");
   return !refuse || (unsigned)atoi(refuse) != client_id;
}

/* The frames this instance has run, kept in its state so that an
 * instance given another's state carries on from that count. In
 * MUST_INITIALIZE mode no state goes in or out before this instance's
 * first retro_run(). */
static unsigned long frame_number;
static int           must_initialize;
/* An instance loaded while HARNESS_CORE_REFUSE_STATES is set refuses
 * every state it is given. */
static int           refuse_states;
/* No states: size 0 and none goes in or out, as from a core that
 * cannot save one. */
static int           no_states;

/* input measurement, driven by harness_core_input_measure() */
static unsigned           in_queries;     /* 0: the one read of normal mode */
static unsigned           in_ports = 1;
static unsigned long long in_poll_ns;
static unsigned long long in_first_ns;    /* the frame's first query */
static unsigned long long in_state_ns;    /* the rest */
static unsigned long      in_frames;
static volatile int16_t   in_sink;

/* The run in which pad 1's B was first seen pressed, then released,
 * since the last harness_core_input_measure() (-1: not yet). */
static long in_press_run  = -1;
static long in_release_run = -1;
static int  in_b_last;

/* Set while the core is inside input_poll / input_state, so the
 * harness can count heap calls in those alone. */
volatile int harness_core_in_input;

/* A probe the harness may set. While measuring, retro_run() calls it at
 * four points - 0 on entry, 1 after input_poll, 2 after the frame's
 * first input_state, 3 before it returns - so the harness can tell
 * where in the frame the frontend polled. Kept out of the timings. */
static void (*in_probe)(int point);
void harness_core_set_probe(void (*probe)(int point)) { in_probe = probe; }

/* Trace: what the core sees of pad 1 each frame. @mode 1 reads the
 * sixteen buttons one by one, the way older cores do; 2 reads them as
 * one bitmask; 0 stops. With @analog the two sticks are read too. */
static int      trace_mode;
static int      trace_analog;
static unsigned trace_buttons;
static int      trace_axes[4];

void harness_core_trace(int mode, int analog)
{
   trace_mode   = mode;
   trace_analog = analog;
}

/* What the last frame saw. */
void harness_core_trace_last(unsigned *buttons, int *axes)
{
   *buttons = trace_buttons;
   memcpy(axes, trace_axes, sizeof(trace_axes));
}

/* A core that runs on to a point it can be saved at reads its pads
 * from retro_serialize and not from retro_run: with @on, pad 1's
 * buttons are polled and read one by one there, and the frame reads
 * nothing. */
static int      serialize_reads;
static unsigned serialize_buttons;

void harness_core_serialize_reads(int on)
{
   serialize_reads   = on;
   serialize_buttons = 0;
}

/* The buttons the states written since the last call saw down. */
unsigned harness_core_serialize_seen(void)
{
   unsigned seen     = serialize_buttons;
   serialize_buttons = 0;
   return seen;
}

/* Rumble: @calls set_rumble_state calls a frame on port 0's strong
 * motor, the last with strength @calls * 100, and one on the weak
 * motor with strength 50. 0 stops. */
static struct retro_rumble_interface rumble;
static unsigned      rumble_calls;
static unsigned long rumble_made;
static unsigned long rumble_true;

/* asked for in instance mode */
static struct retro_sensor_interface sensor;
static struct retro_led_interface    led;
/* read by the instance lane, by name, in each image */
struct retro_perf_counter harness_perf_counter = { "harness_perf" };
struct retro_perf_counter harness_perf_counter_late = { "harness_perf_late" };
bool harness_camera_given;
bool harness_location_given;

void RETRO_CALLCONV harness_camera_initialized(void) { }
void RETRO_CALLCONV harness_camera_deinitialized(void) { }
void RETRO_CALLCONV harness_location_initialized(void) { }
void RETRO_CALLCONV harness_location_deinitialized(void) { }

/* A counter registered after init, as a core does on first use. */
void harness_core_perf_register_late(void)
{
   struct retro_perf_callback perf;
   if (     environ_cb
         && environ_cb(RETRO_ENVIRONMENT_GET_PERF_INTERFACE, &perf))
      perf.perf_register(&harness_perf_counter_late);
}

void harness_core_rumble(unsigned calls)
{
   rumble_calls = calls;
   rumble_made  = 0;
   rumble_true  = 0;
}

/* The calls made since harness_core_rumble(), and how many of them the
 * frontend answered true. */
void harness_core_rumble_stats(unsigned long *made, unsigned long *answered_true)
{
   *made          = rumble_made;
   *answered_true = rumble_true;
}

static unsigned long long now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (unsigned long long)ts.tv_sec * 1000000000ULL + (unsigned long long)ts.tv_nsec;
}

/* Start measuring: @queries input_state calls a frame over @ports
 * ports (0 queries goes back to the normal single read), counters
 * cleared. */
void harness_core_input_measure(unsigned queries, unsigned ports)
{
   in_queries  = queries;
   in_ports    = ports ? ports : 1;
   in_press_run   = -1;
   in_release_run = -1;
   in_b_last      = 0;
   in_poll_ns  = 0;
   in_first_ns = 0;
   in_state_ns = 0;
   in_frames   = 0;
}

/* The runs so far, and the runs in which pad 1's B changed since the
 * last harness_core_input_measure(). */
long harness_core_runs(void) { return (long)harness_runs; }
void harness_core_input_edges(long *press_run, long *release_run)
{
   *press_run   = in_press_run;
   *release_run = in_release_run;
}

long harness_core_frame_number(void) { return (long)frame_number; }

/* MUST_INITIALIZE mode on or off. An instance loaded while
 * HARNESS_CORE_MUST_INITIALIZE is set starts in it. */
void harness_core_must_initialize(int on)
{
   uint64_t quirks = on ? RETRO_SERIALIZATION_QUIRK_MUST_INITIALIZE : 0;
   must_initialize = on;
   if (environ_cb)
      environ_cb(RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS, &quirks);
}

void harness_core_no_states(int on) { no_states = on; }

/* Asked for by the harness after its rewind steps: a core with an
 * audio callback gets no rewind. Registered from inside retro_run, as a
 * core calls its environment. */
void harness_core_audio_callback(void) { audio_cb_wanted = 1; }

/* What was measured since: frames, and nanoseconds in input_poll, in
 * each frame's first input_state call (which carries the poll when the
 * frontend polls late, its default), and in the other calls. */
void harness_core_input_stats(unsigned long *frames,
      unsigned long long *poll_ns, unsigned long long *first_ns,
      unsigned long long *state_ns)
{
   *frames   = in_frames;
   *poll_ns  = in_poll_ns;
   *first_ns = in_first_ns;
   *state_ns = in_state_ns;
}

void retro_set_environment(retro_environment_t cb)
{
   /* two controller ports, so the frontend tells the core what is
    * plugged into each */
   static const struct retro_controller_description pads[] = {
      { "RetroPad", RETRO_DEVICE_JOYPAD }
   };
   static const struct retro_controller_info ports[] = {
      { pads, 1 }, { pads, 1 }, { NULL, 0 }
   };
   /* a session console's port count is its controller info's */
   static const struct retro_controller_info session_ports[] = {
      { pads, 1 }, { NULL, 0 }
   };
   bool no_content = true;
   bool session    = getenv("HARNESS_CORE_SESSION") != NULL;
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_RGB565;
   environ_cb   = cb;
   sram_mode    = getenv("HARNESS_CORE_SRAM") != NULL;
   session_mode = session;
   if (getenv("HARNESS_CORE_INSTANCE") || session)
   {
      struct retro_log_callback log;
      if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
         entry_log = log.log;
      log_entry(HARNESS_ENTRY_set_environment);
   }
   if (getenv("HARNESS_CORE_INSTANCE"))
   {
      /* update-display is called only for a core with options */
      static const struct retro_variable vars[] = {
         { "harness_option", "Harness option; on|off" },
         { NULL, NULL }
      };
      struct retro_core_options_update_display_callback update_display;
      update_display.callback = entry_options_update_display;
      cb(RETRO_ENVIRONMENT_SET_VARIABLES, (void*)vars);
      cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK,
            &update_display);
   }
   if (session)
   {
      /* "bin" in memory though the core wants paths: each console's
       * ROM takes it as console 0's does */
      static const struct retro_system_content_info_override bin[] = {
         { "bin", false, false },
         { NULL, false, false }
      };
      cb(RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE, (void*)bin);
   }
   cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_content);
   cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO,
         (void*)(session ? session_ports : ports));
}
void retro_set_video_refresh(retro_video_refresh_t cb)
{
   log_entry(HARNESS_ENTRY_set_video_refresh);
   video_cb = cb;
}
void retro_set_audio_sample(retro_audio_sample_t cb)
{
   log_entry(HARNESS_ENTRY_set_audio_sample);
   sample_cb = cb;
}
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb)
{
   log_entry(HARNESS_ENTRY_set_audio_sample_batch);
   audio_cb            = cb;
   harness_audio_batch = cb;
}
retro_input_poll_t harness_poll_cb;
void retro_set_input_poll(retro_input_poll_t cb)
{
   log_entry(HARNESS_ENTRY_set_input_poll);
   poll_cb         = cb;
   harness_poll_cb = cb;
}
/* what the frontend gave, for the session lanes */
retro_input_state_t harness_state_cb;
void retro_set_input_state(retro_input_state_t cb)
{
   log_entry(HARNESS_ENTRY_set_input_state);
   state_cb         = cb;
   harness_state_cb = cb;
}
void retro_init(void)
{
   log_entry(HARNESS_ENTRY_init);
   if (environ_cb)
      environ_cb(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE, &rumble);
   if (environ_cb && session_mode)
   {
      struct retro_netpacket_callback link;
      size_t i;
      for (i = 0; i < sizeof(harness_big); i++)
         harness_big[i] = (uint8_t)(i * 7 + 1);
      memset(&link, 0, sizeof(link));
      link.start     = entry_netpacket_start;
      link.receive   = entry_netpacket_receive;
      link.stop      = entry_netpacket_stop;
      link.connected = entry_netpacket_connected;
      environ_cb(RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE, &link);
   }
   /* HARNESS_CORE_LINK: the link asked for too, no port declared;
    * "probe": asked with no interface, then with version 0; "attach":
    * harness_link_frame each frame; "late": so too, b.bin's port 0
    * attached five frames on; "order": so too, a.bin's port 0 attached
    * five frames on, b.bin and c.bin listing it of max_ports 2 */
   if (environ_cb && getenv("HARNESS_CORE_LINK"))
   {
      memset(&harness_link, 0, sizeof(harness_link));
      harness_link_port   = NULL;
      harness_link_tick   = 0;
      harness_link_late   = 0;
      harness_link_attach =    !strcmp(getenv("HARNESS_CORE_LINK"), "attach")
                            || !strcmp(getenv("HARNESS_CORE_LINK"), "late")
                            || !strcmp(getenv("HARNESS_CORE_LINK"), "order");
      if (!strcmp(getenv("HARNESS_CORE_LINK"), "probe"))
         environ_cb(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, NULL);
      else
         harness_link.interface_version = RETRO_LINK_INTERFACE_VERSION;
      if (!environ_cb(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &harness_link))
         harness_link_attach = 0;
   }
   if (environ_cb && entry_log)
   {
      struct retro_perf_callback perf;
      struct retro_camera_callback cam;
      struct retro_location_callback loc;
      environ_cb(RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE, &sensor);
      environ_cb(RETRO_ENVIRONMENT_GET_LED_INTERFACE, &led);
      if (environ_cb(RETRO_ENVIRONMENT_GET_PERF_INTERFACE, &perf))
         perf.perf_register(&harness_perf_counter);
      /* caps 0: no camera driver starts */
      cam.caps                  = 0;
      cam.width                 = 0;
      cam.height                = 0;
      cam.start                 = NULL;
      cam.stop                  = NULL;
      cam.frame_raw_framebuffer = NULL;
      cam.frame_opengl_texture  = NULL;
      cam.initialized           = harness_camera_initialized;
      cam.deinitialized         = harness_camera_deinitialized;
      cam.frame_planar          = NULL;
      harness_camera_given      = environ_cb(
            RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE, &cam);
      loc.start                 = NULL;
      loc.stop                  = NULL;
      loc.get_position          = NULL;
      loc.set_interval          = NULL;
      loc.initialized           = harness_location_initialized;
      loc.deinitialized         = harness_location_deinitialized;
      harness_location_given = environ_cb(
            RETRO_ENVIRONMENT_GET_LOCATION_INTERFACE, &loc);
   }
}
void retro_deinit(void) { log_entry(HARNESS_ENTRY_deinit); }

/* For the lane that closes content with a remap in use: the first
 * port's buttons are described, as a core describes them. */
void harness_core_describe(void)
{
   static const struct retro_input_descriptor desc[] = {
      { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,  "Jump" },
      { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,  "Fire" },
      { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L,  "Strafe Left" },
      { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "Previous Weapon" },
      { 0, 0, 0, 0, NULL }
   };
   if (environ_cb)
      environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void*)desc);
}
unsigned retro_api_version(void) { return RETRO_API_VERSION; }
void retro_get_system_info(struct retro_system_info *info)
{
   log_entry(HARNESS_ENTRY_get_system_info);
   memset(info, 0, sizeof(*info));
   info->library_name     = "frontend_overhead_harness";
   info->library_version  = "1";
   info->valid_extensions = "";
   info->need_fullpath    = getenv("HARNESS_CORE_SESSION") != NULL;
}
void retro_get_system_av_info(struct retro_system_av_info *info)
{
   log_entry(HARNESS_ENTRY_get_system_av_info);
   memset(info, 0, sizeof(*info));
   info->timing.fps            = 60.0;
   info->timing.sample_rate    = 44100.0;
   info->geometry.base_width   = W;
   info->geometry.base_height  = H;
   info->geometry.max_width    = session_big ? 400 : W;
   info->geometry.max_height   = session_big ? 300 : H;
   info->geometry.aspect_ratio = 4.0f / 3.0f;
}
/* The device the frontend last gave each port, how often it has given
 * one, and how often it did so from inside retro_run(). */
static unsigned port_device[8];
static long     port_device_calls, port_device_calls_in_run;
/* inside retro_run: for the frontend to find no run under way between
 * iterations */
int harness_in_run;

void retro_set_controller_port_device(unsigned port, unsigned device)
{
   log_entry(HARNESS_ENTRY_set_controller_port_device);
   if (port < 8)
      port_device[port] = device;
   port_device_calls++;
   if (harness_in_run)
      port_device_calls_in_run++;
}

void harness_core_port_device(unsigned port, unsigned *device,
      long *calls, long *calls_in_run)
{
   *device       = (port < 8) ? port_device[port] : 0;
   *calls        = port_device_calls;
   *calls_in_run = port_device_calls_in_run;
}
#ifndef _WIN32
/* The old frame made unreadable, as freed, and kept mapped until the
 * next remap so no console's new frame takes its address */
static int harness_remap_frame(void)
{
   void *next = mmap(NULL, sizeof(harness_frame), PROT_READ | PROT_WRITE,
         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
   if (next == MAP_FAILED)
      return 0;
   if (harness_retired_frame)
      munmap(harness_retired_frame, sizeof(harness_frame));
   if (harness_mapped_frame)
      mprotect(harness_mapped_frame, sizeof(harness_frame), PROT_NONE);
   harness_retired_frame = harness_mapped_frame;
   harness_mapped_frame  = (uint16_t*)next;
   return 1;
}
#endif

void retro_reset(void)
{
   log_entry(HARNESS_ENTRY_reset);
   harness_resets++;
   if (session_mode && harness_send_fn && harness_send_to >= 0)
      harness_send_seq_to((uint16_t)harness_send_to);
#ifndef _WIN32
   if (session_mode && harness_reset_unmaps && harness_remap_frame())
      harness_dupe_next = 1;
#endif
}

#ifndef _WIN32
/* A thread of the core's own, calling back as its retro_run would */
static void *harness_thread_call(void *arg)
{
   struct retro_log_callback log;
   (void)arg;
   video_cb(harness_thread_frame, SESSION_W, SESSION_H, SESSION_W * 2);
   audio_cb(audio, 4);
   harness_thread_b = state_cb(0, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_B);
   log.log = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log) && log.log)
      log.log(RETRO_LOG_INFO, "harness thread log line\n");
   if (rumble.set_rumble_state)
      rumble.set_rumble_state(0, RETRO_RUMBLE_STRONG, 0x4000);
   if (sensor.get_sensor_input)
      sensor.get_sensor_input(0, RETRO_SENSOR_ACCELEROMETER_X);
   return NULL;
}
#endif

static void harness_link_take(void)
{
   while (harness_link.recv_msg(harness_link_port, NULL, NULL,
            NULL, NULL))
      harness_link_received++;
}

/* A tick a frame on port 0, attached in frame harness_link_late, where
 * the list is asked for again, still none. The frame-start advance
 * promises and asks for the frame's end, a message goes out stamped
 * there, then the frame-end publish. */
static void harness_link_frame(void)
{
   uint64_t t = harness_link_tick++;
   if (!harness_link_port)
   {
      if (     t < harness_link_late
            || !(harness_link_port = harness_link.attach(0, "harness", 60)))
         return;
      environ_cb(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &harness_link);
   }
   harness_link.advance(harness_link_port, t, t + 1, t + 1, NULL);
   harness_link_take();
   harness_link.send_msg(harness_link_port, t + 1, RETRO_LINK_BROADCAST,
         &t, sizeof(t));
   harness_link.advance(harness_link_port, t + 1, t + 1, t + 1, NULL);
   harness_link_take();
}

void retro_run(void)
{
   log_entry(HARNESS_ENTRY_run);
   /* One pixel changes per frame so nothing upstream can treat the
    * frame as a duplicate. */
   frame[harness_runs % (W * H)] ^= 0xffff;
   harness_frame[harness_runs % (SESSION_W * SESSION_H)] ^= 0xffff;
   if (sram_mode && harness_runs < SRAM_RUNS)
      sram[harness_runs % sizeof(sram)]++;
   harness_runs++;
   if (session_mode)
   {
      uint32_t id = harness_client_id;
      if (harness_runs == 1)
         memcpy(harness_sram_loaded, session_sram, sizeof(session_sram));
      memcpy(session_sram, &id, sizeof(id));
      memcpy(session_sram + 4, &harness_runs, sizeof(harness_runs));
      if (harness_shutdown_at && harness_runs == harness_shutdown_at)
         environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
   }
   if (harness_link_attach)
      harness_link_frame();
   frame_number++;
   harness_in_run = 1;
   if (serialize_reads)
   {
      /* the frame's read is retro_serialize's */
   }
   else if (trace_mode)
   {
      unsigned i;
      unsigned b = 0;
      poll_cb();
      if (trace_mode == 2)
         b = (unsigned)state_cb(0, RETRO_DEVICE_JOYPAD, 0,
               RETRO_DEVICE_ID_JOYPAD_MASK) & 0xffff;
      else
         for (i = 0; i < 16; i++)
            if (state_cb(0, RETRO_DEVICE_JOYPAD, 0, i))
               b |= 1u << i;
      trace_buttons = b;
      memset(trace_axes, 0, sizeof(trace_axes));
      if (trace_analog)
      {
         trace_axes[0] = state_cb(0, RETRO_DEVICE_ANALOG,
               RETRO_DEVICE_INDEX_ANALOG_LEFT,  RETRO_DEVICE_ID_ANALOG_X);
         trace_axes[1] = state_cb(0, RETRO_DEVICE_ANALOG,
               RETRO_DEVICE_INDEX_ANALOG_LEFT,  RETRO_DEVICE_ID_ANALOG_Y);
         trace_axes[2] = state_cb(0, RETRO_DEVICE_ANALOG,
               RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X);
         trace_axes[3] = state_cb(0, RETRO_DEVICE_ANALOG,
               RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y);
      }
   }
   else if (!in_queries)
   {
      poll_cb();
      if (session_mode)
      {
         harness_last_b         = state_cb(0, RETRO_DEVICE_JOYPAD, 0,
               RETRO_DEVICE_ID_JOYPAD_B);
         harness_last_a         = state_cb(0, RETRO_DEVICE_JOYPAD, 0,
               RETRO_DEVICE_ID_JOYPAD_A);
         harness_last_key       = state_cb(0, RETRO_DEVICE_KEYBOARD, 0,
               RETROK_a);
         harness_last_offscreen = state_cb(0, RETRO_DEVICE_POINTER, 0,
               RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN);
         if (harness_rumble_past && rumble.set_rumble_state)
            harness_rumble_past_answer = rumble.set_rumble_state(1,
                  RETRO_RUMBLE_STRONG, 0x4000);
      }
      else
         state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A);
   }
   else
   {
      unsigned q;
      int16_t  acc = 0;
      unsigned long long t0, t1, tf, t2;
      unsigned long long first_ns;
      if (in_probe)
         in_probe(0);
      harness_core_in_input = 1;
      t0 = now_ns();
      poll_cb();
      t1 = now_ns();
      if (in_probe)
      {
         unsigned long long t;
         in_probe(1);
         t   = now_ns();
         acc = state_cb(0, RETRO_DEVICE_JOYPAD, 0, 0);
         first_ns = now_ns() - t;
         in_probe(2);
         tf  = now_ns();
      }
      else
      {
         acc = state_cb(0, RETRO_DEVICE_JOYPAD, 0, 0);
         tf  = now_ns();
         first_ns = tf - t1;
      }
      /* pad 1's B (the first query): the run its edges arrive in */
      if (acc && !in_b_last && in_press_run < 0)
         in_press_run = (long)harness_runs;
      if (!acc && in_b_last && in_release_run < 0)
         in_release_run = (long)harness_runs;
      in_b_last = acc != 0;
      /* the way a core reads a pad: button by button, port by port */
      for (q = 1; q < in_queries; q++)
         acc |= state_cb(q % in_ports, RETRO_DEVICE_JOYPAD, 0,
               (q / in_ports) % 16);
      t2 = now_ns();
      harness_core_in_input = 0;
      in_sink      = acc;
      in_poll_ns  += t1 - t0;
      in_first_ns += first_ns;
      in_state_ns += t2 - tf;
      in_frames++;
      if (rumble_calls && rumble.set_rumble_state)
      {
         unsigned i;
         for (i = 1; i <= rumble_calls; i++)
         {
            rumble_made++;
            if (rumble.set_rumble_state(0, RETRO_RUMBLE_STRONG, (uint16_t)(i * 100)))
               rumble_true++;
         }
         rumble_made++;
         if (rumble.set_rumble_state(0, RETRO_RUMBLE_WEAK, 50))
            rumble_true++;
      }
      if (in_probe)
         in_probe(3);
   }
   if (audio_cb_wanted)
   {
      struct retro_audio_callback cb;
      cb.callback     = entry_audio_callback;
      cb.set_state    = entry_audio_set_state;
      audio_cb_wanted = 0;
      environ_cb(RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK, &cb);
   }
   /* for the instance lane's rumble, sensor and LED rows */
   if (entry_log)
   {
      if (rumble.set_rumble_state)
         rumble.set_rumble_state(0, RETRO_RUMBLE_WEAK, 0);
      if (sensor.set_sensor_state)
         sensor.set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_DISABLE, 0);
      if (sensor.get_sensor_input)
         sensor.get_sensor_input(0, RETRO_SENSOR_ACCELEROMETER_X);
      if (led.set_led_state)
         led.set_led_state(0, 0);
   }
   if (session_mode && (harness_grow_w || harness_grow_rate))
   {
      struct retro_system_av_info grow;
      memset(&grow, 0, sizeof(grow));
      grow.timing.fps            = 60.0;
      grow.timing.sample_rate    = harness_grow_rate
         ? (double)harness_grow_rate : 44100.0;
      grow.geometry.base_width   = harness_grow_w ? harness_grow_w : W;
      grow.geometry.base_height  = harness_grow_w ? harness_grow_h : H;
      grow.geometry.max_width    = grow.geometry.base_width;
      grow.geometry.max_height   = grow.geometry.base_height;
      grow.geometry.aspect_ratio = 4.0f / 3.0f;
      harness_grow_w             = 0;
      harness_grow_h             = 0;
      harness_grow_rate          = 0;
      environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &grow);
   }
   if (session_mode && harness_geom_w)
   {
      struct retro_game_geometry geom;
      memset(&geom, 0, sizeof(geom));
      geom.base_width   = harness_geom_w;
      geom.base_height  = harness_geom_h;
      geom.aspect_ratio = 4.0f / 3.0f;
      harness_geom_w    = 0;
      harness_geom_h    = 0;
      environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geom);
   }
   if (session_mode && harness_send_fn)
   {
#ifndef _WIN32
      pthread_t thread;
#endif
      if (harness_send_to >= 0)
         harness_send_seq_to((uint16_t)harness_send_to);
#ifndef _WIN32
      if (     harness_thread_send_to >= 0
            && !pthread_create(&thread, NULL, harness_thread_send, NULL))
         pthread_join(thread, NULL);
#endif
      harness_thread_send_to = -1;
      if (harness_poll_in_run && harness_poll_fn)
         harness_poll_fn();
      if (     harness_wait_reply_in_run
            && harness_recv_count != harness_wait_seen_recv)
      {
         harness_wait_seen_recv = harness_recv_count;
         harness_send_seq_to(harness_recv_from);
      }
      else
         harness_wait_seen_recv = harness_recv_count;
      if (harness_empty_polls && harness_poll_fn)
      {
         unsigned i;
         for (i = 0; i < harness_empty_polls; i++)
            harness_poll_fn();
      }
      if (harness_wait_expect > 0 && harness_poll_fn)
      {
         unsigned expect     = harness_wait_expect;
         unsigned cap        = harness_wait_cap;
         unsigned start_recv = harness_recv_count;
         unsigned polls      = 0;
         while (   (harness_recv_count - start_recv) < expect
                && polls < cap)
         {
            harness_poll_fn();
            polls++;
            harness_wait_polls++;
         }
         if ((harness_recv_count - start_recv) < expect)
            harness_wait_timed_out++;
      }
   }
#ifndef _WIN32
   /* the thread's frame is this run's; its batch follows the run's
    * samples */
   if (session_mode && harness_thread_calls)
   {
      pthread_t thread;
      audio_cb(audio, SESSION_AUDIO_FRAMES);
      sample_cb(0, 0);
      if (!pthread_create(&thread, NULL, harness_thread_call, NULL))
         pthread_join(thread, NULL);
      harness_in_run = 0;
      return;
   }
   if (session_mode && harness_reset_unmaps && harness_dupe_next)
   {
      harness_dupe_next = 0;
      harness_reset_dupes++;
      video_cb(NULL, SESSION_W, SESSION_H, SESSION_W * 2);
   }
   else if (   session_mode && harness_reset_unmaps
            && (harness_mapped_frame || harness_remap_frame()))
   {
      memcpy(harness_mapped_frame, harness_frame, sizeof(harness_frame));
      video_cb(harness_mapped_frame, SESSION_W, SESSION_H, SESSION_W * 2);
   }
   else
#endif
   if (session_mode)
      video_cb(harness_frame, SESSION_W, SESSION_H, SESSION_W * 2);
   else
      video_cb(frame, W, H, W * 2);
   if (!audio_cb_enabled)
   {
      audio_cb(audio, session_mode ? SESSION_AUDIO_FRAMES : AUDIO_FRAMES);
      /* for the instance lane's single-sample rows */
      if (entry_log)
         sample_cb(0, 0);
   }
   harness_in_run = 0;
}

/* As a core moved to the Save API asks: its save RAM as an item */
static void harness_core_save_api(void)
{
   static struct retro_save_segment seg;
   static struct retro_save_item item;
   struct retro_save_frontend_interface front;
   struct retro_save_interface iface;

   memset(&front, 0, sizeof(front));
   memset(&iface, 0, sizeof(iface));
   memset(&item, 0, sizeof(item));
   front.interface_version = RETRO_SAVE_INTERFACE_VERSION;
   seg.data                = session_sram;
   seg.size                = sizeof(session_sram);
   item.id                 = "srm";
   item.path               = "srm";
   item.storage            = RETRO_SAVE_STORAGE_FRONTEND_BUFFER;
   item.root               = RETRO_SAVE_ROOT_FRONTEND;
   item.segments           = &seg;
   item.num_segments       = 1;
   item.legacy_memory      = RETRO_MEMORY_SAVE_RAM;
   iface.interface_version = RETRO_SAVE_INTERFACE_VERSION;
   iface.num_items         = 1;
   iface.item_size         = sizeof(item);
   iface.items             = &item;
   harness_save_api        = 0;
   if (environ_cb(RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE, &front))
      harness_save_api    |= 1;
   if (environ_cb(RETRO_ENVIRONMENT_SET_SAVE_INTERFACE, &iface))
      harness_save_api    |= 2;
}

void   harness_core_describe(void);
/* the buttons are described at load, as a core describes them */
bool   retro_load_game(const struct retro_game_info *game)
{
   log_entry(HARNESS_ENTRY_load_game);
   if (getenv("HARNESS_CORE_SESSION"))
   {
      const char *base;
      const char *save_dir = NULL;
      if (!game || !game->path)
         return false;
      harness_save_dir_ok = environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY,
            &save_dir);
      if (harness_save_dir_ok && save_dir)
         strncpy(harness_save_dir, save_dir, sizeof(harness_save_dir) - 1);
      environ_cb(RETRO_ENVIRONMENT_GET_INPUT_MAX_USERS, &harness_max_users);
      if (getenv("HARNESS_CORE_SAVE_API"))
         harness_core_save_api();
      strncpy(harness_game_path, game->path, sizeof(harness_game_path) - 1);
      base = game->path + strlen(game->path);
      while (base > game->path && base[-1] != '/' && base[-1] != '\\')
         base--;
      if (!strcmp(base, "fail.bin"))
         return false;
      session_big = getenv("HARNESS_CORE_BIG") && !strcmp(base, "b.bin");
      if (     getenv("HARNESS_CORE_LINK")
            && !strcmp(getenv("HARNESS_CORE_LINK"), "late")
            && !strcmp(base, "b.bin"))
         harness_link_late = 5;
      if (     harness_link_attach && getenv("HARNESS_CORE_LINK")
            && !strcmp(getenv("HARNESS_CORE_LINK"), "order"))
      {
         if (!strcmp(base, "a.bin"))
            harness_link_late = 5;
         else
         {
            memset(&harness_link_info, 0, sizeof(harness_link_info));
            harness_link_info.port        = 0;
            harness_link_info.protocol_id = "harness";
            harness_link_info.clock_rate  = 60;
            harness_link_info.max_ports   = 2;
            harness_link_list[0]          = &harness_link_info;
            harness_link_list[1]          = NULL;
            harness_link.ports            = harness_link_list;
            environ_cb(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &harness_link);
         }
      }
      /* HARNESS_CORE_HW_RENDER: a core that draws with the GPU only, in
       * a context that a session's consoles cannot share */
      if (getenv("HARNESS_CORE_HW_RENDER"))
      {
         struct retro_hw_render_callback hw;
         memset(&hw, 0, sizeof(hw));
         hw.context_type = RETRO_HW_CONTEXT_OPENGLES2;
         if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw))
            return false;
      }
   }
   harness_core_describe();
   if (entry_log)
   {
      struct retro_frame_time_callback frame_time;
      struct retro_audio_buffer_status_callback buffer_status;
      struct retro_keyboard_callback keyboard;
      struct retro_disk_control_ext_callback disk;
      frame_time.callback    = entry_frame_time;
      frame_time.reference   = 1000000 / 60;
      buffer_status.callback = entry_audio_buffer_status;
      keyboard.callback      = entry_keyboard;
      memset(&disk, 0, sizeof(disk));
      disk.get_num_images    = entry_disk_get_num_images;
      disk.get_image_index   = entry_disk_get_image_index;
      environ_cb(RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK, &frame_time);
      environ_cb(RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK,
            &buffer_status);
      environ_cb(RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK, &keyboard);
      environ_cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &disk);
   }
   if (getenv("HARNESS_CORE_MUST_INITIALIZE"))
      harness_core_must_initialize(1);
   refuse_states = getenv("HARNESS_CORE_REFUSE_STATES") != NULL;
   return true;
}
#ifndef _WIN32
/* A thread of the core's own logs through the callback it was handed:
 * the instance lane's off-main log rows. */
static void *log_thread(void *arg)
{
   (void)arg;
   log_entry(HARNESS_ENTRY_log_thread);
   return NULL;
}
#endif

void   retro_unload_game(void)
{
#ifndef _WIN32
   pthread_t thread;
#endif
   log_entry(HARNESS_ENTRY_unload_game);
   memset(session_sram, 0, sizeof(session_sram));
#ifndef _WIN32
   if (     entry_log && getenv("HARNESS_CORE_LOG_THREAD")
         && !pthread_create(&thread, NULL, log_thread, NULL))
      pthread_join(thread, NULL);
#endif
}
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
bool   retro_load_game_special(unsigned t, const struct retro_game_info *i, size_t n) { (void)t; (void)i; (void)n; return false; }
static size_t state_size(void)
{
   if (no_states)
      return 0;
   return session_mode ? 16 : sizeof(frame) + sizeof(frame_number);
}
size_t retro_serialize_size(void)
{
   log_entry(HARNESS_ENTRY_serialize_size);
   return state_size();
}
bool   retro_serialize(void *d, size_t n)
{
   log_entry(HARNESS_ENTRY_serialize);
   if (no_states || n < state_size() || (must_initialize && !harness_runs))
      return false;
   if (session_mode)
   {
      uint32_t id = harness_client_id;
      memset(d, 0, 16);
      memcpy(d, "HSTA", 4);
      memcpy((uint8_t*)d + 4, &id, sizeof(id));
      memcpy((uint8_t*)d + 8, &harness_runs, sizeof(harness_runs));
      return true;
   }
   if (serialize_reads)
   {
      unsigned i;
      poll_cb();
      for (i = 0; i < 16; i++)
         if (state_cb(0, RETRO_DEVICE_JOYPAD, 0, i))
            serialize_buttons |= 1u << i;
   }
   memcpy(d, frame, sizeof(frame));
   memcpy((uint8_t*)d + sizeof(frame), &frame_number, sizeof(frame_number));
   return true;
}
bool   retro_unserialize(const void *d, size_t n)
{
   log_entry(HARNESS_ENTRY_unserialize);
   harness_unserialized++;
   if (no_states || n < state_size() || (must_initialize && !harness_runs) || refuse_states)
      return false;
   if (session_mode)
   {
      uint32_t id;
      memcpy(&id, (const uint8_t*)d + 4, sizeof(id));
      if (memcmp(d, "HSTA", 4) || id != harness_client_id)
         return false;
      memcpy(&harness_runs, (const uint8_t*)d + 8, sizeof(harness_runs));
      return true;
   }
   memcpy(frame, d, sizeof(frame));
   memcpy(&frame_number, (const uint8_t*)d + sizeof(frame), sizeof(frame_number));
   return true;
}
void   retro_cheat_reset(void) { log_entry(HARNESS_ENTRY_cheat_reset); }
void   retro_cheat_set(unsigned i, bool e, const char *c)
{
   log_entry(HARNESS_ENTRY_cheat_set);
   (void)i; (void)e; (void)c;
}
void  *retro_get_memory_data(unsigned id)
{
   log_entry(HARNESS_ENTRY_get_memory_data);
   if (id != RETRO_MEMORY_SAVE_RAM)
      return NULL;
   if (sram_mode)
      return sram;
   return session_mode ? session_sram : NULL;
}
size_t retro_get_memory_size(unsigned id)
{
   log_entry(HARNESS_ENTRY_get_memory_size);
   if (id != RETRO_MEMORY_SAVE_RAM)
      return 0;
   if (sram_mode)
      return sizeof(sram);
   return session_mode ? sizeof(session_sram) : 0;
}

#if defined(__GNUC__)
/* Runs in the dlclose that unmaps this image. */
static void harness_core_unmapped(void) __attribute__((destructor));
static void harness_core_unmapped(void)
{
   log_entry(HARNESS_ENTRY_destructor);
}
#endif
