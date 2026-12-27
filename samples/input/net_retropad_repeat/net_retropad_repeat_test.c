/* The Remote RetroPad core sends a control's state when it changes,
 * by UDP, and UDP may lose a message: a lost release left the control
 * held at the receiver until it changed again. The core now sends a
 * change again 5, 15 and 30 frames after it.
 *
 * The real core is driven here by a frontend of a few callbacks, with
 * its messages read from a socket on the loopback address. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <net/net_compat.h>
#include <net/net_socket.h>
#include <retro_timers.h>
#include "../../../input/remote_retropad_sender.h"
#include "../../../input/remote_retropad_hold.h"
#include "../../../input/remote_retropad_bar.h"
/* Let the OS choose a free control port, even when a real receiver runs. */
static uint16_t test_control_port;
#define REMOTE_PAD_LAN_PORT test_control_port
#include "../../../input/remote_retropad_lan.h"
#include <features/features_cpu.h>

void retro_init(void);
void retro_deinit(void);
void retro_run(void);
bool retro_load_game(const struct retro_game_info *info);
void retro_set_environment(retro_environment_t cb);
void retro_set_video_refresh(retro_video_refresh_t cb);
void retro_set_audio_sample(retro_audio_sample_t cb);
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb);
void retro_set_input_poll(retro_input_poll_t cb);
void retro_set_input_state(retro_input_state_t cb);

/* the core's message, as it sends it */
struct message
{
   int port;
   int device;
   int index;
   int id;
   uint16_t state;
};

static unsigned failures;
#define CHECK(cond, ...) do { \
   if (!(cond)) { printf("   FAIL "); printf(__VA_ARGS__); printf("\n"); failures++; } \
} while (0)

/* ---- the frontend -------------------------------------------------- */

static char port_text[16];
static int  pad_a;      /* RetroPad A, held or not */
static int  stick_x;    /* left stick X */
static int  stick_ry;   /* right stick Y */
/* the controller touchpad, read by the core when its option is on */
static int  touch_down[2];
static int  touch_x[2], touch_y[2];
static const uint16_t *last_frame;

static void RETRO_CALLCONV log_none(enum retro_log_level level, const char *fmt, ...)
{ (void)level; (void)fmt; }

static bool RETRO_CALLCONV environment(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = log_none;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         {
            struct retro_variable *var = (struct retro_variable*)data;
            var->value = NULL;
            if (!strcmp(var->key, "net_retropad_port"))
               var->value = port_text;
            else if (!strcmp(var->key, "net_retropad_ip_octet1"))
               var->value = "127";
            else if (   !strcmp(var->key, "net_retropad_ip_octet2")
                     || !strcmp(var->key, "net_retropad_ip_octet3"))
               var->value = "0";
            else if (!strcmp(var->key, "net_retropad_ip_octet4"))
               var->value = "1";
            else if (!strcmp(var->key, "net_retropad_screen"))
               var->value = "RetroPad";
            else if (!strcmp(var->key, "net_retropad_touchpad"))
               var->value = "enabled";
            return var->value != NULL;
         }
      case RETRO_ENVIRONMENT_SET_VARIABLES:
      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK:
      case RETRO_ENVIRONMENT_SET_MESSAGE:
         return true;
   }
   return false;
}

