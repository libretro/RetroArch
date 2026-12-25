/* A core with a link cable, for real RetroArch processes in netplay with
 * the Link Cable setting on. Its console has a clock of 8 MHz and sends a
 * message in every quarter of a frame, made from all it has received.
 *
 * NETPLAY_LINK_LOG: the log. Ticks in it count from the join.
 *   none              the frontend offers no link
 *   join SELF COUNT   on a bus, or off one with SELF -1
 *   sent TICK DIGEST
 *   got FROM TICK DIGEST
 *   frame N           joined, or alone
 *   bad WHAT          the link broke a rule of the interface's
 * NETPLAY_LINK_PROTOCOL: the port's. NETPLAY_LINK_QUIT: frames joined after
 * which the console shuts down. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <libretro.h>

#ifdef _WIN32
#include <windows.h>
static void pace(void) { Sleep(2); }
#else
#include <time.h>
static void pace(void)
{
   struct timespec ts;
   ts.tv_sec  = 0;
   ts.tv_nsec = 2000000L;
   nanosleep(&ts, NULL);
}
#endif

#define RATE    8000040ULL
#define FRAME   (RATE / 60)
#define QUARTER (FRAME / 4)

static retro_video_refresh_t video_cb;
static retro_input_poll_t    poll_cb;
static retro_environment_t   env_cb;
static struct retro_link_interface link_if;
static retro_link_port_t *port;
static uint32_t pixels[64];
static uint64_t tick, base;
static uint32_t digest;
static unsigned frames, joined, quit_after;
static bool     linked;
static FILE    *log_file;

static void say(const char *what, int a, int b)
{
   if (log_file)
      fprintf(log_file, "%s %d %d\n", what, a, b);
}

static uint32_t fold(uint32_t h, uint32_t v)
{
   return (h ^ v) * 16777619u + (h >> 15);
}

static void look(uint32_t wake)
{
   if (wake & RETRO_LINK_WAKE_TOPOLOGY)
   {
      unsigned count = 0;
      int self       = link_if.peers(port, &count);
      say("join", self, (int)count);
      base   = tick;
      joined = 0;
      digest = 2166136261u + self;
   }
}

static void take(uint64_t grant)
{
   uint32_t v;
   uint64_t at;
   unsigned from;
   size_t len = sizeof(v);
   while (link_if.recv_msg(port, &at, &from, &v, &len))
   {
      if (len != sizeof(v) || at < tick || at >= grant)
         say("bad", 1, (int)len);
      if (log_file)
         fprintf(log_file, "got %u %u %08x\n", from, (unsigned)(at - base), (unsigned)v);
      digest = fold(fold(digest, v), (uint32_t)(at - base));
      len    = sizeof(v);
   }
}

void retro_set_environment(retro_environment_t cb)
{
   bool no_game = true;
   env_cb = cb;
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
}
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
void retro_set_input_poll(retro_input_poll_t cb) { poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { (void)cb; }

void retro_init(void)
{
   const char *l = getenv("NETPLAY_LINK_LOG");
   const char *q = getenv("NETPLAY_LINK_QUIT");
   log_file   = l ? fopen(l, "w") : NULL;
   quit_after = q ? (unsigned)strtoul(q, NULL, 10) : 0;
}

void retro_deinit(void)
{
   if (log_file)
      fclose(log_file);
   log_file = NULL;
}

unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "netplay_link_e2e";
   info->library_version  = "1";
   info->valid_extensions = "";
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->geometry.base_width  = info->geometry.max_width  = 8;
   info->geometry.base_height = info->geometry.max_height = 8;
   info->timing.fps           = 60.0;
   info->timing.sample_rate   = 48000.0;
}

void retro_set_controller_port_device(unsigned p, unsigned device) { (void)p; (void)device; }
void retro_reset(void) { }

bool retro_load_game(const struct retro_game_info *g)
{
   static struct retro_link_port_info info;
   static const struct retro_link_port_info *list[2];
   const char *protocol = getenv("NETPLAY_LINK_PROTOCOL");
   (void)g;
   memset(&link_if, 0, sizeof(link_if));
   memset(&info, 0, sizeof(info));
   info.protocol_id = protocol ? protocol : "gb-sio";
   info.desc        = "Cable";
   info.clock_rate  = RATE;
   list[0]          = &info;
   link_if.interface_version = RETRO_LINK_INTERFACE_VERSION;
   link_if.ports             = list;
   linked = env_cb(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &link_if);
   if (!linked)
      say("none", 0, 0);
   else if (!(port = link_if.attach(0, info.protocol_id, RATE)))
      say("bad", 0, 0);
   return true;
}

void retro_unload_game(void)
{
   if (port)
      link_if.detach(port);
   port = NULL;
}

void retro_run(void)
{
   unsigned q;
   poll_cb();
   for (q = 0; q < 4 && port; q++)
   {
      uint32_t wake  = 0;
      uint64_t want  = tick + QUARTER;
      uint64_t grant = link_if.advance(port, tick, want, want, &wake);
      look(wake);
      if (grant < want)
         say("bad", 2, 0);
      take(want < grant ? want : grant);
      /* lands at the end of the quarter at the soonest, as promised */
      if (link_if.peers(port, NULL) >= 0)
      {
         digest = fold(digest, joined * 4 + q);
         if (link_if.send_msg(port, want, RETRO_LINK_BROADCAST, &digest, sizeof(digest)) && log_file)
            fprintf(log_file, "sent %u %08x\n", (unsigned)(want - base), (unsigned)digest);
      }
      tick = want;
   }
   if (port)
   {
      uint32_t wake = 0;
      link_if.advance(port, tick, tick, tick, &wake);
      if (link_if.peers(port, NULL) >= 0 && !(wake & RETRO_LINK_WAKE_DETACHED))
         joined++;
   }
   frames++;
   say("frame", (int)frames, (int)joined);
   if (log_file)
      fflush(log_file);
   if (quit_after && joined >= quit_after)
      env_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
   video_cb(pixels, 8, 8, 8 * sizeof(*pixels));
   pace();
}

size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t size) { (void)data; (void)size; return false; }
bool retro_unserialize(const void *data, size_t size) { (void)data; (void)size; return false; }
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned i, bool e, const char *c) { (void)i; (void)e; (void)c; }
bool retro_load_game_special(unsigned t, const struct retro_game_info *g,
      size_t n) { (void)t; (void)g; (void)n; return false; }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