static void RETRO_CALLCONV video(const void *d, unsigned w, unsigned h, size_t p)
{ (void)w; (void)h; (void)p; last_frame = (const uint16_t*)d; }
static void RETRO_CALLCONV audio(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t RETRO_CALLCONV audio_batch(const int16_t *d, size_t n) { (void)d; return n; }
static void RETRO_CALLCONV input_poll(void) { }

static int16_t RETRO_CALLCONV input_state(unsigned port, unsigned device,
      unsigned index, unsigned id)
{
   if (port != 0)
      return 0;
   if (device == RETRO_DEVICE_TOUCHPAD && index < 2)
   {
      if (!touch_down[index])
         return 0;
      if (id == RETRO_DEVICE_ID_POINTER_PRESSED)
         return 1;
      if (id == RETRO_DEVICE_ID_POINTER_X)
         return (int16_t)touch_x[index];
      if (id == RETRO_DEVICE_ID_POINTER_Y)
         return (int16_t)touch_y[index];
      return 0;
   }
   if (device == RETRO_DEVICE_JOYPAD && id == RETRO_DEVICE_ID_JOYPAD_A)
      return (int16_t)pad_a;
   if (     device == RETRO_DEVICE_ANALOG
         && index  == RETRO_DEVICE_INDEX_ANALOG_LEFT
         && id     == RETRO_DEVICE_ID_ANALOG_X)
      return (int16_t)stick_x;
   if (     device == RETRO_DEVICE_ANALOG
         && index  == RETRO_DEVICE_INDEX_ANALOG_RIGHT
         && id     == RETRO_DEVICE_ID_ANALOG_Y)
      return (int16_t)stick_ry;
   return 0;
}

/* ---- what arrives --------------------------------------------------- */

#define SEEN_MAX 256
static struct { unsigned frame; int device, id; int state; } seen[SEEN_MAX];
static unsigned seen_n, frame;
static int      fd = -1;

static void take(void)
{
   for (;;)
   {
      struct message m;
      int ret = (int)recv(fd, (char*)&m, sizeof(m), 0);
      if (ret != (int)sizeof(m))
         break;
      if (seen_n < SEEN_MAX)
      {
         seen[seen_n].frame  = frame;
         seen[seen_n].device = m.device;
         seen[seen_n].id     = m.id;
         seen[seen_n].state  = (int16_t)m.state;
         seen_n++;
      }
   }
}

static void run(unsigned frames)
{
   unsigned i;
   for (i = 0; i < frames; i++)
   {
      retro_run();
      take();
      frame++;
   }
   /* a message still on its way belongs to the frame before */
   retro_sleep(2);
   if (frame)
   {
      frame--;
      take();
      frame++;
   }
}

/* the frames at which (@device, @id) arrived with @state, since @from */
static unsigned frames_of(int device, int id, int state, unsigned from,
      unsigned *out, unsigned max)
{
   unsigned i, n = 0;
   for (i = 0; i < seen_n; i++)
      if (     seen[i].frame >= from && seen[i].device == device
            && seen[i].id == id && seen[i].state == state && n < max)
         out[n++] = seen[i].frame - from;
   return n;
}

/* A separate control socket, a virtual clock, and no broadcast. */
static void test_toolbar(void)
{
   struct remote_bar bar = {0};
   unsigned chord = (1u << RETRO_DEVICE_ID_JOYPAD_L3) | (1u << RETRO_DEVICE_ID_JOYPAD_R3);
   int i, orientation;
   for (orientation = 0; orientation < 2; orientation++)
   {
      int w = orientation ? 640 : 1080;
      int h = orientation ? 1080 : 640;
      struct remote_bar_rect r = remote_bar_bounds(w, h, 1);
      CHECK(remote_bar_hit(w, h, 0, w / 2, r.y + 1) == REMOTE_BAR_HANDLE,
            "collapsed handle");
      CHECK(!remote_bar_hit(w, h, 1, r.x + 5 * r.w, r.y), "outside toolbar");
      for (i = 0; i < 5; i++)
         CHECK(remote_bar_hit(w, h, 1, r.x + i * r.w + r.w / 2,
               r.y + r.h / 2) == i + 1, "hit toolbar item %d", i);
   }
   CHECK(!remote_bar_pointer(&bar, 1, 0, 1)
         && !remote_bar_pointer(&bar, 1, REMOTE_BAR_EXIT, 2),
         "gameplay drag stays on pad");
   remote_bar_pointer(&bar, 0, 0, 3);
   CHECK(remote_bar_pointer(&bar, 1, REMOTE_BAR_EXIT, 4)
         && remote_bar_pointer(&bar, 2, 0, 5)
         && remote_bar_pointer(&bar, 0, 0, 6) && !bar.action,
         "second finger cancels and consumes toolbar tap");
   remote_bar_pointer(&bar, 1, REMOTE_BAR_NEXT, 7);
   remote_bar_pointer(&bar, 1, REMOTE_BAR_AUTO, 8);
   remote_bar_pointer(&bar, 0, 0, 9);
   CHECK(!bar.action, "drag cancels tap");
   remote_bar_pointer(&bar, 1, REMOTE_BAR_NEXT, 10);
   CHECK(!bar.action, "wait for release");
   remote_bar_pointer(&bar, 0, 0, 11);
   CHECK(bar.action == REMOTE_BAR_NEXT, "tap selects next layout");
   bar.action = 0;
   remote_bar_keys(&bar, chord, false, 100);
   CHECK(!bar.navigating, "short chord stays in gameplay");
   remote_bar_keys(&bar, chord, false, 600100);
   CHECK(bar.navigating && bar.focus == REMOTE_BAR_NEXT, "open with both sticks");
   remote_bar_keys(&bar, 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT, false, 600200);
   remote_bar_keys(&bar, 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT, false, 600300);
   remote_bar_keys(&bar, 1u << RETRO_DEVICE_ID_JOYPAD_B, true, 600400);
   CHECK(bar.action == REMOTE_BAR_AUTO, "one step per press, swapped confirm");
   remote_bar_keys(&bar, 1u << RETRO_DEVICE_ID_JOYPAD_B, true, 4600400);
   CHECK(!bar.until && !bar.navigating && bar.drain, "timeout waits for release");
   remote_bar_keys(&bar, 0, true, 4600500);
   CHECK(!bar.drain, "resume on neutral");
}

static void test_exit_hold(void)
{
   struct remote_pad_hold hold = {0};
   unsigned i;
   remote_pad_hold_poll(&hold, 1, false, 0, 0, 0);
   remote_pad_hold_poll(&hold, 1, false, 0, 0, 1499999);
   remote_pad_hold_poll(&hold, 0, false, 0, 0, 1500000);
   CHECK(!hold.leave, "short hold stays in Remote RetroPad");

   for (i = 0; i < 3; i++)
   {
      remote_pad_hold_poll(&hold, 1, false, 0, 0, 0);
      remote_pad_hold_poll(&hold, 1, false, 0, 0, 1500000);
      remote_pad_hold_poll(&hold, i == 0 ? 2 : 1, i == 1,
            i == 2 ? 3000 : 0, 0, 1600000);
      remote_pad_hold_poll(&hold, 1, false, 0, 0, 4000000);
      remote_pad_hold_poll(&hold, 0, false, 0, 0, 4100000);
      CHECK(!hold.leave, "extra finger, control or drag cancels until release (%u)", i);
   }

   remote_pad_hold_poll(&hold, 1, false, 0, 0, 5000000);
   remote_pad_hold_poll(&hold, 1, false, -100, 100, 6500000);
   CHECK(hold.notify && !hold.leave, "prompt before release with minor drift");
   hold.notify = false;
   remote_pad_hold_poll(&hold, 1, false, 0, 0, 7000000);
   CHECK(!hold.notify && !hold.leave, "prompt only once");
   remote_pad_hold_poll(&hold, 0, false, 0, 0, 7100000);
   CHECK(hold.leave, "exit on release");
}

static void test_named_discovery(void)
{
   struct remote_pad_packet packet = {0};
   char name[REMOTE_PAD_NAME_SIZE];
   packet.magic = htonl(REMOTE_PAD_LAN_REPLY);
   packet.port[2] = htons(55402);
   packet.port[15] = htons(55415);
   remote_pad_pack_name(&packet, "");
   CHECK(packet.magic == htonl(REMOTE_PAD_LAN_REPLY), "unnamed reply stays legacy");
   remote_pad_pack_name(&packet, "Living Room");
   CHECK(sizeof(packet) == 40 && packet.magic == htonl(REMOTE_PAD_LAN_NAMED),
         "fixed size named reply");
   CHECK(remote_pad_unpack_name(&packet, name) && !strcmp(name, "Living Room")
         && !packet.port[0] && packet.port[2] == htons(55402)
         && !packet.port[14] && packet.port[15] == htons(55415),
         "sparse player list survives name encoding");
   packet.port[2] = htons(1234);
   remote_pad_pack_name(&packet, "Test");
   CHECK(packet.magic == htonl(REMOTE_PAD_LAN_REPLY), "irregular ports keep legacy list");
   packet.port[0] = htons(65535);
   packet.port[1] = htons(2);
   memset(packet.port + 2, 0, REMOTE_PAD_NAME_SIZE);
   CHECK(!remote_pad_unpack_name(&packet, name), "reject wrapped port");
   packet.port[0] = htons(55400);
   memset(packet.port + 2, 'x', REMOTE_PAD_NAME_SIZE);
   CHECK(!remote_pad_unpack_name(&packet, name), "reject unterminated name");
   CHECK(!remote_pad_name_valid("bad\nname"), "reject control characters");
}

static void test_heartbeat(unsigned port)
{
   struct remote_pad_link link = {0};
   struct remote_pad_packet packet;
   struct sockaddr_in target, from;
   socklen_t len = sizeof(from);
   int server = remote_pad_lan_socket(false);
   link.fd = remote_pad_lan_socket(false);
   CHECK(server >= 0 && link.fd >= 0, "control sockets");
   if (server < 0 || link.fd < 0)
      goto done;
   if (getsockname(server, (struct sockaddr*)&from, &len) != 0)
   {
      CHECK(false, "control socket address");
      goto done;
   }
   test_control_port = ntohs(from.sin_port);
   memset(&target, 0, sizeof(target));
   target.sin_family = AF_INET;
   target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   target.sin_port = htons(port);
   CHECK(!remote_pad_heartbeat(&link, &target, 1000000), "unconfirmed");
   retro_sleep(5);
   if (!remote_pad_read(server, &from, &packet))
   {
      CHECK(false, "no heartbeat query");
      goto done;
   }
   CHECK(packet.magic == htonl(REMOTE_PAD_LAN_QUERY), "query magic");
   CHECK(!packet.port[0], "manual layouts omit request");
   packet.magic = htonl(REMOTE_PAD_LAN_REPLY);
   packet.port[1] = htons(port + 1);
   sendto(server, (const char*)&packet, sizeof(packet), 0,
         (struct sockaddr*)&from, sizeof(from));
   packet.port[1] = htons(port);
   packet.ticket++;
   sendto(server, (const char*)&packet, sizeof(packet), 0,
         (struct sockaddr*)&from, sizeof(from));
   retro_sleep(5);
   CHECK(!remote_pad_heartbeat(&link, &target, 1100000), "wrong player or ticket");
   packet.ticket--;
   sendto(server, (const char*)&packet, sizeof(packet), 0,
         (struct sockaddr*)&from, sizeof(from));
   retro_sleep(5);
   CHECK(remote_pad_heartbeat(&link, &target, 1200000) == 1, "acknowledgement");
   CHECK(!remote_pad_heartbeat(&link, &target, 1300000), "duplicate notice");
   CHECK(remote_pad_heartbeat(&link, &target, 4700000) == -1, "timeout");
   retro_sleep(5);
   CHECK(remote_pad_read(server, &from, &packet), "retry after timeout");
   packet.magic = htonl(REMOTE_PAD_LAN_REPLY);
   packet.port[1] = htons(port);
   sendto(server, (const char*)&packet, sizeof(packet), 0,
         (struct sockaddr*)&from, sizeof(from));
   retro_sleep(5);
   CHECK(remote_pad_heartbeat(&link, &target, 4800000) == 1, "recovery");
   link.layout_port = target.sin_port;
   remote_pad_heartbeat(&link, &target, 5800000);
   retro_sleep(5);
   CHECK(remote_pad_read(server, &from, &packet), "automatic heartbeat");
   CHECK(packet.port[0] == target.sin_port && !memcmp(packet.port + 1, "PAD1", 4),
         "request layout for selected player");
   packet.magic = htonl(REMOTE_PAD_LAN_LAYOUT);
   memset(packet.port + 1, 'x', REMOTE_PAD_LAYOUT_SIZE);
   sendto(server, (const char*)&packet, sizeof(packet), 0,
         (struct sockaddr*)&from, sizeof(from));
   retro_sleep(5);
   remote_pad_heartbeat(&link, &target, 5900000);
   CHECK(!link.layout_pending && link.last == 4800000, "reject unterminated layout");
   memcpy(packet.port + 1, "builtin:snes", sizeof("builtin:snes"));
   sendto(server, (const char*)&packet, sizeof(packet), 0,
         (struct sockaddr*)&from, sizeof(from));
   retro_sleep(5);
   remote_pad_heartbeat(&link, &target, 6000000);
   CHECK(link.layout_pending && !strcmp(link.layout, "builtin:snes"), "receive layout");
   link.layout_pending = false;
   packet.magic = htonl(REMOTE_PAD_LAN_REPLY);
   memset(packet.port + 1, 0, REMOTE_PAD_LAYOUT_SIZE);
   sendto(server, (const char*)&packet, sizeof(packet), 0,
         (struct sockaddr*)&from, sizeof(from));
   retro_sleep(5);
   remote_pad_heartbeat(&link, &target, 6100000);
   CHECK(link.layout_pending && !link.layout[0], "legacy fallback");
done:
   if (server >= 0)
      socket_close(server);
   if (link.fd >= 0)
      socket_close(link.fd);
}

static void test_frontend(unsigned port)
{
   struct remote_pad_sender pad;
   const int16_t axes[4] = {-32768, 32767, -42, 42};
   char target[32];
   unsigned i;
   CHECK(sizeof(struct message) == sizeof(struct remote_message), "wire size");
   CHECK(!remote_pad_open(&pad, "127.0.0.1:65536"), "port overflow");
   CHECK(!remote_pad_open(&pad, "127.0.0.1:0"), "zero port");
   CHECK(!remote_pad_open(&pad, "127.0.0.256"), "bad address");
   snprintf(target, sizeof(target), "127.0.0.1:%u", port);
   if (!remote_pad_open(&pad, target))
   {
      CHECK(false, "frontend socket");
      return;
   }
   for (i = 0; i <= 40; i++)
   {
      unsigned j = 0;
      struct message m;
      unsigned expected = (i == 0 || i == 5 || i == 15 || i == 30 || i == 40)
         ? 20 : 0;
      if (i == 40)
         remote_pad_close(&pad);
      else
         CHECK(remote_pad_send(&pad, 0xffff, axes), "frontend send");
      retro_sleep(2);
      while (recv(fd, (char*)&m, sizeof(m), 0) == sizeof(m))
      {
         CHECK(j < 20 && !m.port
               && m.device == (j < 16 ? RETRO_DEVICE_JOYPAD : RETRO_DEVICE_ANALOG)
               && m.index == (int)(j < 16 ? 0 : (j - 16) / 2)
               && m.id == (int)(j < 16 ? j : j & 1)
               && (int16_t)m.state == (i == 40 ? 0 : j < 16 ? 1 : axes[j-16]),
               "frame %u control %u", i, j);
         j++;
      }
      CHECK(j == expected, "frame %u: %u packets, want %u", i, j, expected);
   }
}

int main(void)
{
   void *addr = NULL;
   unsigned at[16], n, f0;
   unsigned port = 56000 + (unsigned)(cpu_features_get_time_usec() % 4000);

   network_init();
   fd = socket_init(&addr, (uint16_t)port, "127.0.0.1", SOCKET_TYPE_DATAGRAM, AF_INET);
   if (fd < 0 || !socket_nonblock(fd) || !socket_bind(fd, addr))
   {
      printf("FAIL net_retropad_repeat_test: no socket on port %u\n", port);
      return 1;
   }
   freeaddrinfo_retro((struct addrinfo*)addr);
   snprintf(port_text, sizeof(port_text), "%u", port);

   test_toolbar();
   test_exit_hold();
   test_named_discovery();
   test_heartbeat(port);
   test_frontend(port);
   retro_set_environment(environment);
   retro_set_video_refresh(video);
   retro_set_audio_sample(audio);
   retro_set_audio_sample_batch(audio_batch);
   retro_set_input_poll(input_poll);
   retro_set_input_state(input_state);
   retro_init();
   retro_load_game(NULL);

   /* nothing changes: nothing is sent */
   run(40);
   CHECK(seen_n == 0, "%u message(s) sent with nothing changed", seen_n);
   printf("   ok   with nothing changed nothing is sent\n");

   /* a press: sent, and again 5, 15 and 30 frames on; then no more */
   f0    = frame;
   pad_a = 1;
   run(70);
   n = frames_of(RETRO_DEVICE_JOYPAD, RETRO_DEVICE_ID_JOYPAD_A, 1, f0, at, 16);
   CHECK(n == 4 && at[0] == 0 && at[1] == 5 && at[2] == 15 && at[3] == 30,
         "a press arrived %u time(s), at frames %u %u %u %u: want 4, at 0 5 15 30",
         n, at[0], n > 1 ? at[1] : 0, n > 2 ? at[2] : 0, n > 3 ? at[3] : 0);
   CHECK(seen_n == 4, "%u messages in all after one press, want 4", seen_n);
   printf("   ok   a press is sent, and again 5, 15 and 30 frames on, and then no more\n");

   /* a release, the same */
   f0    = frame;
   pad_a = 0;
   run(70);
   n = frames_of(RETRO_DEVICE_JOYPAD, RETRO_DEVICE_ID_JOYPAD_A, 0, f0, at, 16);
   CHECK(n == 4 && at[0] == 0 && at[1] == 5 && at[2] == 15 && at[3] == 30,
         "a release arrived %u time(s), want 4 at frames 0 5 15 30", n);
   printf("   ok   a release is sent again the same way\n");

   /* pressed, and let go three frames on: the press is not sent again
    * after the release, only the release is */
   f0    = frame;
   pad_a = 1;
   run(3);
   pad_a = 0;
   run(70);
   n = frames_of(RETRO_DEVICE_JOYPAD, RETRO_DEVICE_ID_JOYPAD_A, 1, f0, at, 16);
   CHECK(n == 1 && at[0] == 0, "a press let go at once was sent %u time(s), want once", n);
   n = frames_of(RETRO_DEVICE_JOYPAD, RETRO_DEVICE_ID_JOYPAD_A, 0, f0, at, 16);
   CHECK(n == 4 && at[0] == 3 && at[1] == 8 && at[2] == 18 && at[3] == 33,
         "its release arrived %u time(s), want 4 at frames 3 8 18 33", n);
   printf("   ok   a press let go at once is not sent again after its release\n");

   /* a stick, the same */
   f0      = frame;
   stick_x = 12345;
   run(70);
   n = frames_of(RETRO_DEVICE_ANALOG, RETRO_DEVICE_ID_ANALOG_X, 12345, f0, at, 16);
   CHECK(n == 4 && at[0] == 0 && at[3] == 30,
         "a stick's move arrived %u time(s), want 4, the last 30 frames on", n);
   printf("   ok   a stick's move is sent again the same way\n");

   /* the right stick fully down is the top bit of the core's input
    * state: built under UBSan, a shift into the sign bit stops here */
   f0       = frame;
   stick_ry = 32767;
   run(10);
   n = frames_of(RETRO_DEVICE_ANALOG, RETRO_DEVICE_ID_ANALOG_Y, 32767, f0, at, 16);
   CHECK(n >= 1, "the right stick's move arrived %u time(s)", n);
   stick_ry = 0;
   run(40);
   printf("   ok   the right stick fully down is the input state's top bit\n");

   /* the touchpad: a dot where each finger is, green for the first and
    * magenta for the second, the screen as the pad; gone when let go,
    * and nothing sent for it */
   {
      unsigned sent = seen_n;
      uint16_t before;
      run(1);
      before        = last_frame ? last_frame[120 * 320 + 80] : 0;
      touch_down[0] = 1; touch_x[0] = -16384; touch_y[0] = 0;
      touch_down[1] = 1; touch_x[1] = 32767;  touch_y[1] = -32768;
      run(1);
      CHECK(last_frame && last_frame[120 * 320 + 80] == 0x07e0,
            "the first finger is not a green dot where it is");
      CHECK(last_frame && last_frame[0 * 320 + 319] == 0xf81f,
            "the second finger is not a magenta dot where it is");
      touch_down[0] = touch_down[1] = 0;
      run(1);
      CHECK(last_frame && last_frame[120 * 320 + 80] == before,
            "a finger let go left its dot");
      CHECK(seen_n == sent, "the touchpad was sent to the receiver");
      printf("   ok   the controller touchpad's fingers are shown where they are\n");
   }

   retro_deinit();

   /* a test file may name a button past the input state's 32 bits:
    * it matches nothing, and the step is judged without a wider shift */
   {
      char ratst[64];
      struct retro_game_info info;
      FILE *tf;
      snprintf(ratst, sizeof(ratst), "/tmp/net_retropad_%u.ratst", port);
      if ((tf = fopen(ratst, "wb")))
      {
         fputs("[{\"expected_button\": 40, \"message\": \"past bit 31\"}]", tf);
         fclose(tf);
      }
      memset(&info, 0, sizeof(info));
      info.path = ratst;
      retro_init();
      CHECK(retro_load_game(&info), "the test file did not load");
      run(330);
      retro_deinit();
      remove(ratst);
      printf("   ok   a test file naming a button past bit 31 runs its step\n");
   }
   socket_close(fd);
   if (failures)
   {
      printf("FAIL net_retropad_repeat_test: %u\n", failures);
      return 1;
   }
   printf("PASS net_retropad_repeat_test\n");
   return 0;
}
