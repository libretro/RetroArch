/* A content load is a job the frame loop advances, and the window
 * keeps presenting while it runs.
 *
 * Links the shipping RetroArch objects with only main() replaced,
 * boots the frontend on the harness core (built next to this binary
 * by build.sh) with the null drivers, and asks the menu's entry
 * point for a reload of that same core.  The video driver's frame()
 * is hooked to count what the frontend presents; the hook lives on
 * the driver instance the load starts with, so it also says when
 * that instance is gone.
 *
 * Lanes:
 *  - staged: the entry point returns at once; the old core goes down
 *    and a frame is presented on the drivers it left up, the new one
 *    comes up and a frame is presented on the same drivers, only
 *    then are the drivers rebuilt; the new core runs afterwards.  A
 *    load that runs to completion inside the entry point presents
 *    nothing between those points and fails this lane;
 *  - one at a time: a second request while one is in flight is
 *    refused, and the first still completes;
 *  - reinit deferred: a driver reinit asked for while the load is in
 *    flight leaves the drivers as they are - the load rebuilds them;
 *  - midi boot / midi requested: a core that asks for the MIDI
 *    interface in its load - at boot, or in a staged load on the old
 *    session's drivers - plays through the device, through a driver
 *    reinit too; its note-off at unload reaches the device, and a core
 *    that does not ask has it shut;
 *  - fallback: a core that cannot be loaded ends on the dummy core
 *    with the drivers rebuilt and the menu up;
 *  - not a core: a library that opens but lacks retro_init does the
 *    same, and the failure is said;
 *  - user dirs held: the frontend boots with the user directories
 *    held - nothing is made or read under the playlist directory,
 *    the playlists tab lists nothing - and the release makes the
 *    builtin folder, loads favorites and history, and lists the tab;
 *  - playlist state slot: an entry run from its Load State list loads
 *    the slot picked there, over an auto state and with none, and Auto
 *    loads the auto state with Auto Load State off, though the menu has
 *    moved on by the time the load reaches the content;
 *  - core title held: the menu's core title shows the title from
 *    before a playlist Run or the one after it, nothing in between;
 *  - menu sound close: a menu sound playing when Close Content is
 *    confirmed plays on through the staged close and past it - the
 *    device carried through the driver stage, never stopped, the
 *    sound not reloaded under itself - and the tone handed over whole;
 *  - block extract archive: a bare archive reaches a core that blocks
 *    extraction whole, and a core that does not gets its first entry;
 *  - screenshot history: a screenshot is added to the image history,
 *    with or without the imageviewer core;
 *  - quit waits for a save: a quit from the frame loop while a state
 *    is being written returns to the loop at once, which presents
 *    frames - the core not run - until the state is written, and only
 *    then finishes the quit and ends.  Runs last: the session ends.
 *
 * Requires a completed non-Qt build:
 *
 *   ./configure --disable-qt && make
 *   samples/tasks/content_load/build.sh
 */

#include <stdint.h>
#include <math.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>

#include <boolean.h>
#include <dynamic/dylib.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <vfs/vfs_implementation.h>
#include <streams/file_stream.h>
#include <time/rtime.h>
#include <retro_timers.h>
#include <rthreads/rthreads.h>
#ifdef HAVE_THREADS
#include <rthreads/retro_eventcount.h>
#endif
#include <queues/task_queue.h>
#include <retro_atomic.h>

#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../runloop.h"
#include "../../../command.h"
#include "../../../frontend/frontend_driver.h"
#include "../../../frontend/frontend.h"
#include "../../../verbosity.h"
#include "../../../gfx/video_driver.h"
#include "../../../audio/audio_driver.h"
#include "../../../midi_driver.h"
#include "../../../gfx/video_defines.h"
#include "../../../menu/menu_driver.h"
#include "../../../tasks/task_content.h"
#include "../../../tasks/tasks_internal.h"
#include "../../../menu/menu_entries.h"
#include "../../../menu/menu_cbs.h"
#include "../../../menu/menu_displaylist.h"
#include "../../../menu/menu_dirwalk.h"
#include "../../../msg_hash_lbl_str.h"
#include "../../../playlist.h"
#include "../../../paths.h"
#include "../../../content.h"
#include "../../../runtime_file.h"
#include "../../../core_info.h"
#include "../../../defaults.h"
#include "../../../input/input_driver.h"
#include "../../../runahead.h"
#include "../../../core_session.h"
#include "../../../file_path_special.h"
#include "../../../state_manager.h"
#ifdef HAVE_NETWORKING
#include "../../../network/netplay/netplay.h"
#endif
#include <features/features_cpu.h>
#include <string/stdstring.h>
#include <encodings/crc32.h>
#include <formats/rpng.h>

static unsigned failures = 0;

#ifdef HAVE_RPNG
/* Set: the PNG encoder's steps make no progress, so a thumbnail that
 * has begun (its temporary open) cannot finish, whatever the window.
 * build.sh links with -Wl,--wrap=rpng_encode_step. */
static bool ss_encode_gate;
int __real_rpng_encode_step(rpng_encoder_t *e,
      bool (*within)(void *userdata), void *userdata);
int __wrap_rpng_encode_step(rpng_encoder_t *e,
      bool (*within)(void *userdata), void *userdata)
{
   if (ss_encode_gate)
      return 0;
   return __real_rpng_encode_step(e, within, userdata);
}
#endif

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
         fprintf(stderr, __VA_ARGS__); \
         fprintf(stderr, "\n"); \
         failures++; \
      } \
   } while (0)

/* The load is three stages plus the frame the request lands in;
 * anything past this is a job that never finished. */
#define LOAD_FRAMES 10

static char core_path[512];
/* The harness's own temporary directory */
static char harness_dir[400];

/* ------------------------------------------------------------------ */
/* The presented-frame hook                                            */
/* ------------------------------------------------------------------ */

static video_driver_t hooked_video;
static const video_driver_t *hooked_from;
static unsigned presented;

#if defined(HAVE_DYNAMIC) && defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_MENU)
static struct
{
   const char *first;
   const char *second;
   unsigned first_checks;
   unsigned second_checks;
} session_budget_probe;
#endif

static bool hooked_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   presented++;
   return hooked_from->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

/* Installs the hook on the live driver instance: a copy of its table
 * with frame() replaced.  The instance is what the frontend frees
 * when it rebuilds the drivers, and the rebuild finds the real table
 * again, so hook_installed() reads false from then on. */
static void hook_install(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   hooked_from        = video_st->current_video;
   hooked_video       = *hooked_from;
   hooked_video.frame = hooked_frame;
   video_st->current_video = &hooked_video;
   presented          = 0;
}

static bool hook_installed(void)
{
   return video_state_get_ptr()->current_video == &hooked_video;
}

/* ------------------------------------------------------------------ */

static bool core_is_up(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   return (runloop_st->current_core.flags & RETRO_CORE_FLAG_INITED) != 0;
}

static bool menu_is_up(void)
{
   return (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) != 0;
}

static unsigned core_export(const char *name)
{
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   unsigned (*fn)(void) = lib
      ? (unsigned (*)(void))dylib_proc(lib, name) : NULL;
   return fn ? fn() : 0;
}

static unsigned core_inits(void)
{
   return core_export("harness_core_inits");
}

static unsigned long core_export_ul(const char *name)
{
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   unsigned long (*fn)(void) = lib
      ? (unsigned long (*)(void))dylib_proc(lib, name) : NULL;
   return fn ? fn() : 0;
}

/* What one frame of the load looked like. */
struct load_frame
{
   unsigned presented;   /* frames the hook saw during this one */
   bool     core_up;
   bool     hooked;      /* the starting driver instance still there */
   bool     switching;
   bool     video_data;  /* a driver instance exists */
};

/* Frames with the queue pumped, as the main loop pumps it. */
static void pump(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
}

/* The load is a task of the queue: a running task carrying the
 * main-thread flag, one at a time. */
static bool main_thread_task_finder(retro_task_t *task, void *user_data)
{
   unsigned *count = (unsigned*)user_data;
   if (task_get_flags(task) & RETRO_TASK_FLG_MAIN_THREAD)
      (*count)++;
   return false;
}

static unsigned main_thread_tasks_running(void)
{
   task_finder_data_t find;
   unsigned count = 0;
   find.func      = main_thread_task_finder;
   find.userdata  = &count;
   task_queue_find(&find);
   return count;
}

/* Runs frames until the load reports done, recording each. */
static unsigned run_load(struct load_frame *log, unsigned cap)
{
   unsigned n;
   for (n = 0; n < cap; n++)
   {
      unsigned before = presented;
      runloop_iterate();
      task_queue_check();
      log[n].presented  = presented - before;
      log[n].core_up    = core_is_up();
      log[n].hooked     = hook_installed();
      log[n].switching  = runloop_is_content_switching();
      log[n].video_data = video_state_get_ptr()->data != NULL;
      if (!log[n].switching)
         return n + 1;
   }
   return n;
}

static void open_menu(void)
{
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   runloop_iterate();
   task_queue_check();
   CHECK(menu_is_up(), "menu did not open");
}

/* ------------------------------------------------------------------ */
/* Lane: staged                                                        */
/* ------------------------------------------------------------------ */

#ifdef HAVE_MENU
static unsigned playlists_tab_size(const char *dir_playlist)
{
   menu_displaylist_info_t info;
   menu_rows_t list = {0};
   unsigned size;
   menu_displaylist_info_init(&info);
   info.list         = &list;
   info.path         = strdup(dir_playlist);
   info.label        = strdup(MENU_ENUM_LABEL_PLAYLISTS_TAB_STR);
   info.exts         = strdup("lpl");
   info.type_default = FILE_TYPE_PLAIN;
   info.enum_idx     = MENU_ENUM_LABEL_PLAYLISTS_TAB;
   menu_displaylist_ctl(DISPLAYLIST_DATABASE_PLAYLISTS_HORIZONTAL,
         &info, config_get_ptr());
   size = (unsigned)list.size;
   menu_displaylist_info_free(&info);
   menu_rows_deinitialize(&list);
   return size;
}
#endif

/* Runs first: main() boots the frontend held. */
static void lane_user_dirs_held(const char *dir)
{
   char dir_playlist[600];
   char builtin[640];
   snprintf(dir_playlist, sizeof(dir_playlist), "%s/playlists", dir);
   snprintf(builtin, sizeof(builtin), "%s/builtin", dir_playlist);

   CHECK(retroarch_get_flags() & RARCH_FLAGS_USER_DIRS_HELD,
         "held: the boot dropped the hold");
   CHECK(!path_is_directory(builtin),
         "held: the builtin playlist folder was made");
#ifdef HAVE_MENU
   CHECK(!g_defaults.content_favorites, "held: favorites were loaded");
   CHECK(!g_defaults.content_history, "held: history was loaded");
   retroarch_favorites_init();
   command_event(CMD_EVENT_HISTORY_INIT, NULL);
   CHECK(!g_defaults.content_favorites && !g_defaults.content_history,
         "held: a playlist init read the playlist directory");
   CHECK(playlists_tab_size(dir_playlist) == 0,
         "held: the playlists tab listed the playlist directory");
#endif

   retroarch_user_dirs_release();

   CHECK(!(retroarch_get_flags() & RARCH_FLAGS_USER_DIRS_HELD),
         "release: the hold is still set");
   CHECK(path_is_directory(builtin),
         "release: the builtin playlist folder was not made");
#ifdef HAVE_MENU
   CHECK(g_defaults.content_favorites, "release: favorites not loaded");
   CHECK(g_defaults.content_history, "release: history not loaded");
   CHECK(playlists_tab_size(dir_playlist) == 1,
         "release: the playlists tab does not list the playlist");
#endif
   fprintf(stderr, "user dirs held: ok\n");
}

static void lane_staged(void)
{
   struct load_frame log[LOAD_FRAMES];
   unsigned n, i;
   unsigned down_presented = 0;   /* presented with no core, old drivers */
   unsigned up_presented   = 0;   /* presented with the new core, old drivers */
   bool seen_down          = false;
   unsigned had            = failures;

   open_menu();
   hook_install();

   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload was not started");
   CHECK(runloop_is_content_switching(),
         "the entry point returned without a load in flight");
   CHECK(core_is_up() && hook_installed(),
         "the entry point did work the frame loop owns");
   CHECK(main_thread_tasks_running() == 1,
         "the load is not a task of the queue (%u main-thread tasks running)",
         main_thread_tasks_running());

   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && !runloop_is_content_switching(),
         "the load did not finish within %u frames", LOAD_FRAMES);
   CHECK(main_thread_tasks_running() == 0,
         "a load task is still on the queue after the load");

   for (i = 0; i < n; i++)
   {
      /* Whatever the stage, a driver instance is there to present on. */
      CHECK(log[i].video_data, "frame %u: no video driver instance", i);
      if (!log[i].core_up)
      {
         seen_down = true;
         CHECK(log[i].hooked,
               "frame %u: drivers rebuilt before the new core came up", i);
         down_presented += log[i].presented;
      }
      else if (seen_down && log[i].hooked)
         up_presented += log[i].presented;
   }
   CHECK(seen_down, "the old core never went down between frames");
   CHECK(down_presented >= 1,
         "no frame presented while the old core was down (%u)",
         down_presented);
   CHECK(up_presented >= 1,
         "no frame presented on the old drivers after the new core "
         "came up (%u)", up_presented);
   CHECK(!hook_installed(), "the drivers were never rebuilt");
   CHECK(core_is_up(), "no core after the load");
   if (failures != had)
      for (i = 0; i < n; i++)
         fprintf(stderr, "   frame %u: presented %u core_up %d hooked %d "
               "switching %d video_data %d\n", i, log[i].presented,
               log[i].core_up, log[i].hooked, log[i].switching,
               log[i].video_data);
   CHECK(runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY,
         "the dummy core is running after the load");
   CHECK(core_inits() == 1, "the core was not brought up fresh (%u)",
         core_inits());
   /* RESUME closed the menu; the core runs. */
   runloop_iterate();
   CHECK(!menu_is_up(), "menu still up after the load");

   if (failures == had)
      fprintf(stderr, "[pass] staged lane: %u frames, %u presented with "
            "the core down, %u on the old drivers after it came up\n",
            n, down_presented, up_presented);
}

/* ------------------------------------------------------------------ */
/* Lane: one at a time                                                 */
/* ------------------------------------------------------------------ */

/* The running core is opened once per load: nothing after its init
 * reopens it to re-read its system info, so its retro_set_environment
 * runs exactly once on the live instance, and what the menu shows -
 * library name and version, no-game support - comes from that open. */
static void lane_core_opened_once(void)
{
   struct load_frame log[LOAD_FRAMES];
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned n;
   unsigned had = failures;

   open_menu();

   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load was not started");
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && core_is_up(),
         "the load did not bring the core up within %u frames", LOAD_FRAMES);
   CHECK(core_export("harness_core_env_sets") == 1,
         "retro_set_environment ran %u times on the running core, "
         "not once", core_export("harness_core_env_sets"));
   CHECK(string_is_equal(runloop_st->current_library_name,
            "content_load_harness")
         && string_is_equal(runloop_st->current_library_version, "1"),
         "the library strings are \"%s\" \"%s\"",
         runloop_st->current_library_name,
         runloop_st->current_library_version);
   CHECK(runloop_st->system.load_no_content,
         "the core's no-game support was not recorded");

   if (failures == had)
      fprintf(stderr, "[pass] core opened once lane\n");
}

/* The audio device across a content load: kept and taken back, not
 * closed and opened again; with RETROARCH_AUDIO_KEEP=0, closed and
 * opened again. The null driver gets a device that counts. */
extern audio_driver_t audio_null;
static unsigned kept_opens, kept_frees;
static int      kept_token;
static void *kept_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   (void)device; (void)latency;
   *new_rate = rate;
   kept_opens++;
   return &kept_token;
}
static ssize_t kept_write(void *data, const void *buf, size_t len)
{ (void)data; (void)buf; return (ssize_t)len; }
static bool kept_true(void *data) { (void)data; return true; }
static bool kept_start(void *data, bool shutdown)
{ (void)data; (void)shutdown; return true; }
static void kept_nonblock(void *data, bool state) { (void)data; (void)state; }
static bool kept_float(void *data) { (void)data; return false; }
static void kept_free(void *data) { (void)data; kept_frees++; }

static void lane_audio_kept(void)
{
   struct load_frame log[LOAD_FRAMES];
   audio_driver_t saved = audio_null;
   unsigned had         = failures;
   bool time_stretch    = config_get_ptr()->bools.audio_time_stretch;
   unsigned n;

   audio_null.init               = kept_init;
   audio_null.write              = kept_write;
   audio_null.stop               = kept_true;
   audio_null.start              = kept_start;
   audio_null.alive              = kept_true;
   audio_null.set_nonblock_state = kept_nonblock;
   audio_null.free               = kept_free;
   audio_null.use_float          = kept_float;
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   pump(5);
   CHECK(audio_state_get_ptr()->context_audio_data == &kept_token,
         "the counting audio device did not come up");

   kept_opens = kept_frees = 0;
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load was not started");
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && core_is_up(),
         "the load did not bring the core up within %u frames", LOAD_FRAMES);
   CHECK(kept_opens == 0 && kept_frees == 0
         && audio_state_get_ptr()->context_audio_data == &kept_token,
         "across the load the audio device was closed %u and opened %u time(s)",
         kept_frees, kept_opens);

   /* Time stretch keeps the rate from changing in place: the device
    * is set aside through the driver stage and taken back instead. */
   kept_opens = kept_frees = 0;
   configuration_set_bool(config_get_ptr(),
         config_get_ptr()->bools.audio_time_stretch, true);
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the time-stretch load was not started");
   n = run_load(log, LOAD_FRAMES);
   configuration_set_bool(config_get_ptr(),
         config_get_ptr()->bools.audio_time_stretch, time_stretch);
   CHECK(n < LOAD_FRAMES && core_is_up(),
         "the time-stretch load did not bring the core up within %u frames",
         LOAD_FRAMES);
   CHECK(kept_opens == 0 && kept_frees == 0
         && audio_state_get_ptr()->context_audio_data == &kept_token,
         "with time stretch, across the load the audio device was closed"
         " %u and opened %u time(s)", kept_frees, kept_opens);

   kept_opens = kept_frees = 0;
   putenv((char*)"RETROARCH_AUDIO_KEEP=0");
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the second load was not started");
   n = run_load(log, LOAD_FRAMES);
   putenv((char*)"RETROARCH_AUDIO_KEEP=");
   CHECK(n < LOAD_FRAMES && core_is_up(),
         "the second load did not bring the core up within %u frames", LOAD_FRAMES);
   CHECK(kept_opens == 1 && kept_frees == 1,
         "kept off, across the load the audio device was closed %u and opened %u time(s)",
         kept_frees, kept_opens);

   audio_null = saved;
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   pump(5);
   if (failures == had)
      fprintf(stderr, "[pass] audio kept lane: the device stays open across"
            " a content load; with keeping off it is closed and opened\n");
}

#ifdef HAVE_AUDIOMIXER
/* ------------------------------------------------------------------ */
/* Lane: menu sound through a confirmed Close Content                  */
/* ------------------------------------------------------------------ */

/* The null driver gets a device that records what it is handed, and
 * whether it was running when it was handed it. */
#define TAP_MAX (48000 * 2 * 4)
static int16_t  tap_buf[TAP_MAX];
static size_t   tap_len;
static unsigned tap_stops, tap_writes_stopped;
static bool     tap_running;
static int      tap_token;
static void *tap_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   (void)device; (void)latency;
   *new_rate   = rate;
   tap_running = true;
   return &tap_token;
}
static ssize_t tap_write(void *data, const void *buf, size_t len)
{
   size_t n = len / sizeof(int16_t);
   (void)data;
   if (!tap_running)
      tap_writes_stopped++;
   if (tap_len + n > TAP_MAX)
      n = TAP_MAX - tap_len;
   memcpy(tap_buf + tap_len, buf, n * sizeof(int16_t));
   tap_len += n;
   return (ssize_t)len;
}
static bool tap_stop(void *data)
{
   (void)data;
   tap_stops++;
   tap_running = false;
   return true;
}
static bool tap_start(void *data, bool shutdown)
{
   (void)data; (void)shutdown;
   tap_running = true;
   return true;
}
static bool tap_alive(void *data) { (void)data; return tap_running; }
static void tap_nonblock(void *data, bool state) { (void)data; (void)state; }
static bool tap_float(void *data) { (void)data; return false; }
static void tap_free(void *data) { (void)data; tap_running = false; }

/* One second of a 440 Hz stereo tone, ramped in and out over 10 ms */
#define TONE_RATE 48000
#define TONE_AMP  12000.0
static bool write_tone(const char *path)
{
   static const unsigned frames = TONE_RATE;
   unsigned char hdr[44];
   FILE *f;
   unsigned i;

   memcpy(hdr, "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x02\0"
         "\0\0\0\0\0\0\0\0\x04\0\x10\0data\0\0\0\0", 44);
#define PUT32(o, v) do { uint32_t v_ = (uint32_t)(v); hdr[(o)] = v_ & 0xff; \
   hdr[(o) + 1] = (v_ >> 8) & 0xff; hdr[(o) + 2] = (v_ >> 16) & 0xff; \
   hdr[(o) + 3] = (v_ >> 24) & 0xff; } while (0)
   PUT32(4,  36 + frames * 4);
   PUT32(24, TONE_RATE);
   PUT32(28, TONE_RATE * 4);
   PUT32(40, frames * 4);
#undef PUT32
   if (!(f = fopen(path, "wb")))
      return false;
   fwrite(hdr, 1, sizeof(hdr), f);
   for (i = 0; i < frames; i++)
   {
      unsigned char s[4];
      double env  = 1.0;
      int16_t v;
      if (i < 480)
         env = i / 480.0;
      else if (frames - i < 480)
         env = (frames - i) / 480.0;
      v    = (int16_t)(TONE_AMP * env
            * sin(2.0 * 3.14159265358979 * 440.0 * i / TONE_RATE));
      s[0] = s[2] = (unsigned char)((uint16_t)v & 0xff);
      s[1] = s[3] = (unsigned char)(((uint16_t)v >> 8) & 0xff);
      fwrite(s, 1, sizeof(s), f);
   }
   fclose(f);
   return true;
}

/* The largest step between neighbouring left samples from @from on:
 * the tone moves at most 2*pi*440/48000*TONE_AMP (~690) per sample,
 * a cut or a splice moves much further. */
static int tap_worst_step(size_t from)
{
   size_t i;
   int worst = 0;
   for (i = from + 2; i < tap_len; i += 2)
   {
      int d = tap_buf[i] - tap_buf[i - 2];
      if (d < 0)
         d = -d;
      if (d > worst)
         worst = d;
   }
   return worst;
}

/* A menu sound playing when Close Content is confirmed keeps playing
 * through the staged close: the device is not stopped while the menu
 * feeds it between the stages, and what it is handed is the tone,
 * whole, on both sides of the driver stage. */
static void lane_menu_sound_close(void)
{
   audio_driver_t saved       = audio_null;
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   bool menu_audio            = settings->bools.audio_enable_menu;
   bool menu_audio_ok         = settings->bools.audio_enable_menu_ok;
   char assets[sizeof(settings->paths.directory_assets)];
   char sounds[600], tone[640];
   size_t i, last_heard = 0, switch_end = 0;
   unsigned n;
   unsigned had = failures;
   int worst;

   audio_null.init               = tap_init;
   audio_null.write              = tap_write;
   audio_null.stop               = tap_stop;
   audio_null.start              = tap_start;
   audio_null.alive              = tap_alive;
   audio_null.set_nonblock_state = tap_nonblock;
   audio_null.free               = tap_free;
   audio_null.use_float          = tap_float;
   configuration_set_bool(settings, settings->bools.audio_enable_menu, true);
   configuration_set_bool(settings, settings->bools.audio_enable_menu_ok, true);
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   pump(5);

   /* The tone is the menu's OK sound, found where an install keeps its
    * sounds and loaded the way the frontend loads them - and loads
    * them again after every driver stage. */
   strlcpy(assets, settings->paths.directory_assets, sizeof(assets));
   strlcpy(settings->paths.directory_assets, harness_dir,
         sizeof(settings->paths.directory_assets));
   snprintf(sounds, sizeof(sounds), "%s/sounds", harness_dir);
   path_mkdir(sounds);
   snprintf(tone, sizeof(tone), "%s/ok.wav", sounds);
   CHECK(write_tone(tone), "the tone was not written");
   audio_driver_load_system_sounds();
   pump(10);

   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the load did not go through");
   open_menu();
   pump(5);

   /* The OK of the confirmation plays; the confirmed command runs on
    * the next iteration, as from the dialog. Each frame takes a
    * display period, so the menu's feed is the device's. */
   tap_len   = 0;
   tap_stops = tap_writes_stopped = 0;
   audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_OK);
   pump(1);
   retro_sleep(16);
   menu_st->dialog_st.pending_cmd = CMD_EVENT_CLOSE_CONTENT;
   for (n = 0; n < 30; n++)
   {
      bool was_switching = runloop_is_content_switching();
      pump(1);
      if (was_switching && !runloop_is_content_switching())
         switch_end = tap_len;
      retro_sleep(16);
   }
   CHECK(!runloop_is_content_switching() && switch_end
         && runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY,
         "the close did not finish");

   CHECK(tap_stops == 0 && tap_writes_stopped == 0,
         "the device was stopped %u time(s) across the close, and handed"
         " %u write(s) while stopped", tap_stops, tap_writes_stopped);
   worst = tap_worst_step(0);
   CHECK(worst < 1000,
         "the sound handed to the device jumps by %d in one sample", worst);
   for (i = 0; i < tap_len; i += 2)
      if (tap_buf[i] > 1000 || tap_buf[i] < -1000)
         last_heard = i;
   CHECK(last_heard > switch_end,
         "the sound did not play on past the close"
         " (last heard at %lu, the close done at %lu)",
         (unsigned long)last_heard, (unsigned long)switch_end);

   /* Start Core, as the menu would, to leave a core running. */
   {
      content_ctx_info_t content_info = {0};
      CHECK(task_push_start_current_core(&content_info),
            "Start Core was not started");
      pump(LOAD_FRAMES);
   }
   configuration_set_bool(settings, settings->bools.audio_enable_menu,
         menu_audio);
   configuration_set_bool(settings, settings->bools.audio_enable_menu_ok,
         menu_audio_ok);
   strlcpy(settings->paths.directory_assets, assets,
         sizeof(settings->paths.directory_assets));
   audio_null = saved;
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   pump(5);
   remove(tone);
   rmdir(sounds);
   if (failures == had)
      fprintf(stderr, "[pass] menu-sound-close lane\n");
}
#endif

/* ------------------------------------------------------------------ */
/* Lanes: MIDI                                                         */
/* ------------------------------------------------------------------ */

/* Stands in for the null MIDI driver (same ident, same one "Null"
 * output), installed in midi_drivers[] before the frontend boots, and
 * counts what reaches it: device opens and frees, and the note-ons and
 * note-offs the harness core plays through its interface. */
static unsigned midi_opens, midi_frees, midi_note_ons, midi_note_offs;
static int      midi_token;
static bool count_midi_avail(struct midi_device_names *list)
{
   return midi_device_names_append(list, "Null");
}
static void *count_midi_init(const char *input, const char *output)
{
   (void)input; (void)output;
   midi_opens++;
   return &midi_token;
}
static void count_midi_free(void *p) { (void)p; midi_frees++; }
static bool count_midi_set(void *p, const char *name)
{ (void)p; return !name || string_is_equal(name, "Null"); }
static bool count_midi_read(void *p, midi_event_t *event)
{ (void)p; (void)event; return false; }
static bool count_midi_write(void *p, const midi_event_t *event)
{
   (void)p;
   if (event->data_size == 3 && (event->data[0] & 0xF0) == 0x90)
      midi_note_ons++;
   else if (event->data_size == 3 && (event->data[0] & 0xF0) == 0x80)
      midi_note_offs++;
   return true;
}
static bool count_midi_flush(void *p) { (void)p; return true; }
static midi_driver_t count_midi = {
   "null",
   count_midi_avail,
   count_midi_avail,
   count_midi_init,
   count_midi_free,
   count_midi_set,
   count_midi_set,
   count_midi_read,
   count_midi_write,
   count_midi_flush
};

static void midi_install_counting_driver(void)
{
   unsigned i;
   /* "null" is always the last entry */
   for (i = 0; !string_is_equal(midi_drivers[i]->ident, "null"); i++) { }
   midi_drivers[i] = &count_midi;
}

/* The core plays a note per frame while its output is enabled: every
 * note it plays reaches the driver. */
static void midi_check_plays(const char *when)
{
   unsigned core_before   = core_export("harness_core_midi_notes");
   unsigned driver_before = midi_note_ons;
   unsigned core_played, driver_got;

   CHECK(midi_driver_output_enabled(),
         "%s: the core asked for MIDI and the output is shut", when);
   pump(3);
   core_played = core_export("harness_core_midi_notes") - core_before;
   driver_got  = midi_note_ons - driver_before;
   CHECK(core_played >= 1 && driver_got == core_played,
         "%s: over 3 frames the core played %u note(s), the driver got %u",
         when, core_played, driver_got);
}

/* Boot with -L: the core asks in its load, before the first
 * drivers_init. HARNESS_CORE_MIDI was set for the boot by main(). */
static void lane_midi_boot(void)
{
   unsigned had = failures;

   putenv((char*)"HARNESS_CORE_MIDI=");
   CHECK(midi_opens >= 1, "the MIDI device was never opened at boot");
   /* The core plays only while it runs */
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   midi_check_plays("boot");

   if (failures == had)
      fprintf(stderr, "[pass] midi boot lane: a core asking at boot plays"
            " through the device\n");
}

/* What a core's MIDI request has to outlive, and where it ends:
 *  - a staged load: the ask comes on the old session's drivers, which
 *    the load then rebuilds - the device is open on the new ones;
 *  - a driver reinit while it runs (DRIVER_LIFETIME_RESET, as
 *    SET_SYSTEM_AV_INFO does);
 *  - its unload: the note-off it sends from retro_deinit reaches the
 *    device, then the device is shut - closing content and starting a
 *    core that does not ask leaves it shut, nothing left open. */
static void lane_midi_requested(void)
{
   struct load_frame log[LOAD_FRAMES];
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned had = failures;
   unsigned offs_before;
   unsigned n;

   putenv((char*)"HARNESS_CORE_MIDI=1");
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load was not started");
   n = run_load(log, LOAD_FRAMES);
   putenv((char*)"HARNESS_CORE_MIDI=");
   CHECK(n < LOAD_FRAMES && core_is_up(),
         "the load did not bring the core up within %u frames", LOAD_FRAMES);
   midi_check_plays("staged load");

   command_event(CMD_EVENT_REINIT, NULL);
   pump(1);
   midi_check_plays("driver reinit");

   offs_before = midi_note_offs;
   open_menu();
   path_set(RARCH_PATH_CORE_LAST, core_path);
   menu_st->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
   pump(1);
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && !runloop_is_content_switching(),
         "the close did not finish within %u frames", LOAD_FRAMES);
   pump(2);
   CHECK(midi_note_offs == offs_before + 1,
         "the core's note-off at unload reached the device %u time(s)",
         midi_note_offs - offs_before);
   CHECK(!midi_driver_output_enabled() && midi_opens == midi_frees,
         "after the close the MIDI output is %s, opened %u freed %u",
         midi_driver_output_enabled() ? "open" : "shut",
         midi_opens, midi_frees);

   /* Start Core, as the menu would: a core that does not ask */
   {
      content_ctx_info_t content_info = {0};
      CHECK(task_push_start_current_core(&content_info),
            "Start Core was not started");
      n = run_load(log, LOAD_FRAMES);
      CHECK(n < LOAD_FRAMES && core_is_up()
            && runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY,
            "Start Core did not go through");
      pump(2);
   }
   CHECK(!midi_driver_output_enabled() && midi_opens == midi_frees,
         "for a core that never asked the MIDI output is %s, opened %u "
         "freed %u", midi_driver_output_enabled() ? "open" : "shut",
         midi_opens, midi_frees);

   if (failures == had)
      fprintf(stderr, "[pass] midi requested lane: the device plays across"
            " a staged load and a reinit, takes the note-off at unload,"
            " and is shut for a core that does not ask\n");
}


#if defined(HAVE_DYNAMIC)
static void harness_sibling(char *s, size_t len, const char *name)
{
   const char *slash = strrchr(core_path, '/');
   snprintf(s, len, "%.*s/%s",
         slash ? (int)(slash - core_path) : 1, slash ? core_path : ".", name);
}

/* What LOAD_CORE asks of a core before loading it is kept, keyed by
 * its file's size and modification time: a core already asked is not
 * opened again, a changed file is, and the record outlives the
 * session. The running core is never asked: what it declared comes
 * from the running state, and nothing is kept for it. */
static unsigned sibling_env_sets(dylib_t lib)
{
   unsigned (*fn)(void) = lib
      ? (unsigned (*)(void))dylib_proc(lib, "harness_core_env_sets") : NULL;
   return fn ? fn() : 0;
}

static bool cache_names(const char *cache_file, const char *needle)
{
   void   *buf = NULL;
   int64_t len = 0;
   bool    hit;
   if (!filestream_read_file(cache_file, &buf, &len) || !buf)
      return false;
   hit = strstr((const char*)buf, needle) != NULL;
   free(buf);
   return hit;
}

static void lane_probe_cached(void)
{
   struct retro_system_info info;
   char cache_file[600];
   char sibling[600];
   char stamp[600];
   int64_t mtime = 0;
   bool no_game  = false;
   unsigned before;
   unsigned had = failures;
   dylib_t lib;

   snprintf(cache_file, sizeof(cache_file), "%s/core_probe.cache", harness_dir);
   harness_sibling(sibling, sizeof(sibling), "harness_core_nohw.so");
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the core did not come up");

   /* The running core is not asked again, and not kept */
   before = core_export("harness_core_env_sets");
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload was not started");
   CHECK(core_export("harness_core_env_sets") == before,
         "the push asked the running core (%u calls, not %u)",
         core_export("harness_core_env_sets"), before);
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the reload did not go through");

   runloop_core_probe_cache_free();
   remove(cache_file);
   before = core_export("harness_core_env_sets");
   CHECK(libretro_get_system_info(core_path, &info, &no_game),
         "the running core was not probed");
   CHECK(core_export("harness_core_env_sets") == before,
         "the probe asked the running core (%u calls, not %u)",
         core_export("harness_core_env_sets"), before);
   CHECK(!cache_names(cache_file, core_path),
         "a record was kept for the running core");

   /* A core that is not running, held open here so its count lasts
    * across the probe's own open and close */
   CHECK((lib = dylib_load(sibling)) != NULL, "could not open %s", sibling);
   before = sibling_env_sets(lib);
   CHECK(libretro_get_system_info(sibling, &info, &no_game),
         "%s was not probed", sibling);
   CHECK(sibling_env_sets(lib) > before,
         "the probe did not ask %s", sibling);
   CHECK(cache_names(cache_file, sibling), "no record of %s in %s",
         sibling, cache_file);

   before = sibling_env_sets(lib);
   CHECK(libretro_get_system_info(sibling, &info, &no_game),
         "%s was not probed again", sibling);
   CHECK(sibling_env_sets(lib) == before,
         "a core already asked was asked again (%u calls, not %u)",
         sibling_env_sets(lib), before);

   /* A changed file is asked again, and its record rewritten */
   CHECK(path_get_mtime(sibling, &mtime), "no mtime for %s", sibling);
   CHECK(path_set_mtime(sibling, mtime + 10), "could not touch %s", sibling);
   snprintf(stamp, sizeof(stamp), "\t%" PRId64 "\t", mtime + 10);
   before = sibling_env_sets(lib);
   CHECK(libretro_get_system_info(sibling, &info, &no_game),
         "the changed %s was not probed", sibling);
   CHECK(sibling_env_sets(lib) > before,
         "the changed core was not asked again");
   CHECK(cache_names(cache_file, stamp),
         "the record in %s does not hold the new mtime", cache_file);

   /* The record comes back from disk */
   runloop_core_probe_cache_free();
   before = sibling_env_sets(lib);
   CHECK(libretro_get_system_info(sibling, &info, &no_game),
         "%s was not probed after the records were dropped", sibling);
   CHECK(sibling_env_sets(lib) == before,
         "the record was not read back from %s", cache_file);

   path_set_mtime(sibling, mtime);
   dylib_close(lib);

   /* The probes named the sibling: the running core's names again */
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load after the probes was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the load after the probes did not go through");

   if (failures == had)
      fprintf(stderr, "[pass] probe-cached lane\n");
}

#if defined(HAVE_MENU)
/* The menu's read-ahead of content follows the core being loaded: its
 * need_fullpath and its own content info overrides, not those of the
 * core still running when the load is pushed. */
static void lane_prefetch_follows_new_core(void)
{
   content_ctx_info_t info;
   char nohw[600];
   char game[600];
   FILE *f;
   unsigned had = failures;

   harness_sibling(nohw, sizeof(nohw), "harness_core_nohw.so");
   snprintf(game, sizeof(game), "%s/game.fpath", harness_dir);
   if ((f = fopen(game, "wb")))
   {
      fputs("harness content", f);
      fclose(f);
   }
   memset(&info, 0, sizeof(info));
   open_menu();

   /* Running: the core with no overrides.  Loading: the one that takes
    * .fpath as a path - nothing to read ahead. */
   CHECK(task_push_load_contentless_core_from_menu(nohw),
         "the software core's load was not started");
   pump(LOAD_FRAMES);
   CHECK(task_push_load_content_with_new_core_from_menu(core_path, game,
            &info, CORE_TYPE_PLAIN, NULL, NULL),
         "the load of .fpath content was not started");
   CHECK(!(content_state_get_ptr()->flags & CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING),
         "content the new core takes as a path was read ahead");
   pump(LOAD_FRAMES * 4);
   CHECK(core_is_up(), "the load of .fpath content did not go through");

   /* Running: the core that overrides .fpath.  Loading: one that reads
    * it into memory - read ahead. */
   memset(&info, 0, sizeof(info));
   CHECK(task_push_load_content_with_new_core_from_menu(nohw, game,
            &info, CORE_TYPE_PLAIN, NULL, NULL),
         "the second load of .fpath content was not started");
   CHECK(content_state_get_ptr()->flags & CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING,
          "content the new core reads into memory was not read ahead");
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   {
      const char *roms[2];
      roms[0] = game;
      roms[1] = game;
      CHECK(!task_push_load_session_with_core(nohw, roms, 2, NULL, NULL, NULL),
             "session validation was accepted during a deferred content load");
   }
#endif
   /* Stop at the handoff, before the staged load reads its input. */
   {
      unsigned frames = LOAD_FRAMES * 4;
      content_state_t *state = content_state_get_ptr();
      while ((state->flags & CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING) && frames--)
         pump(1);
      CHECK(state->prefetch_count == 1 && state->prefetch[0],
            "deferred load lost its prefetched entry before the read");
   }
   pump(LOAD_FRAMES * 4);
   CHECK(core_is_up(), "the second load of .fpath content did not go through");

   CHECK(!content_state_get_ptr()->prefetch_count,
         "finished load retained a prefetch entry");
   remove(game);
   if (failures == had)
      fprintf(stderr, "[pass] prefetch-follows-new-core lane\n");
}
#endif
#endif

#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU) && defined(HAVE_COMPRESSION)
static void zip_put16(unsigned char *p, unsigned v)
{
   p[0] = (unsigned char)(v & 0xff);
   p[1] = (unsigned char)((v >> 8) & 0xff);
}

static void zip_put32(unsigned char *p, uint32_t v)
{
   zip_put16(p,     (unsigned)(v & 0xffff));
   zip_put16(p + 2, (unsigned)(v >> 16));
}

/* A zip archive holding one stored (uncompressed) entry */
static long zip_write_stored(const char *path, const char *name,
      const char *data)
{
   unsigned char lh[30];
   unsigned char cd[46];
   unsigned char eocd[22];
   size_t   name_len = strlen(name);
   size_t   data_len = strlen(data);
   uint32_t crc      = encoding_crc32(0, (const uint8_t*)data, data_len);
   long     cd_off   = (long)(sizeof(lh) + name_len + data_len);
   long     total;
   FILE    *f;

   memset(lh, 0, sizeof(lh));
   zip_put32(lh,      0x04034b50);
   zip_put16(lh + 4,  10);
   zip_put32(lh + 14, crc);
   zip_put32(lh + 18, (uint32_t)data_len);
   zip_put32(lh + 22, (uint32_t)data_len);
   zip_put16(lh + 26, (unsigned)name_len);

   memset(cd, 0, sizeof(cd));
   zip_put32(cd,      0x02014b50);
   zip_put16(cd + 4,  10);
   zip_put16(cd + 6,  10);
   zip_put32(cd + 16, crc);
   zip_put32(cd + 20, (uint32_t)data_len);
   zip_put32(cd + 24, (uint32_t)data_len);
   zip_put16(cd + 28, (unsigned)name_len);

   memset(eocd, 0, sizeof(eocd));
   zip_put32(eocd,      0x06054b50);
   zip_put16(eocd + 8,  1);
   zip_put16(eocd + 10, 1);
   zip_put32(eocd + 12, (uint32_t)(sizeof(cd) + name_len));
   zip_put32(eocd + 16, (uint32_t)cd_off);

   total = cd_off + (long)(sizeof(cd) + name_len + sizeof(eocd));
   if (!(f = fopen(path, "wb")))
      return 0;
   fwrite(lh,   1, sizeof(lh), f);
   fwrite(name, 1, name_len,   f);
   fwrite(data, 1, data_len,   f);
   fwrite(cd,   1, sizeof(cd), f);
   fwrite(name, 1, name_len,   f);
   fwrite(eocd, 1, sizeof(eocd), f);
   fclose(f);
   return total;
}

static long zip_write_stored_two(const char *path,
      const char *name1, const char *data1,
      const char *name2, const char *data2)
{
   unsigned char lh1[30], lh2[30], cd1[46], cd2[46], eocd[22];
   size_t   nlen1   = strlen(name1);
   size_t   dlen1   = strlen(data1);
   size_t   nlen2   = strlen(name2);
   size_t   dlen2   = strlen(data2);
   uint32_t crc1    = encoding_crc32(0, (const uint8_t*)data1, dlen1);
   uint32_t crc2    = encoding_crc32(0, (const uint8_t*)data2, dlen2);
   long     lh2_off = (long)(sizeof(lh1) + nlen1 + dlen1);
   long     cd_off  = lh2_off + (long)(sizeof(lh2) + nlen2 + dlen2);
   long     cd_size = (long)(sizeof(cd1) + nlen1 + sizeof(cd2) + nlen2);
   FILE    *f;

   memset(lh1, 0, sizeof(lh1));
   zip_put32(lh1,      0x04034b50);
   zip_put16(lh1 + 4,  10);
   zip_put32(lh1 + 14, crc1);
   zip_put32(lh1 + 18, (uint32_t)dlen1);
   zip_put32(lh1 + 22, (uint32_t)dlen1);
   zip_put16(lh1 + 26, (unsigned)nlen1);

   memset(lh2, 0, sizeof(lh2));
   zip_put32(lh2,      0x04034b50);
   zip_put16(lh2 + 4,  10);
   zip_put32(lh2 + 14, crc2);
   zip_put32(lh2 + 18, (uint32_t)dlen2);
   zip_put32(lh2 + 22, (uint32_t)dlen2);
   zip_put16(lh2 + 26, (unsigned)nlen2);

   memset(cd1, 0, sizeof(cd1));
   zip_put32(cd1,      0x02014b50);
   zip_put16(cd1 + 4,  10);
   zip_put16(cd1 + 6,  10);
   zip_put32(cd1 + 16, crc1);
   zip_put32(cd1 + 20, (uint32_t)dlen1);
   zip_put32(cd1 + 24, (uint32_t)dlen1);
   zip_put16(cd1 + 28, (unsigned)nlen1);

   memset(cd2, 0, sizeof(cd2));
   zip_put32(cd2,      0x02014b50);
   zip_put16(cd2 + 4,  10);
   zip_put16(cd2 + 6,  10);
   zip_put32(cd2 + 16, crc2);
   zip_put32(cd2 + 20, (uint32_t)dlen2);
   zip_put32(cd2 + 24, (uint32_t)dlen2);
   zip_put16(cd2 + 28, (unsigned)nlen2);
   zip_put32(cd2 + 42, (uint32_t)lh2_off);

   memset(eocd, 0, sizeof(eocd));
   zip_put32(eocd,      0x06054b50);
   zip_put16(eocd + 8,  2);
   zip_put16(eocd + 10, 2);
   zip_put32(eocd + 12, (uint32_t)cd_size);
   zip_put32(eocd + 16, (uint32_t)cd_off);

   if (!(f = fopen(path, "wb")))
      return 0;
   fwrite(lh1,   1, sizeof(lh1),  f);
   fwrite(name1, 1, nlen1,        f);
   fwrite(data1, 1, dlen1,        f);
   fwrite(lh2,   1, sizeof(lh2),  f);
   fwrite(name2, 1, nlen2,        f);
   fwrite(data2, 1, dlen2,        f);
   fwrite(cd1,   1, sizeof(cd1),  f);
   fwrite(name1, 1, nlen1,        f);
   fwrite(cd2,   1, sizeof(cd2),  f);
   fwrite(name2, 1, nlen2,        f);
   fwrite(eocd,  1, sizeof(eocd), f);
   fclose(f);
   return cd_off + cd_size + (long)sizeof(eocd);
}

/* A bare archive is handed whole to a core that blocks extraction,
 * and its first entry is extracted for one that does not. */
static void lane_block_extract_archive(void)
{
   content_ctx_info_t info;
   char bx[600];
   char nohw[600];
   char game[600];
   static const char member[] = "harness member data\n";
   unsigned had = failures;
   long zip_size;

   harness_sibling(bx,   sizeof(bx),   "harness_core_bx.so");
   harness_sibling(nohw, sizeof(nohw), "harness_core_nohw.so");
   snprintf(game, sizeof(game), "%s/game.zip", harness_dir);
   zip_size = zip_write_stored_two(game, "game.bin", member, "GAME.bin", "second");
   CHECK(zip_size > 0, "the archive could not be written");
   open_menu();

   memset(&info, 0, sizeof(info));
   CHECK(task_push_load_content_with_new_core_from_menu(bx, game,
            &info, CORE_TYPE_PLAIN, NULL, NULL),
         "the block_extract core's load was not started");
   pump(LOAD_FRAMES * 4);
   CHECK(core_is_up(), "the block_extract core's load did not go through");
   CHECK(core_export("harness_core_game_size") == (unsigned)zip_size,
         "the block_extract core was handed %u bytes, not the %ld byte archive",
         core_export("harness_core_game_size"), zip_size);
   CHECK(core_export("harness_core_game_first") == 'P',
         "the block_extract core was not handed the archive itself");

   open_menu();
   memset(&info, 0, sizeof(info));
   CHECK(task_push_load_content_with_new_core_from_menu(nohw, game,
            &info, CORE_TYPE_PLAIN, NULL, NULL),
         "the extracting core's load was not started");
   pump(LOAD_FRAMES * 4);
   CHECK(core_is_up(), "the extracting core's load did not go through");
   CHECK(core_export("harness_core_game_size") == (unsigned)(sizeof(member) - 1),
         "the extracting core was handed %u bytes, not the %u byte entry",
         core_export("harness_core_game_size"), (unsigned)(sizeof(member) - 1));
   CHECK(core_export("harness_core_game_first") == 'h',
         "the extracting core was not handed the archive's entry");

   remove(game);
   if (failures == had)
      fprintf(stderr, "[pass] block-extract-archive lane\n");
}
#endif

#ifdef HAVE_DYNAMIC
struct session_load_result
{
   const char *error;
   unsigned calls;
   bool up;
};

static void session_load_reply(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   struct session_load_result *result =
      (struct session_load_result*)user_data;
   (void)task;
   (void)task_data;
   result->calls++;
   result->error = error;
   result->up = core_session_up();
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
static bool session_wait_up(unsigned frames)
{
   unsigned i;
   for (i = 0; i < frames; i++)
   {
      if (!task_content_load_pending() && core_session_up())
         return true;
      pump(1);
   }
   return !task_content_load_pending() && core_session_up();
}

#ifdef HAVE_MENU
static bool session_menu_copy_file(const char *dst_path, const char *src_path);

static void session_firmware_dup_id(const char *core,
      const char *const *roms)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   core_info_list_t *list = NULL;
   char dup_dir[432];
   char dup_info[432];
   char dup_cores[2][464];
   FILE *file;
   bool cache_supported = false;
   unsigned k, i;

   snprintf(dup_dir, sizeof(dup_dir), "%s/dup_fw_cores", harness_dir);
   snprintf(dup_info, sizeof(dup_info), "%s/dup_core.info", harness_dir);
   snprintf(dup_cores[0], sizeof(dup_cores[0]), "%s/dup_core_a.so", dup_dir);
   snprintf(dup_cores[1], sizeof(dup_cores[1]), "%s/dup_core_b.so", dup_dir);

   CHECK(path_mkdir(dup_dir), "session firmware dup id: could not create dir");
   file = fopen(dup_info, "wb");
   CHECK(file, "session firmware dup id: could not create core info");
   if (!file)
   {
      rmdir(dup_dir);
      return;
   }
   fputs("display_name = \"Dup Firmware Core\"\nsupported_extensions = \"bin\"\n"
         "firmware_count = \"1\"\nfirmware0_path = \"missing-dup-firmware.bin\"\n"
         "firmware0_desc = \"Missing dup firmware\"\nfirmware0_opt = \"false\"\n",
         file);
   fclose(file);

   if (     session_menu_copy_file(dup_cores[0], core)
         && session_menu_copy_file(dup_cores[1], core))
   {
      for (k = 0; k < 2; k++)
      {
         struct session_load_result result = {0};
         core_info_deinit_list();
         core_info_init_list(harness_dir, dup_dir,
               "so|dll", false, false, &cache_supported);
         CHECK(core_info_get_list(&list) && list && list->count == 2
               && list->list[0].firmware_count == 1
               && list->list[1].firmware_count == 1,
               "session firmware dup id (%u): expected 2 indexed sibling cores",
               k);
         CHECK(task_push_load_session_with_core(dup_cores[k], roms, 2, NULL,
                   session_load_reply, &result),
               "session firmware dup id (%u): launch was not queued", k);
         for (i = 0; i < 600 && !result.calls
               && menu_st->dialog_st.confirm_msg != MSG_CORE_FIRMWARE_MISSING;
               i++)
            pump(1);
         CHECK(i < 600
               && menu_st->dialog_st.confirm_msg == MSG_CORE_FIRMWARE_MISSING
               && !result.calls,
               "session firmware dup id (%u): sibling %s skipped firmware prompt",
               k, dup_cores[k]);
         if (menu_st->dialog_st.confirm_msg == MSG_CORE_FIRMWARE_MISSING)
            menu_dialog_confirm_clear(menu_st);
         else
            command_event(CMD_EVENT_UNLOAD_CORE, NULL);
         pump(LOAD_FRAMES);
         CHECK(!task_content_load_pending() && !core_session_pending(),
               "session firmware dup id (%u): launch did not retire", k);
      }
   }
   else
      CHECK(false, "session firmware dup id: could not copy sibling cores");

   remove(dup_cores[0]);
   remove(dup_cores[1]);
   remove(dup_info);
   rmdir(dup_dir);
}

static void lane_session_firmware_close(const char *core,
      const char *const *roms)
{
   settings_t *settings = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   struct session_load_result result = {0};
   core_info_t *info = NULL;
   char core_dir[600];
   char info_path[600];
   char external_core[600];
   FILE *file;
   bool cache_supported = false;
   bool enabled = settings->bools.core_firmware_notification_enable;
   unsigned i;

   snprintf(info_path, sizeof(info_path), "%s/harness_core.info", harness_dir);
   file = fopen(info_path, "wb");
   CHECK(file, "session firmware Close: could not create core info");
   if (!file)
      return;
   fputs("display_name = \"Harness NoHW\"\nsupported_extensions = \"bin\"\n"
         "firmware_count = \"1\"\nfirmware0_path = \"missing-session-firmware.bin\"\n"
         "firmware0_desc = \"Missing session firmware\"\nfirmware0_opt = \"false\"\n", file);
   fclose(file);
   fill_pathname_basedir(core_dir, core, sizeof(core_dir));
   core_info_deinit_list();
   core_info_init_list(harness_dir, core_dir,
         "so|dll", false, false, &cache_supported);
   if (!core_info_find(core, &info) || !info || info->firmware_count != 1)
   {
      CHECK(false, "session firmware Close: no baseline entry for %s", core);
      remove(info_path);
      return;
   }
   configuration_set_bool(settings, settings->bools.core_firmware_notification_enable, true);

   content_add_subsystem(roms[0]);
   CHECK(task_push_load_session_with_core(core, roms, 2, NULL,
             session_load_reply, &result),
         "session firmware Cancel: launch was not queued");
   for (i = 0; i < 600 && menu_st->dialog_st.confirm_msg != MSG_CORE_FIRMWARE_MISSING; i++)
      pump(1);
   CHECK(i < 600 && content_get_subsystem_rom_id() == 1
         && string_is_equal(content_get_subsystem_rom(0), roms[0]),
         "session firmware Cancel: prompt dropped the staged subsystem ROM");
   menu_dialog_confirm_clear(menu_st);
   pump(LOAD_FRAMES);
   CHECK(result.calls == 1 && result.error && !task_content_load_pending()
         && content_get_subsystem_rom_id() == 1
         && string_is_equal(content_get_subsystem_rom(0), roms[0]),
         "session firmware Cancel: staged subsystem ROM did not survive cancellation");
   content_clear_subsystem();
   result.calls = 0;

   /* Stale RUNLOOP_FLAG_HAS_SET_CORE with a non-plain type must not suppress
    * the firmware prompt for a session's explicit core. */
   runloop_set_current_core_type(CORE_TYPE_DUMMY, true);
   CHECK(task_push_load_session_with_core(core, roms, 2, NULL,
             session_load_reply, &result),
         "session firmware stale core type: launch was not queued");
   for (i = 0; i < 600 && !result.calls
         && menu_st->dialog_st.confirm_msg != MSG_CORE_FIRMWARE_MISSING; i++)
      pump(1);
   CHECK(i < 600 && menu_st->dialog_st.confirm_msg == MSG_CORE_FIRMWARE_MISSING
         && !result.calls,
         "session firmware stale core type: stale CORE_TYPE_DUMMY skipped firmware prompt");
   if (menu_st->dialog_st.confirm_msg == MSG_CORE_FIRMWARE_MISSING)
      menu_dialog_confirm_clear(menu_st);
   else
      command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   pump(LOAD_FRAMES);
   runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_HAS_SET_CORE;
   CHECK(!task_content_load_pending() && !core_session_pending(),
         "session firmware stale core type: launch did not retire");
   result.calls = 0;

   CHECK(task_push_load_session_with_core(core, roms, 2, NULL,
             session_load_reply, &result),
         "session firmware Close: launch was not queued");
   for (i = 0; i < 600 && menu_st->dialog_st.confirm_msg != MSG_CORE_FIRMWARE_MISSING; i++)
      pump(1);
   CHECK(i < 600 && runloop_is_content_switching() && !result.calls,
         "session firmware Close: firmware prompt did not hold the launch");
   CHECK(command_event(CMD_EVENT_CLOSE_CONTENT, NULL)
         && command_event(CMD_EVENT_CLOSE_CONTENT, NULL),
         "session firmware Close: close was refused");
   pump(LOAD_FRAMES);
   CHECK(menu_st->dialog_st.confirm_msg != MSG_CORE_FIRMWARE_MISSING
         && !runloop_is_content_switching() && !task_content_load_pending()
         && !core_session_pending() && result.calls == 1 && result.error && !result.up,
         "session firmware Close: dialog=%u switching=%d pending=%d replies=%u",
         menu_st->dialog_st.confirm_msg, (int)runloop_is_content_switching(),
         (int)task_content_load_pending(), result.calls);
   /* Retire a failed regression before returning its callback storage. */
   if (menu_st->dialog_st.confirm_msg == MSG_CORE_FIRMWARE_MISSING)
   {
      menu_dialog_confirm_clear(menu_st);
      pump(LOAD_FRAMES);
   }
   result.calls = 0;
   menu_dialog_confirm_set(menu_st, MSG_UNKNOWN, CMD_EVENT_QUIT);
   CHECK(task_push_load_session_with_core(core, roms, 2, NULL,
             session_load_reply, &result),
         "session firmware Close: launch behind another prompt was not queued");
   for (i = 0; i < 600 && !runloop_is_content_switching(); i++)
      pump(1);
   pump(LOAD_FRAMES);
   CHECK(i < 600 && runloop_is_content_switching()
         && menu_st->dialog_st.confirm_cmd == CMD_EVENT_QUIT
         && menu_st->dialog_st.confirm_msg != MSG_CORE_FIRMWARE_MISSING
         && !result.calls,
         "session firmware Close: unrelated prompt did not hold the launch");
   command_event(CMD_EVENT_CLOSE_CONTENT, NULL);
   pump(LOAD_FRAMES);
   CHECK(menu_st->dialog_st.confirm_cmd == CMD_EVENT_QUIT
         && !task_content_load_pending() && result.calls == 1 && result.error,
         "session firmware Close: unrelated prompt was lost or blocked cancellation");
   menu_dialog_confirm_clear(menu_st);
   if (task_content_load_pending())
   {
      pump(LOAD_FRAMES);
      if (menu_st->dialog_st.confirm_msg == MSG_CORE_FIRMWARE_MISSING)
      {
         menu_dialog_confirm_clear(menu_st);
         pump(LOAD_FRAMES);
      }
   }

   snprintf(external_core, sizeof(external_core), "%s/%s",
         harness_dir, path_basename(core));
   if (session_menu_copy_file(external_core, core))
   {
      result.calls = 0;
      CHECK(task_push_load_session_with_core(external_core, roms, 2, NULL,
                session_load_reply, &result),
            "session firmware identity: external launch was not queued");
      for (i = 0; i < 600 && !result.calls
            && menu_st->dialog_st.confirm_msg != MSG_CORE_FIRMWARE_MISSING; i++)
         pump(1);
      CHECK(menu_st->dialog_st.confirm_msg != MSG_CORE_FIRMWARE_MISSING,
            "session firmware identity: external core got the installed core's prompt");
      CHECK(result.calls == 1 && !result.error && result.up
            && string_is_equal(path_get(RARCH_PATH_CORE), external_core),
            "session firmware identity: external core did not start");
      if (menu_st->dialog_st.confirm_msg == MSG_CORE_FIRMWARE_MISSING)
      {
         menu_dialog_confirm_clear(menu_st);
         pump(LOAD_FRAMES);
      }
      command_event(CMD_EVENT_UNLOAD_CORE, NULL);
      pump(LOAD_FRAMES);
      remove(external_core);
   }
   else
      CHECK(false, "session firmware identity: could not copy external core");

   session_firmware_dup_id(core, roms);

   core_info_deinit_list();
   command_event(CMD_EVENT_CORE_INFO_INIT, NULL);
   configuration_set_bool(settings, settings->bools.core_firmware_notification_enable, enabled);
   remove(info_path);
}

#ifdef HAVE_THREADS
static struct
{
   retro_eventcount_t event;
   retro_atomic_int_t phase;
   const char *last_rom;
} session_quit_probe;

static void session_quit_notify(int phase)
{
   retro_atomic_store_release_int(&session_quit_probe.phase, phase);
   retro_eventcount_notify(&session_quit_probe.event);
}

static bool session_quit_wait(int phase)
{
   const retro_time_t deadline = cpu_features_get_time_usec() + 2000000;
   for (;;)
   {
      int key = retro_eventcount_prepare_wait(&session_quit_probe.event);
      if (retro_atomic_load_acquire_int(&session_quit_probe.phase) >= phase)
      {
         retro_eventcount_cancel_wait(&session_quit_probe.event);
         return true;
      }
      if (!retro_eventcount_commit_wait_timeout(&session_quit_probe.event,
               key, deadline - cpu_features_get_time_usec()))
         return false;
   }
}

static void session_quit_fence(retro_task_t *task)
{
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      session_quit_notify(2);
}

static int32_t session_quit_stat(const char *path, int64_t *size)
{
   int32_t flags = retro_vfs_stat_64_impl(path, size);
   if (string_is_equal(path, session_quit_probe.last_rom))
      session_quit_notify(1);
   return flags;
}

static void session_quit_before_core(const char *core, const char *const *roms)
{
   static char marker_env[600];
   char marker[560];
   unsigned phase, i;
   snprintf(marker, sizeof(marker), "%s/session-quit-init", harness_dir);
   snprintf(marker_env, sizeof(marker_env), "HARNESS_CORE_INIT_MARKER=%s", marker);
   CHECK(putenv(marker_env) == 0 && !path_is_valid(marker),
         "session quit before core: could not arm init marker");
   for (phase = 0; phase < 2; phase++)
   {
      struct session_load_result result = {0};
      CHECK(task_push_load_session_with_core(core, roms, 2, NULL,
                session_load_reply, &result),
            "session quit before core: launch was not queued");
      for (i = 0; i < 600 && !result.calls; i++)
      {
         if (runloop_is_content_switching() && !core_session_pending()
               && (phase == 0 || !runloop_is_inited()))
            break;
         pump(1);
      }
      CHECK(i < 600 && !result.calls && task_content_load_pending()
            && !path_is_valid(marker),
            "session quit before core (%u): did not reach cancellation window", phase);
      retroarch_drain_tasks_for_exit();
      CHECK(result.calls == 1 && result.error && !result.up
            && !task_content_load_pending() && !runloop_is_content_switching()
            && !core_session_pending() && !path_is_valid(marker)
            && (!runloop_is_inited() ||
                (phase == 0 && runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY)),
            "session quit before core (%u): drain restarted a core or did not retire once (init=%d)",
            phase, (int)path_is_valid(marker));
      if (path_is_valid(marker))
      {
         remove(marker);
         break;
      }
   }
   putenv((char*)"HARNESS_CORE_INIT_MARKER=");
}

static void lane_session_validation_quit(const char *core,
      const char *const *roms)
{
   struct session_load_result result = {0};
   struct retro_vfs_interface iface = {0};
   struct retro_vfs_interface_info vfs = {0};
   retro_task_t *fence;
   unsigned i;

   CHECK(task_queue_is_threaded(), "session quit: worker unavailable");
   if (!task_queue_is_threaded())
      return;
   if (!retro_eventcount_init(&session_quit_probe.event))
   {
      CHECK(false, "session quit: could not initialize publication event");
      return;
   }
   fence = task_init();
   CHECK(fence, "session quit: could not allocate worker fence");
   if (!fence)
   {
      retro_eventcount_free(&session_quit_probe.event);
      return;
   }
   session_quit_probe.last_rom     = roms[1];
   fence->handler                  = session_quit_fence;
   fence->flags                    = RETRO_TASK_FLG_MUTE;
   iface.stat_64                   = session_quit_stat;
   iface.stat                      = retro_vfs_stat_impl;
   iface.mkdir                     = retro_vfs_mkdir_impl;
   vfs.required_interface_version  = 4;
   vfs.iface                       = &iface;
   path_vfs_init(&vfs);
   CHECK(task_push_load_session_with_core(core, roms, 2, NULL,
             session_load_reply, &result),
         "session quit: validation was not queued");
   if (session_quit_wait(1) && task_queue_push(fence))
   {
      /* This task runs on the same worker after validation returns,
       * proving publication without retiring the validation callback. */
      CHECK(session_quit_wait(2) && result.calls == 0 && task_content_load_pending(),
            "session quit: worker did not publish an unretired result");
      fence = NULL;
   }
   else
      CHECK(false, "session quit: could not fence validation's final ROM check");
   retroarch_drain_tasks_for_exit();
   vfs.iface = NULL;
   path_vfs_init(&vfs);
   free(fence);
   retro_eventcount_free(&session_quit_probe.event);
   CHECK(result.calls == 1 && result.error,
         "session quit: drain launched the already validated request");
   CHECK(!task_content_load_pending() && !runloop_is_content_switching()
         && core_session_pending() == 0,
         "session quit: drain switched content");

   session_quit_before_core(core, roms);

   result.calls = 0;
   CHECK(task_push_load_session_with_core(core, roms, 2, NULL,
             session_load_reply, &result),
         "session quit: staged launch was not queued");
   for (i = 0; i < 600 && !result.calls; i++)
   {
      if (core_session_pending() && core_is_up() && !runloop_is_inited())
         break;
      pump(1);
   }
   CHECK(i < 600 && !result.calls && task_content_load_pending(),
         "session quit: did not reach the window before drivers");
   CHECK(command_event(CMD_EVENT_UNLOAD_CORE, NULL),
         "session quit: could not defer unload before drivers");
   retroarch_drain_tasks_for_exit();
   CHECK(result.calls == 1 && result.error && !result.up
         && !task_content_load_pending() && !runloop_is_content_switching()
         && core_session_pending() == 2 && !core_session_up(),
         "session quit: drain retried the deferred unload or ran the cancelled session");
}
#endif

static int32_t session_budget_stat(const char *path, int64_t *size)
{
   if (string_is_equal(path, session_budget_probe.first))
   {
      session_budget_probe.first_checks++;
      retro_sleep(10);
   }
   if (string_is_equal(path, session_budget_probe.second))
      session_budget_probe.second_checks++;
   return retro_vfs_stat_64_impl(path, size);
}

static void session_budget_probe_vfs(const char *const *roms)
{
   struct retro_vfs_interface iface = {0};
   struct retro_vfs_interface_info vfs = {0};
   if (roms)
   {
      iface.stat_64 = session_budget_stat;
      iface.stat = retro_vfs_stat_impl;
      iface.mkdir = retro_vfs_mkdir_impl;
      vfs.required_interface_version = 4;
      vfs.iface = &iface;
      session_budget_probe.first = roms[0];
      session_budget_probe.second = roms[1];
      session_budget_probe.first_checks = 0;
      session_budget_probe.second_checks = 0;
   }
   path_vfs_init(&vfs);
}

static void lane_session_validation_close(const char *core,
      const char *const *roms, bool valid)
{
   struct session_load_result result = {0};
   struct menu_state *menu_st = menu_state_get_ptr();
   bool check_io = !valid && !task_queue_is_threaded();
   unsigned i;

   open_menu();
   if (check_io)
      session_budget_probe_vfs(roms);
   CHECK(task_push_load_session_with_core(core, roms, 2, NULL,
             session_load_reply, &result),
          "session close: validation was not queued");
   if (valid)
   {
      /* A close can be requested before the next menu iteration. */
      menu_st->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
      task_queue_check();
   }
   else
      command_event(CMD_EVENT_CLOSE_CONTENT, NULL);
   if (check_io)
   {
      task_queue_check();
      session_budget_probe_vfs(NULL);
      CHECK(!session_budget_probe.first_checks && !session_budget_probe.second_checks,
            "session close: revoked validation started ROM I/O (%u, %u checks)",
            session_budget_probe.first_checks, session_budget_probe.second_checks);
   }
   for (i = 0; i < LOAD_FRAMES && (task_content_load_pending()
            || (menu_st->flags & MENU_ST_FLAG_PENDING_CLOSE_CONTENT)); i++)
      pump(1);
   CHECK(result.calls == 1 && result.error,
         "session close: close let a valid replacement launch");
   CHECK(!task_content_load_pending()
         && !(menu_st->flags & MENU_ST_FLAG_PENDING_CLOSE_CONTENT)
         && runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY,
         "session close: close was lost during validation");
   if (valid)
   {
      bool load_dummy_core = false;
      result.calls = 0;
      CHECK(task_push_load_session_with_core(core, roms, 2, NULL,
                session_load_reply, &result),
             "session close: second validation was not queued");
      /* A direct unload does not queue a dummy stage. The cancelled
       * validation can retire with the replacement already reserved. */
      CHECK(command_event(CMD_EVENT_UNLOAD_CORE, &load_dummy_core)
            && result.calls == 0,
            "session close: direct unload retired validation inline");
      CHECK(task_push_load_session_with_core(core, roms, 2, NULL, NULL, NULL),
            "session close: replacement could not be requested after close");
      CHECK(session_wait_up(600), "session close: stale close killed replacement");
      CHECK(result.calls == 1 && result.error,
            "session close: revoked validation launched over its replacement");
      pump(3);
      CHECK(core_session_up() && core_session_pending() == 2,
            "session close: replacement did not stay up");
   }
}

static void lane_session_validation_budget(const char *core,
      const char *const *roms)
{
   if (task_queue_is_threaded())
   {
      CHECK(false, "session budget: expected regular queue");
      return;
   }
   session_budget_probe_vfs(roms);
   CHECK(task_push_load_session_with_core(core, roms, 2, NULL, NULL, NULL),
         "session budget: validation was not queued");
   task_queue_check();
   CHECK(session_budget_probe.first_checks == 1
         && session_budget_probe.second_checks == 0
         && task_content_load_pending() && !runloop_is_content_switching(),
         "session budget: second ROM ran in the exhausted slice");
   session_budget_probe_vfs(NULL);
   CHECK(session_wait_up(600), "session budget: yielded validation did not finish");
}

static void lane_session_validation_review(const char *which)
{
   char nohw[600];
   char first[600];
   char second[600];
   const char *roms[2];
   FILE *file;

   harness_sibling(nohw, sizeof(nohw), "harness_core_nohw.so");
   snprintf(first, sizeof(first), "%s/validation-a.bin", harness_dir);
   snprintf(second, sizeof(second), "%s/validation-b.bin", harness_dir);
   if ((file = fopen(first, "wb")))
   {
      fputs("first ROM", file);
      fclose(file);
   }
   if (!string_is_equal(which, "session-close-invalid")
         && (file = fopen(second, "wb")))
   {
      fputs("second ROM", file);
      fclose(file);
   }
   roms[0] = first;
   roms[1] = second;
   if (string_is_equal(which, "session-quit"))
#ifdef HAVE_THREADS
      lane_session_validation_quit(nohw, roms);
#else
      CHECK(false, "session quit: worker unavailable");
#endif
   else if (string_is_equal(which, "session-budget"))
      lane_session_validation_budget(nohw, roms);
   else
      lane_session_validation_close(nohw, roms,
            string_is_equal(which, "session-close-valid"));
}
#endif
#endif

/* Refusal isolation, 2/3/4-ROM session launches, session-to-session
 * reload, in-flight refusal, and history skip via
 * task_push_load_session_with_core(). */
static void lane_session_load(void)
{
   content_ctx_info_t ci;
   char nohw[600];
   char rom_a[600];
   char rom_b[600];
   char missing_rom[600];
   char dash_rom[64];
   const char *roms2[2];
   const char *roms3[3];
   const char *roms4[4];
   const char *roms5[5];
   const char *missing_roms[2];
   char *running_core;
   char *running_content;
   struct session_load_result result = {0};
   FILE *f;
   unsigned had = failures;
   unsigned runs_before, runs_after;
#ifdef HAVE_MENU
   settings_t *settings   = config_get_ptr();
   bool hist_enabled      = settings->bools.history_list_enable;
   size_t hist_before     = 0;
#endif

   harness_sibling(nohw, sizeof(nohw), "harness_core_nohw.so");
   snprintf(rom_a, sizeof(rom_a), "%s/session_a.bin", harness_dir);
   snprintf(rom_b, sizeof(rom_b), "%s/session_b.bin", harness_dir);
   snprintf(missing_rom, sizeof(missing_rom), "%s/session_missing.bin", harness_dir);
   snprintf(dash_rom, sizeof(dash_rom), "-session-%ld.bin", (long)getpid());
   if ((f = fopen(rom_a, "wb")))
   {
      fputs("rom a", f);
      fclose(f);
   }
   if ((f = fopen(rom_b, "wb")))
   {
      fputs("rom b", f);
      fclose(f);
   }
   f = fopen(dash_rom, "wb");
   CHECK(f, "session lane: could not write dash-prefixed ROM");
   if (f)
   {
      fputs("dash rom", f);
      fclose(f);
   }
   remove(missing_rom);

   roms2[0] = rom_a;
   roms2[1] = dash_rom;
   roms3[0] = rom_a;
   roms3[1] = rom_b;
   roms3[2] = dash_rom;
   roms4[0] = rom_a;
   roms4[1] = rom_b;
   roms4[2] = rom_a;
   roms4[3] = dash_rom;
   roms5[0] = rom_a;
   roms5[1] = rom_b;
   roms5[2] = rom_a;
   roms5[3] = rom_b;
   roms5[4] = rom_a;
   missing_roms[0] = rom_a;
   missing_roms[1] = missing_rom;

   memset(&ci, 0, sizeof(ci));

   /* Ensure single-console harness_core is running cleanly first. */
   open_menu();
   CHECK(task_push_load_content_with_new_core_from_menu(core_path, rom_a,
             &ci, CORE_TYPE_PLAIN, NULL, NULL),
          "session lane: baseline core load was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up() && core_session_pending() == 0,
          "session lane: baseline single core did not start");
   running_core = strdup(path_get(RARCH_PATH_CORE));
   running_content = strdup(path_get(RARCH_PATH_CONTENT));
   CHECK(running_core && *running_core && running_content && *running_content,
          "session lane: baseline did not set live paths");

   /* 1. Refusal isolation: invalid requests fail without disturbing
    * the running core. */
   CHECK(!task_push_load_session_with_core("", roms2, 2, &ci,
             session_load_reply, &result),
          "session lane: empty core was accepted");
   CHECK(!task_push_load_session_with_core(nohw, NULL, 2, &ci,
             session_load_reply, &result),
          "session lane: NULL ROM list was accepted");
   CHECK(!task_push_load_session_with_core(nohw, roms2, 1, &ci, NULL, NULL),
         "session lane: count 1 was accepted");
   CHECK(!task_push_load_session_with_core(nohw, roms5, 5, &ci, NULL, NULL),
         "session lane: count 5 was accepted");
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   missing_roms[1] = "";
   CHECK(!task_push_load_session_with_core(nohw, missing_roms, 2, &ci,
             session_load_reply, &result),
          "session lane: empty ROM path was accepted");
   missing_roms[1] = missing_rom;
   CHECK(!task_content_load_pending() && result.calls == 0,
          "session lane: malformed request queued work or called back");
   CHECK(task_push_load_session_with_core(nohw, missing_roms, 2, &ci,
             session_load_reply, &result),
          "session lane: missing ROM was not queued for validation");
   CHECK(task_content_load_pending() && result.calls == 0,
          "session lane: validation did not reserve a pending load");
   CHECK(!task_push_load_session_with_core(nohw, roms2, 2, &ci, NULL, NULL),
          "session lane: duplicate was accepted during validation");
   pump(LOAD_FRAMES);
   CHECK(result.calls == 1 && string_is_equal(result.error,
             msg_hash_to_str(MSG_SESSION_INVALID_CONTENT)),
          "session lane: invalid file did not complete with one error");
   missing_roms[1] = harness_dir;
   result.calls = 0;
   CHECK(task_push_load_session_with_core(nohw, missing_roms, 2, &ci,
             session_load_reply, &result),
          "session lane: directory was not queued for validation");
   pump(LOAD_FRAMES);
   CHECK(result.calls == 1 && string_is_equal(result.error,
             msg_hash_to_str(MSG_SESSION_INVALID_CONTENT))
         && !task_content_load_pending()
         && string_is_equal(path_get(RARCH_PATH_CORE), running_core)
         && string_is_equal(path_get(RARCH_PATH_CONTENT), running_content),
          "session lane: directory was not rejected before switching");
#if defined(HAVE_MENU) && defined(HAVE_COMPRESSION)
   {
      struct session_zip_paths
      {
         char zip[600];
         char missing_member[640];
      };
      struct session_zip_paths *paths =
         (struct session_zip_paths*)malloc(sizeof(*paths));
      CHECK(paths, "session lane: could not allocate ZIP fixture paths");
      if (paths)
      {
         snprintf(paths->zip, sizeof(paths->zip), "%s/session.zip", harness_dir);
         snprintf(paths->missing_member, sizeof(paths->missing_member),
               "%s#missing.bin", paths->zip);
         CHECK(zip_write_stored(paths->zip, "exists.bin", "ROM") > 0,
                "session lane: could not write ZIP fixture");
         missing_roms[1] = paths->missing_member;
         result.calls = 0;
         CHECK(task_push_load_session_with_core(nohw, missing_roms, 2, NULL,
                   session_load_reply, &result),
                "session lane: missing ZIP member was not queued");
         pump(LOAD_FRAMES);
         CHECK(result.calls == 1 && string_is_equal(result.error,
                   msg_hash_to_str(MSG_SESSION_INVALID_CONTENT)),
                "session lane: absent ZIP member did not complete with one error");
         remove(paths->zip);
         free(paths);
      }
   }
#endif
   if (!task_queue_is_threaded())
   {
      result.calls = 0;
      CHECK(task_push_load_session_with_core(nohw, roms2, 2, &ci,
                session_load_reply, &result),
             "session lane: could not queue request for cancellation");
      task_queue_reset();
      pump(LOAD_FRAMES);
      CHECK(result.calls == 1 && result.error,
             "session lane: cancelled validation did not complete once");
   }
#ifdef HAVE_NETWORKING
   result.calls = 0;
   CHECK(task_push_load_session_with_core(nohw, roms2, 2, &ci,
             session_load_reply, &result),
          "session lane: could not queue request before enabling netplay");
   CHECK(netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL),
          "session lane: could not enable netplay during validation");
   pump(LOAD_FRAMES);
   CHECK(result.calls == 1 && string_is_equal(result.error,
             msg_hash_to_str(MSG_SESSION_NETPLAY)),
          "session lane: validation did not recheck launch eligibility");
   netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
   {
      const char *replacement[2];
      unsigned i;
      replacement[0] = rom_b;
      replacement[1] = rom_a;
      result.calls = 0;
      content_add_subsystem(rom_a);
      CHECK(task_push_load_session_with_core(nohw, replacement, 2, &ci,
                session_load_reply, &result),
            "session netplay: could not queue the replacement");
      for (i = 0; i < LOAD_FRAMES && !runloop_is_content_switching() && !result.calls; i++)
      {
         task_queue_check();
         if (task_queue_is_threaded())
            retro_sleep(1);
      }
      CHECK(runloop_is_content_switching() && runloop_is_inited()
            && !core_session_pending() && !result.calls
            && string_is_equal(path_get(RARCH_PATH_CONTENT), rom_b),
            "session netplay: did not reach the stage between validation and teardown");
      CHECK(netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL),
            "session netplay: could not enable netplay after validation");
      pump(LOAD_FRAMES);
      CHECK(result.calls == 1 && string_is_equal(result.error,
                msg_hash_to_str(MSG_SESSION_NETPLAY)) && !result.up,
            "session netplay: got %u callbacks, last error %s", result.calls,
            result.error ? result.error : "(none)");
      CHECK(core_is_up() && runloop_is_inited()
            && runloop_state_get_ptr()->current_core_type == CORE_TYPE_PLAIN
            && string_is_equal(path_get(RARCH_PATH_CORE), running_core)
            && string_is_equal(path_get(RARCH_PATH_CONTENT), running_content),
            "session netplay: running game did not survive (%s)",
            path_get(RARCH_PATH_CONTENT));
      netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
      pump(10);
      CHECK(result.calls == 1 && !core_session_pending()
            && !task_content_load_pending() && !runloop_is_content_switching(),
            "session netplay: refused launch remained pending");
      CHECK(content_get_subsystem_rom_id() == 1
            && string_is_equal(content_get_subsystem_rom(0), rom_a),
            "session netplay: refused launch dropped the staged subsystem ROM");
      content_clear_subsystem();
   }
#endif
#else
   CHECK(!task_push_load_session_with_core(nohw, missing_roms, 2, &ci,
             session_load_reply, &result),
          "session lane: unsupported launch was accepted");
#endif
   CHECK(!task_content_load_pending(),
         "session lane: refused launch left a load pending");
   CHECK(core_session_pending() == 0,
         "session lane: refused launch set core_session_pending()");
   CHECK(core_is_up(),
          "session lane: refused launch stopped running core");
   CHECK(string_is_equal(path_get(RARCH_PATH_CORE), running_core)
         && string_is_equal(path_get(RARCH_PATH_CONTENT), running_content),
          "session lane: validation changed the running core or game");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   runs_before = core_export("harness_core_runs");
   pump(3);
   runs_after  = core_export("harness_core_runs");
   CHECK(runs_after > runs_before,
         "session lane: original core stopped ticking after refused launches");

#ifdef CORE_INSTANCE_HAVE_CONSOLES
   /* 2. 2-ROM, 3-ROM, 4-ROM launches + history skip + in-flight refusal */
#ifdef HAVE_MENU
   configuration_set_bool(settings, settings->bools.history_list_enable, true);
   hist_before = g_defaults.content_history
      ? playlist_size(g_defaults.content_history) : 0;
#endif

   {
      char *selected_core = strdup(nohw);
      char *selected_a    = strdup(rom_a);
      char *selected_b    = strdup(roms2[1]);
      const char *selected[2];
      content_ctx_info_t selected_info = ci;
      selected[0] = selected_a;
      selected[1] = selected_b;
      open_menu();
      content_add_subsystem(rom_b);
      result.calls = 0;
      CHECK(task_push_load_session_with_core(selected_core, selected, 2,
                &selected_info, session_load_reply, &result),
             "session lane: 2-ROM session launch failed");
      free(selected_core);
      free(selected_a);
      free(selected_b);
   }
   CHECK(task_content_load_pending(),
          "session lane: 2-ROM launch did not stage a load");
   CHECK(string_is_equal(path_get(RARCH_PATH_CORE), running_core)
         && string_is_equal(path_get(RARCH_PATH_CONTENT), running_content),
          "session lane: accepting validation already changed live paths");
   CHECK(!task_push_load_session_with_core(nohw, roms2, 2, &ci, NULL, NULL),
         "session lane: in-flight launch was not refused");
   CHECK(menu_is_up(), "session lane: menu was not open during launch");
   CHECK(session_wait_up(600),
          "session lane: 2-ROM session did not come up");
   CHECK(result.calls == 1 && !result.error && result.up,
          "session lane: success callback ran before the whole session was up");
   CHECK(!content_get_subsystem_rom_id() && !content_get_subsystem_rom(0),
         "session lane: successful session retained the old subsystem ROM");
   CHECK(string_is_equal(path_basename(path_get(RARCH_PATH_CORE)), path_basename(nohw)),
         "session lane: the explicitly selected staged core did not run");
   CHECK(core_session_pending() == 2,
         "session lane: expected 2 pending consoles, got %u",
         core_session_pending());
   CHECK(core_session_rom(0) && strcmp(core_session_rom(0), roms2[0]) == 0
         && core_session_rom(1) && strcmp(core_session_rom(1), roms2[1]) == 0,
         "session lane: 2-ROM session ROM paths did not match");
#ifdef HAVE_MENU
   CHECK((g_defaults.content_history
            ? playlist_size(g_defaults.content_history) : 0) == hist_before,
         "session lane: 2-ROM session grew content history");
#endif

   CHECK(task_push_load_session_with_core(nohw, roms3, 3, &ci, NULL, NULL),
         "session lane: 3-ROM session launch failed");
   CHECK(session_wait_up(600),
         "session lane: 3-ROM session did not come up");
   CHECK(core_session_pending() == 3,
         "session lane: expected 3 pending consoles, got %u",
         core_session_pending());
   CHECK(core_session_rom(0) && strcmp(core_session_rom(0), roms3[0]) == 0
         && core_session_rom(1) && strcmp(core_session_rom(1), roms3[1]) == 0
         && core_session_rom(2) && strcmp(core_session_rom(2), roms3[2]) == 0,
         "session lane: 3-ROM session ROM paths did not match");
#ifdef HAVE_MENU
   CHECK((g_defaults.content_history
            ? playlist_size(g_defaults.content_history) : 0) == hist_before,
         "session lane: 3-ROM session grew content history");
#endif

   CHECK(task_push_load_session_with_core(nohw, roms4, 4, &ci, NULL, NULL),
         "session lane: 4-ROM session launch failed");
   CHECK(session_wait_up(600),
         "session lane: 4-ROM session did not come up");
   CHECK(core_session_pending() == 4,
         "session lane: expected 4 pending consoles, got %u",
         core_session_pending());
   CHECK(core_session_rom(0) && strcmp(core_session_rom(0), roms4[0]) == 0
         && core_session_rom(1) && strcmp(core_session_rom(1), roms4[1]) == 0
         && core_session_rom(2) && strcmp(core_session_rom(2), roms4[2]) == 0
         && core_session_rom(3) && strcmp(core_session_rom(3), roms4[3]) == 0,
         "session lane: 4-ROM session ROM paths did not match");
#ifdef HAVE_MENU
   CHECK((g_defaults.content_history
            ? playlist_size(g_defaults.content_history) : 0) == hist_before,
         "session lane: 4-ROM session grew content history");
   configuration_set_bool(settings, settings->bools.history_list_enable,
         hist_enabled);
#endif

   f = fopen(rom_b, "wb");
   CHECK(f, "session lane: could not write rejected ROM");
   if (f)
   {
      fputs("!rejected", f);
      fclose(f);
   }
   roms2[1] = rom_b;
   result.calls = 0;
   open_menu();
   CHECK(task_push_load_session_with_core(nohw, roms2, 2, &ci,
             session_load_reply, &result),
          "session lane: late failure was not queued");
   {
      unsigned i;
      bool saw_replacement = false;
      for (i = 0; i < 600 && (task_content_load_pending()
               || core_session_pending()); i++)
      {
         if (result.calls && task_content_load_pending())
         {
            saw_replacement = true;
            CHECK(task_content_session_load_pending(),
                  "session lane: replacement dummy lost the session reservation");
         }
         pump(1);
      }
      CHECK(saw_replacement, "session lane: replacement dummy was not observed");
   }
   CHECK(result.calls == 1 && result.error && !result.up
         && !task_content_load_pending() && !task_content_session_load_pending()
         && !core_session_pending(),
          "session lane: console 2 rejection did not complete once with failure");

   {
      unsigned phase;
      unsigned frame;
      const char *phases[] = { "before core load", "before drivers", "after drivers" };
      CHECK(task_push_load_content_with_new_core_from_menu(core_path, rom_a,
                &ci, CORE_TYPE_PLAIN, NULL, NULL),
            "session unload: single-console baseline was not queued");
      for (frame = 0; frame < 600 && (task_content_load_pending()
               || (content_get_flags() & CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING)); frame++)
         pump(1);
      CHECK(frame < 600 && core_is_up()
            && runloop_state_get_ptr()->current_core_type == CORE_TYPE_PLAIN,
            "session unload: single-console baseline did not start");
      for (phase = 0; phase < ARRAY_SIZE(phases); phase++)
      {
         unsigned i;
         bool reached = false;
         bool came_up = false;
         bool orphaned = false;
         result.calls = 0;
         CHECK(task_push_load_session_with_core(nohw, roms3, 3, &ci,
                   session_load_reply, &result),
               "session unload (%s): launch was not queued", phases[phase]);
         for (i = 0; i < 600 && !result.calls; i++)
         {
            if (runloop_is_content_switching())
               reached = phase == 0 ? !core_session_pending()
                  : phase == 1 ? core_session_pending() && core_is_up()
                        && !runloop_is_inited()
                  : task_content_session_waiting();
            if (reached)
               break;
            pump(1);
         }
         CHECK(reached && task_content_load_pending() && !result.calls,
               "session unload (%s): did not reach the requested phase", phases[phase]);
         CHECK(command_event(CMD_EVENT_UNLOAD_CORE, NULL),
               "session unload (%s): unload was refused", phases[phase]);
         if (phase == 1)
            CHECK(command_event(CMD_EVENT_UNLOAD_CORE, NULL),
                  "session unload (%s): duplicate request was refused", phases[phase]);
         for (i = 0; i < 600; i++)
         {
            pump(1);
            came_up |= core_session_up();
            orphaned |= core_session_pending() && !task_content_load_pending();
            if (i >= LOAD_FRAMES && !task_content_load_pending()
                  && !core_session_pending())
               break;
         }
         CHECK(!orphaned && !came_up
               && result.calls == 1 && result.error && !result.up
               && !task_content_load_pending() && !core_session_pending()
               && !runloop_is_content_switching()
               && runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY,
               "session unload (%s): expected one failure and a closed session "
               "(calls=%u, error=%s, orphaned=%d, up=%d, consoles=%u, core type=%d)",
               phases[phase], result.calls, result.error ? result.error : "none",
               (int)orphaned, (int)came_up, core_session_pending(),
               (int)runloop_state_get_ptr()->current_core_type);
      }
   }

#ifdef HAVE_MENU
   roms2[1] = dash_rom;
   lane_session_firmware_close(nohw, roms2);
#endif

   /* Return to single-console core_path for subsequent lanes. */
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "session lane: could not restore single-console core");
   pump(LOAD_FRAMES);
   CHECK(core_is_up() && core_session_pending() == 0,
         "session lane: single-console restore failed");
#endif

   free(running_core);
   free(running_content);
   remove(rom_a);
   remove(rom_b);
   remove(dash_rom);
   if (failures == had)
      fprintf(stderr, "[pass] session-load lane\n");
}
#endif

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
static void session_setup_dup_id(const char *src_core)
{
   core_info_list_t *list = NULL;
   char dup_dir[432];
   char dup_info[432];
   char dup_cores[2][464];
   char ext_core[432];
   FILE *file;
   bool cache_supported = false;
   unsigned k;

   snprintf(dup_dir, sizeof(dup_dir), "%s/dup_menu_cores", harness_dir);
   snprintf(dup_info, sizeof(dup_info), "%s/sessdup.info", harness_dir);
   snprintf(dup_cores[0], sizeof(dup_cores[0]), "%s/sessdup_a.so", dup_dir);
   snprintf(dup_cores[1], sizeof(dup_cores[1]), "%s/sessdup_b.so", dup_dir);
   snprintf(ext_core, sizeof(ext_core), "%s/sessdup_a.so", harness_dir);

   CHECK(path_mkdir(dup_dir), "session setup dup id: could not create dir");
   file = fopen(dup_info, "wb");
   CHECK(file, "session setup dup id: could not create core info");
   if (!file)
   {
      rmdir(dup_dir);
      return;
   }
   fputs("display_name = \"Session Dup\"\nsupported_extensions = \"bin\"\n",
         file);
   fclose(file);

   if (     session_menu_copy_file(dup_cores[0], src_core)
         && session_menu_copy_file(dup_cores[1], src_core)
         && session_menu_copy_file(ext_core, src_core))
   {
      core_info_deinit_list();
      core_info_init_list(harness_dir, dup_dir,
            "so|dll", false, false, &cache_supported);
      CHECK(core_info_get_list(&list) && list && list->count == 2,
            "session setup dup id: expected 2 indexed sibling cores");

      for (k = 0; k < 2; k++)
      {
         menu_session_setup_set_core(dup_cores[k], NULL);
         CHECK(string_is_equal(menu_session_setup_get_core_name(), "Session Dup"),
               "session setup dup id (%u): core name got \"%s\"",
               k, menu_session_setup_get_core_name());
         CHECK(string_is_equal(menu_session_setup_supported_exts(), "bin"),
               "session setup dup id (%u): supported exts got \"%s\"",
               k, menu_session_setup_supported_exts()
                     ? menu_session_setup_supported_exts() : "(null)");

         menu_session_setup_set_core(NULL, NULL);
         CHECK(menu_session_setup_seed_from_playlist("/tmp/pl/dup.bin",
                   dup_cores[k]),
               "session setup dup id (%u): playlist seed failed", k);
         CHECK(!menu_session_setup_core_check_pending(),
               "session setup dup id (%u): installed sibling missed fast path",
               k);
         CHECK(string_is_equal(menu_session_setup_get_core_path(), dup_cores[k])
               && string_is_equal(menu_session_setup_get_core_name(),
                     "Session Dup")
               && string_is_equal(menu_session_setup_supported_exts(), "bin"),
               "session setup dup id (%u): playlist seed metadata mismatch (%s)",
               k, menu_session_setup_get_core_name());
         if (menu_session_setup_core_check_pending())
            pump(LOAD_FRAMES);
      }

      menu_session_setup_set_core(ext_core, NULL);
      CHECK(string_is_equal(menu_session_setup_get_core_name(), "sessdup_a.so")
            && !menu_session_setup_supported_exts(),
            "session setup dup id: external namesake matched installed metadata");
      menu_session_setup_set_core(NULL, NULL);
      CHECK(menu_session_setup_seed_from_playlist("/tmp/pl/dup.bin", ext_core),
            "session setup dup id: external namesake playlist seed failed");
      CHECK(menu_session_setup_core_check_pending(),
            "session setup dup id: external namesake took installed fast path");
      pump(LOAD_FRAMES);
      CHECK(string_is_equal(menu_session_setup_get_core_name(), "sessdup_a.so")
            && !menu_session_setup_supported_exts(),
            "session setup dup id: external namesake kept installed metadata");
   }
   else
      CHECK(false, "session setup dup id: could not copy sibling cores");

   menu_session_setup_clear_roms();
   menu_session_setup_set_core(NULL, NULL);
   remove(dup_cores[0]);
   remove(dup_cores[1]);
   remove(ext_core);
   remove(dup_info);
   rmdir(dup_dir);
   core_info_deinit_list();
   command_event(CMD_EVENT_CORE_INFO_INIT, NULL);
}

static void lane_session_setup_staging(void)
{
   settings_t *settings = config_get_ptr();
   char nohw[600];
   char dir_buf[512];
   char active_rom[512];
   char *saved_dir = NULL;
   const char *packed[CORE_SESSION_MAX];
   menu_displaylist_info_t info;
   menu_rows_t list = {0};
   menu_rows_t core_list = {0};
   content_ctx_info_t ci = {0};
   FILE *file;
   unsigned had = failures;
   unsigned k;
   enum rarch_core_type saved_core_type;
   const char *running_core = NULL;
   const char *rom0 = "/tmp/sess_dir0/game_a.gb";
   const char *rom1 = "/tmp/sess_dir1/game_b.gb";
   const char *rom2 = "/tmp/sess_dir2/game_c.gb";
   const char *rom3 = "/tmp/sess_dir3/game_d.gb";
   const char *arch = "/tmp/sess_arch/game.zip#inner/red.gb";

   snprintf(active_rom, sizeof(active_rom), "%s/active.bin", harness_dir);
   file = fopen(active_rom, "wb");
   CHECK(file, "session setup: could not write the running ROM");
   if (!file)
      return;
   fputs("running ROM", file);
   fclose(file);
   open_menu();
   CHECK(task_push_load_content_with_new_core_from_menu(core_path, active_rom,
            &ci, CORE_TYPE_PLAIN, NULL, NULL),
         "session setup: baseline core load failed");
   pump(LOAD_FRAMES);
   CHECK(core_is_up() && runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY,
         "session setup: running core is dummy");
   running_core = path_get(RARCH_PATH_CORE);
   CHECK(running_core && *running_core,
         "session setup: running core path is empty");

   harness_sibling(nohw, sizeof(nohw), "harness_core_nohw.so");
   saved_dir = strdup(settings->paths.directory_menu_content);

   /* 1. Auto-seeding from running core when empty, without clobbering. */
   menu_session_setup_set_core(NULL, NULL);
   menu_session_setup_clear_roms();
   CHECK(menu_session_setup_get_core_path()[0] == '\0',
         "session setup: core path not cleared");
   /* A built-in core leaves the last plain core in RARCH_PATH_CORE. */
   saved_core_type = runloop_state_get_ptr()->current_core_type;
   runloop_state_get_ptr()->current_core_type = CORE_TYPE_IMAGEVIEWER;
   menu_session_setup_seed_from_running_core();
   runloop_state_get_ptr()->current_core_type = saved_core_type;
   CHECK(menu_session_setup_get_core_path()[0] == '\0',
         "session setup: seeded from a built-in core (%s)",
         menu_session_setup_get_core_path());
   menu_session_setup_seed_from_running_core();
   CHECK(string_is_equal(menu_session_setup_get_core_path(), running_core),
         "session setup: did not auto-seed running core (%s vs %s)",
         menu_session_setup_get_core_path(), running_core ? running_core : "(null)");
   CHECK(menu_session_setup_get_core_name()[0] != '\0',
         "session setup: auto-seeded core name is empty");

   menu_session_setup_set_core(nohw, "Custom NoHW Core");
   menu_session_setup_seed_from_running_core();
   CHECK(string_is_equal(menu_session_setup_get_core_path(), nohw)
         && string_is_equal(menu_session_setup_get_core_name(), "Custom NoHW Core"),
         "session setup: seed_from_running_core clobbered existing core");

   /* 2. Sparse packing + active slot + core swap preserves staged ROMs. */
   menu_session_setup_set_active_slot(2);
   CHECK(menu_session_setup_get_active_slot() == 2,
         "session setup: active slot not set to 2");
   menu_session_setup_set_active_slot(CORE_SESSION_MAX);
   CHECK(menu_session_setup_get_active_slot() == 2,
         "session setup: out-of-range active slot was accepted");

   CHECK(!menu_session_setup_set_rom(CORE_SESSION_MAX, rom0),
         "session setup: out-of-range ROM slot was accepted");
   CHECK(!menu_session_setup_set_rom(0, ""),
         "session setup: empty ROM path was accepted");
   CHECK(menu_session_setup_set_rom(0, rom0)
         && menu_session_setup_set_rom(2, rom2),
         "session setup: failed to set sparse slots 0 and 2");
   CHECK(menu_session_setup_count() == 2,
         "session setup: expected count 2, got %u",
         menu_session_setup_count());
   CHECK(menu_session_setup_pack_roms(packed, CORE_SESSION_MAX) == 2
         && strcmp(packed[0], rom0) == 0
         && strcmp(packed[1], rom2) == 0,
         "session setup: sparse pack [0, 2] did not preserve ascending order");

   /* Core swap must preserve staged ROMs. */
   menu_session_setup_set_core(core_path, NULL);
   CHECK(string_is_equal(menu_session_setup_get_core_path(), core_path)
         && menu_session_setup_count() == 2
         && strcmp(menu_session_setup_get_rom(0), rom0) == 0
         && strcmp(menu_session_setup_get_rom(2), rom2) == 0,
         "session setup: core swap clobbered staged ROMs");

   menu_session_setup_clear_rom(0);
   CHECK(menu_session_setup_count() == 1,
         "session setup: clearing slot 0 did not yield count 1");
   CHECK(menu_session_setup_pack_roms(packed, CORE_SESSION_MAX) == 1
         && strcmp(packed[0], rom2) == 0,
         "session setup: pack after clearing slot 0 did not shift to slot 2");

   /* 3. Archive basename handling. */
   CHECK(strcmp(menu_session_setup_rom_basename("dir/game.zip#inner/red.gb"), "red.gb") == 0,
         "session setup: archive member basename failed (%s)",
         menu_session_setup_rom_basename("dir/game.zip#inner/red.gb"));
   CHECK(strcmp(menu_session_setup_rom_basename("dir/blue.gb"), "blue.gb") == 0,
         "session setup: plain basename failed (%s)",
         menu_session_setup_rom_basename("dir/blue.gb"));
   CHECK(strcmp(menu_session_setup_rom_basename(""), "") == 0
         && strcmp(menu_session_setup_rom_basename(NULL), "") == 0,
         "session setup: empty/NULL rom_basename failed");

   /* 4. Browse directory resolution (#member stripping & fallback). */
   menu_session_setup_clear_roms();
   CHECK(menu_session_setup_set_rom(0, arch)
         && menu_session_setup_set_rom(2, rom2),
         "session setup: failed to stage archive + rom2");
   CHECK(strcmp(menu_session_setup_browse_dir(0, dir_buf, sizeof(dir_buf)),
            "/tmp/sess_arch/") == 0,
         "session setup: archive browse_dir got \"%s\"", dir_buf);
   CHECK(strcmp(menu_session_setup_browse_dir(1, dir_buf, sizeof(dir_buf)),
            "/tmp/sess_dir2/") == 0,
         "session setup: fallback browse_dir to recent slot got \"%s\"", dir_buf);
   menu_session_setup_clear_roms();
   strlcpy(settings->paths.directory_menu_content, "/tmp/fallback_menu_content",
         sizeof(settings->paths.directory_menu_content));
   CHECK(strcmp(menu_session_setup_browse_dir(1, dir_buf, sizeof(dir_buf)),
            "/tmp/fallback_menu_content") == 0,
         "session setup: browse_dir fallback to directory_menu_content failed (%s)",
         dir_buf);
   CHECK(menu_session_setup_set_rom(0, "game_rel.gb"),
         "session setup: failed to stage slash-less ROM");
   CHECK(strcmp(menu_session_setup_browse_dir(0, dir_buf, sizeof(dir_buf)),
            "/tmp/fallback_menu_content") == 0,
         "session setup: slash-less ROM browse_dir got \"%s\"", dir_buf);
   menu_session_setup_clear_roms();

   /* 5. Playlist seeding. */
   CHECK(menu_session_setup_set_rom(0, rom0)
         && menu_session_setup_set_rom(1, rom1)
         && menu_session_setup_set_rom(2, rom2),
         "session setup: failed to stage 3 ROMs before playlist seed");
   menu_session_setup_set_core(nohw, NULL);
   CHECK(menu_session_setup_seed_from_playlist("/tmp/pl/game1.gb", FILE_PATH_DETECT),
         "session setup: seed_from_playlist with DETECT failed");
   CHECK(menu_session_setup_count() == 1
         && strcmp(menu_session_setup_get_rom(0), "/tmp/pl/game1.gb") == 0
         && menu_session_setup_get_rom(1)[0] == '\0'
         && menu_session_setup_get_rom(2)[0] == '\0'
         && string_is_equal(menu_session_setup_get_core_path(), running_core),
         "session setup: playlist DETECT did not clear old slots or stale core");

   menu_session_setup_set_core(nohw, NULL);
   CHECK(menu_session_setup_seed_from_playlist("/tmp/pl/game2.gb", "builtin"),
         "session setup: seed_from_playlist with builtin failed");
   CHECK(menu_session_setup_count() == 1
         && strcmp(menu_session_setup_get_rom(0), "/tmp/pl/game2.gb") == 0
         && string_is_equal(menu_session_setup_get_core_path(), running_core),
         "session setup: playlist builtin did not clear stale core");

   menu_session_setup_set_core(NULL, NULL);
   CHECK(menu_session_setup_seed_from_playlist("/tmp/pl/game3.gb", FILE_PATH_DETECT),
         "session setup: seed_from_playlist with empty core + DETECT failed");
   CHECK(string_is_equal(menu_session_setup_get_core_path(), running_core),
         "session setup: playlist DETECT did not auto-seed running core");

   CHECK(menu_session_setup_seed_from_playlist("/tmp/pl/game4.gb",
            "/missing/deleted_libretro.so"),
         "session setup: seed_from_playlist with deleted core failed");
   pump(LOAD_FRAMES);
   menu_session_setup_seed_from_running_core();
   CHECK(!*menu_session_setup_get_core_path()
         && strcmp(menu_session_setup_get_rom(0), "/tmp/pl/game4.gb") == 0,
         "session setup: deleted playlist core prevented a fresh core choice");

   {
      playlist_config_t *cfg = (playlist_config_t*)calloc(1, sizeof(*cfg));
      menu_handle_t *menu = menu_state_get_ptr()->driver_data;
      struct playlist_entry entry = {0};
      bool found = false;
      CHECK(cfg && menu, "session setup: missing playlist or menu state");
      if (cfg && menu)
      {
         snprintf(dir_buf, sizeof(dir_buf), "%s/active.lpl", harness_dir);
         playlist_config_set_path(cfg, dir_buf);
         cfg->capacity = 1;
         CHECK(playlist_init_cached(cfg), "session setup: could not open playlist");
         entry.path      = active_rom;
         entry.core_path = (char*)FILE_PATH_DETECT;
         entry.core_name = (char*)FILE_PATH_DETECT;
         CHECK(playlist_push(playlist_get_cached(), &entry),
               "session setup: could not add the running ROM to its playlist");
         menu->rpl_entry_selection_ptr = 0;
         strlcpy(menu->deferred_path, active_rom, sizeof(menu->deferred_path));
         menu_displaylist_info_init(&info);
         info.list = &list;
         CHECK(menu_displaylist_ctl(DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS, &info, settings),
               "session setup: could not open the running entry's actions");
         for (k = 0; k < list.size; k++)
            if (string_is_equal(list.list[k].label,
                     MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT_STR))
               found = true;
         CHECK(found, "session setup: already-playing entry has no Start Session action");
         menu_displaylist_info_free(&info);
         menu_entries_clear(&list);
         playlist_free_cached();
         menu->deferred_path[0] = '\0';
      }
      free(cfg);
   }

   /* 6. DISPLAYLIST_SESSION_SETUP generation & filebrowser_clear_type(). */
   menu_session_setup_clear_roms();
   menu_session_setup_set_core(NULL, NULL);
   filebrowser_set_type(FILEBROWSER_SELECT_FILE_SESSION);
   menu_displaylist_info_init(&info);
   info.list = &list;
   CHECK(menu_displaylist_ctl(DISPLAYLIST_SESSION_SETUP, &info, settings),
         "session setup: DISPLAYLIST_SESSION_SETUP failed (0 ROMs)");
   CHECK(filebrowser_get_type() == FILEBROWSER_NONE,
         "session setup: DISPLAYLIST_SESSION_SETUP did not clear filebrowser_type");
   CHECK(string_is_equal(menu_session_setup_get_core_path(), running_core),
         "session setup: DISPLAYLIST_SESSION_SETUP did not auto-seed core");
   CHECK(list.size == 5,
         "session setup: expected 5 rows with 0 ROMs, got %u",
         (unsigned)list.size);
   if (list.size == 5)
   {
      menu_file_list_cbs_t *cbs0 = (menu_file_list_cbs_t*)list.list[0].actiondata;
      CHECK(list.list[0].type == MENU_SETTINGS_SESSION_CORE
            && cbs0 && cbs0->enum_idx == MENU_ENUM_LABEL_SESSION_CORE,
            "session setup: row 0 is not SESSION_CORE");
      for (k = 0; k < CORE_SESSION_MAX; k++)
      {
         char expected[32];
         menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list.list[1 + k].actiondata;
         snprintf(expected, sizeof(expected), "Console %u", k + 1);
         CHECK(list.list[1 + k].type == MENU_SETTINGS_SESSION_SLOT_BASE + k
               && cbs && cbs->enum_idx == MENU_ENUM_LABEL_SESSION_ADD_ROM
               && list.list[1 + k].path
               && strcmp(list.list[1 + k].path, expected) == 0,
               "session setup: slot row %u mismatch (%s, type %u)",
               k, list.list[1 + k].path ? list.list[1 + k].path : "(null)",
               list.list[1 + k].type);
      }
   }
   menu_displaylist_info_free(&info);

   /* 1 staged ROM -> adds Clear All (6 rows). */
   CHECK(menu_session_setup_set_rom(0, rom0), "session setup: stage rom0 failed");
   menu_displaylist_info_init(&info);
   info.list = &list;
   CHECK(menu_displaylist_ctl(DISPLAYLIST_SESSION_SETUP, &info, settings),
         "session setup: DISPLAYLIST_SESSION_SETUP failed (1 ROM)");
   CHECK(list.size == 6,
         "session setup: expected 6 rows with 1 ROM, got %u",
         (unsigned)list.size);
   if (list.size == 6)
   {
      menu_file_list_cbs_t *cbs5 = (menu_file_list_cbs_t*)list.list[5].actiondata;
      CHECK(list.list[5].type == MENU_SETTINGS_SESSION_CLEAR
            && cbs5 && cbs5->enum_idx == MENU_ENUM_LABEL_SESSION_CLEAR,
            "session setup: row 5 with 1 ROM is not Clear All");
   }
   menu_displaylist_info_free(&info);

   /* 2 staged ROMs (sparse 0 and 3) -> Clear All + Start Session (7 rows). */
   CHECK(menu_session_setup_set_rom(3, rom3), "session setup: stage rom3 failed");
   menu_displaylist_info_init(&info);
   info.list = &list;
   CHECK(menu_displaylist_ctl(DISPLAYLIST_SESSION_SETUP, &info, settings),
         "session setup: DISPLAYLIST_SESSION_SETUP failed (2 ROMs)");
   CHECK(list.size == 7,
         "session setup: expected 7 rows with 2 ROMs, got %u",
         (unsigned)list.size);
   if (list.size == 7)
   {
      menu_file_list_cbs_t *cbs5 = (menu_file_list_cbs_t*)list.list[5].actiondata;
      menu_file_list_cbs_t *cbs6 = (menu_file_list_cbs_t*)list.list[6].actiondata;
      CHECK(list.list[5].type == MENU_SETTINGS_SESSION_CLEAR
            && cbs5 && cbs5->enum_idx == MENU_ENUM_LABEL_SESSION_CLEAR,
            "session setup: row 5 with 2 ROMs is not Clear All");
      CHECK(list.list[6].type == MENU_SETTINGS_SESSION_START
            && cbs6 && cbs6->enum_idx == MENU_ENUM_LABEL_SESSION_START,
            "session setup: row 6 with 2 ROMs is not Start Session");
   }
   menu_displaylist_info_free(&info);

   /* 7. DISPLAYLIST_SESSION_CORE_LIST builds without error. */
   menu_displaylist_info_init(&info);
   info.list = &core_list;
   CHECK(menu_displaylist_ctl(DISPLAYLIST_SESSION_CORE_LIST, &info, settings),
         "session setup: DISPLAYLIST_SESSION_CORE_LIST failed");
   CHECK(core_list.size >= 1,
         "session setup: DISPLAYLIST_SESSION_CORE_LIST returned 0 rows");
   menu_displaylist_info_free(&info);

   /* 8. Duplicate core_file_id exact-path metadata resolution. */
   session_setup_dup_id(core_path);

   menu_rows_deinitialize(&list);
   menu_rows_deinitialize(&core_list);
   if (saved_dir)
   {
      strlcpy(settings->paths.directory_menu_content, saved_dir,
            sizeof(settings->paths.directory_menu_content));
      free(saved_dir);
   }
   menu_session_setup_clear_roms();
   menu_session_setup_set_core(NULL, NULL);
   filebrowser_clear_type();
   remove(active_rom);

   if (failures == had)
      fprintf(stderr, "[pass] session-setup-staging lane\n");
}

static menu_rows_t *session_menu_selection_buf(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   return menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
}

static const char *session_menu_top_label(void)
{
   const char *label = NULL;
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   return label ? label : "";
}

static void session_menu_press(size_t i, enum menu_action action, bool wait_idle);

static void session_menu_press_path(size_t row, const char *path)
{
   struct menu_row *item = &session_menu_selection_buf()->list[row];
   char *replacement = strdup(path);
   CHECK(replacement, "session picker limit: could not replace fixture row path");
   if (!replacement)
      return;
   free(item->path);
   item->path = replacement;
   session_menu_press(row, MENU_ACTION_OK, false);
}

static void session_menu_check_file_path_limits(size_t row, bool archive)
{
   menu_handle_t *menu = menu_state_get_ptr()->driver_data;
   char *top = strdup(session_menu_top_label());
   char *long_path = malloc(PATH_MAX_LENGTH + 1);
   unsigned slot = menu_session_setup_get_active_slot();
   unsigned i;
   CHECK(top && long_path, "session picker limit: missing fixture");
   if (!top || !long_path)
      goto end;
   memset(long_path, 'a', PATH_MAX_LENGTH);
   long_path[PATH_MAX_LENGTH] = '\0';
   for (i = 0; i < (archive ? 1u : 2u); i++)
   {
      if (archive)
      {
         strlcpy(menu->scratch2_buf, long_path, sizeof(menu->scratch2_buf));
         strlcpy(menu->scratch_buf, "game.zip", sizeof(menu->scratch_buf));
      }
      else if (i == 1)
      {
#ifdef _WIN32
         memcpy(long_path, "C:\\", 3);
#else
         long_path[0] = '/';
#endif
      }
      menu_session_setup_set_rom(slot, "kept.bin");
      if (archive)
         session_menu_press(row, MENU_ACTION_OK, false);
      else
         session_menu_press_path(row, long_path);
      CHECK(string_is_equal(menu_session_setup_get_rom(slot), "kept.bin")
            && filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION
            && string_is_equal(session_menu_top_label(), top),
            "session picker limit: %s overflow %u changed the slot or picker",
            archive ? "archive" : "plain", i);
      if (filebrowser_get_type() != FILEBROWSER_SELECT_FILE_SESSION)
         goto end;
   }
   if (archive)
   {
      menu->scratch2_buf[PATH_MAX_LENGTH - sizeof("/game.zip")] = '\0';
      session_menu_press(row, MENU_ACTION_OK, false);
   }
   else
   {
      long_path[PATH_MAX_LENGTH - 1] = '\0';
      session_menu_press_path(row, long_path);
   }
   CHECK(strlen(menu_session_setup_get_rom(slot)) == PATH_MAX_LENGTH - 1
         && (archive
            ? string_is_equal(path_basename(menu_session_setup_get_rom(slot)), "game.zip")
            : string_is_equal(menu_session_setup_get_rom(slot), long_path))
         && filebrowser_get_type() == FILEBROWSER_NONE
         && string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR),
         "session picker limit: exact-fit %s did not stage",
         archive ? "archive" : "plain");
end:
   free(long_path);
   free(top);
}

static void session_menu_wait_idle(void)
{
   unsigned i;
   for (i = 0; i < 60 && (menu_dirwalk_pending()
            || menu_displaylist_filebrowser_busy()); i++)
      pump(1);
   pump(1);
}

static size_t session_menu_open(enum menu_displaylist_ctl_state type,
      const char *label, enum msg_hash_enums label_enum, const char *path)
{
   menu_displaylist_info_t info;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf           = session_menu_selection_buf();
   menu_rows_t *menu_stack    = MENU_LIST_GET(menu_st->entries.list, 0);

   if (!buf || !menu_stack)
      return 0;
   menu_entries_clear(buf);
   menu_entries_append(menu_stack, path, label, label_enum,
         MENU_SETTING_ACTION, 0, 0, NULL);
   menu_displaylist_info_init(&info);
   info.list          = buf;
   info.path          = strdup(path);
   info.label         = strdup(label);
   info.enum_idx      = label_enum;
   info.type          = MENU_SETTING_ACTION;
   info.directory_ptr = 0;
   menu_displaylist_ctl(type, &info, config_get_ptr());
   menu_displaylist_process(&info);
   menu_displaylist_info_free(&info);
   session_menu_wait_idle();
   return buf->size;
}

static size_t session_menu_find_enum(enum msg_hash_enums enum_idx,
      unsigned want_type)
{
   menu_rows_t *buf = session_menu_selection_buf();
   size_t i;
   if (!buf)
      return (size_t)-1;
   for (i = 0; i < buf->size; i++)
   {
      menu_file_list_cbs_t *cbs =
         (menu_file_list_cbs_t*)buf->list[i].actiondata;
      if (cbs && cbs->enum_idx == enum_idx
            && (!want_type || buf->list[i].type == want_type))
         return i;
   }
   return (size_t)-1;
}

static size_t session_menu_find_path(const char *needle, unsigned want_type)
{
   menu_rows_t *buf = session_menu_selection_buf();
   size_t i;
   if (!buf)
      return (size_t)-1;
   for (i = 0; i < buf->size; i++)
   {
      const char *p = buf->list[i].path;
      if (p && strstr(p, needle)
            && (!want_type || buf->list[i].type == want_type))
         return i;
   }
   return (size_t)-1;
}

static void session_menu_read_row(size_t i,
      char *value_out, size_t value_len,
      char *sublabel_out, size_t sublabel_len)
{
   menu_rows_t *buf = session_menu_selection_buf();
   struct menu_row_view *entry;
   struct menu_row_text fields;
   char sublabel_text[MENU_LABEL_MAX_LENGTH];
   if (!buf || i >= buf->size)
   {
      if (value_out && value_len)
         value_out[0] = '\0';
      if (sublabel_out && sublabel_len)
         sublabel_out[0] = '\0';
      return;
   }
   entry = (struct menu_row_view*)calloc(1, sizeof(*entry));
   if (!entry)
      return;
   entry->sublabel_buffer = sublabel_text;
   entry->enum_idx  = MSG_UNKNOWN;
   entry->path_buffer = fields.path;
   entry->value_buffer = fields.value;
   entry->flags    |= MENU_ENTRY_FLAG_PATH_ENABLED
                    | MENU_ENTRY_FLAG_LABEL_ENABLED
                    | MENU_ENTRY_FLAG_VALUE_ENABLED;
   menu_entry_get(entry, 0, i, NULL, true);
   if (value_out && value_len)
      strlcpy(value_out, entry->value, value_len);
   if (sublabel_out && sublabel_len)
      strlcpy(sublabel_out, entry->sublabel, sublabel_len);
   free(entry);
}

static void session_menu_press(size_t i, enum menu_action action, bool wait_idle)
{
   menu_rows_t *buf           = session_menu_selection_buf();
   struct menu_row_view *entry;
   struct menu_row_text fields;
   struct menu_state *menu_st = menu_state_get_ptr();
   if (!buf || i >= buf->size)
      return;
   entry = (struct menu_row_view*)calloc(1, sizeof(*entry));
   if (!entry)
      return;
   menu_st->selection_ptr     = i;
   entry->enum_idx            = MSG_UNKNOWN;
   entry->path_buffer = fields.path;
   entry->value_buffer = fields.value;
   entry->flags              |= MENU_ENTRY_FLAG_PATH_ENABLED
                              | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(entry, 0, i, NULL, false);
   menu_entry_action(entry, i, action);
   free(entry);
   if (wait_idle)
      session_menu_wait_idle();
}

static bool session_menu_copy_file(const char *dst_path, const char *src_path)
{
   char buf[1024];
   FILE *src = fopen(src_path, "rb");
   FILE *dst = src ? fopen(dst_path, "wb") : NULL;
   bool ok   = true;
   size_t n;

   if (!src || !dst)
   {
      if (src)
         fclose(src);
      if (dst)
         fclose(dst);
      return false;
   }
   while ((n = fread(buf, 1, sizeof(buf), src)) > 0)
   {
      if (fwrite(buf, 1, n, dst) != n)
      {
         ok = false;
         break;
      }
   }
   if (ferror(src))
      ok = false;
   fclose(src);
   if (fclose(dst) != 0)
      ok = false;
   return ok;
}

#ifdef HAVE_COMPRESSION
static bool session_menu_ends_with(const char *s, const char *suffix)
{
   size_t slen = s ? strlen(s) : 0;
   size_t xlen = suffix ? strlen(suffix) : 0;
   if (!s || !suffix || slen < xlen)
      return false;
   return strcmp(s + (slen - xlen), suffix) == 0;
}

static void session_menu_check_archive_path_limits(size_t row)
{
   static const char member[] = "rom1.bin";
   menu_handle_t *menu = menu_state_get_ptr()->driver_data;
   char *top = strdup(session_menu_top_label());
   char *archive = malloc(sizeof(menu->scratch_buf));
   size_t n = sizeof(menu->scratch_buf) - 1;
   unsigned i;

   CHECK(archive && top, "session archive: fixture allocation failed");
   if (!archive || !top)
      goto end;
   memset(archive, 'a', n);
#ifdef _WIN32
   memcpy(archive, "C:\\", 3);
#else
   archive[0] = '/';
#endif
   archive[n] = '\0';
   for (i = 0; i < 3; i++)
   {
      if (i == 2)
      {
         /* The directory plus archive name overflow before joining the member. */
         archive[n - STRLEN_CONST(member)] = 'a';
         strlcpy(menu->scratch2_buf, archive, sizeof(menu->scratch2_buf));
         strlcpy(menu->scratch_buf, "game.zip", sizeof(menu->scratch_buf));
      }
      else
      {
         /* The archive fits. Either '#' or the last member byte does not. */
         if (i == 1)
            archive[n - STRLEN_CONST(member)] = '\0';
         strlcpy(menu->scratch_buf, archive, sizeof(menu->scratch_buf));
      }
      menu_session_setup_set_rom(0, "saved.bin");
      session_menu_press(row, MENU_ACTION_OK, false);
      CHECK(string_is_equal(menu_session_setup_get_rom(0), "saved.bin")
            && filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION
            && string_is_equal(session_menu_top_label(), top),
            "session archive: overflowing join %u replaced the slot or closed the picker", i);
      /* A broken pick flushes the stack and can invalidate the row. */
      if (filebrowser_get_type() != FILEBROWSER_SELECT_FILE_SESSION)
         goto end;
   }
   archive[n - STRLEN_CONST(member) - 1] = '\0';
   strlcpy(menu->scratch_buf, archive, sizeof(menu->scratch_buf));
   session_menu_press(row, MENU_ACTION_OK, false);
   CHECK(strlen(menu_session_setup_get_rom(0)) == n
         && session_menu_ends_with(menu_session_setup_get_rom(0), "#rom1.bin")
         && filebrowser_get_type() == FILEBROWSER_NONE,
         "session archive: exact-fit member did not stage and close the picker");
end:
   free(top);
   free(archive);
}

static void session_menu_check_archive_entry_limit(size_t row)
{
   char *top = strdup(session_menu_top_label());
   char *path = malloc(PATH_MAX_LENGTH + 1);
   CHECK(top && path, "session archive entry limit: missing fixture");
   if (top && path)
   {
      struct menu_row *item = &session_menu_selection_buf()->list[row];
      char *saved = item->path;
      memset(path, 'a', PATH_MAX_LENGTH);
      path[0] = '/';
      memcpy(path + PATH_MAX_LENGTH - sizeof(".zip") + 1, ".zip", sizeof(".zip"));
      item->path = path;
      session_menu_press(row, MENU_ACTION_OK, false);
      CHECK(string_is_equal(session_menu_top_label(), top),
            "session archive entry limit: opened an archive with a truncated path");
      if (string_is_equal(session_menu_top_label(), top))
         item->path = saved;
      else
      {
         free(saved);
         path = NULL;
         session_menu_press(0, MENU_ACTION_CANCEL, true);
      }
   }
   free(path);
   free(top);
}

static int (*session_menu_detect_carchive_ok(void))(const char *, const char *,
      unsigned, size_t, size_t)
{
   menu_file_list_cbs_t cbs;
   memset(&cbs, 0, sizeof(cbs));
   cbs.enum_idx = MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN;
   menu_cbs_init_bind_ok(&cbs, "rom1.bin",
         MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR,
         FILE_TYPE_IN_CARCHIVE, 0,
         MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR,
         STRLEN_CONST(MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR));
   return cbs.action_ok;
}
#endif

static void session_menu_media_probe(settings_t *settings, bool saved_media_play,
      const char *sub_img
#ifdef HAVE_COMPRESSION
      , const char *media_zip
      , int (*detect_ok)(const char *, const char *, unsigned, size_t, size_t)
#endif
      )
{
   size_t row, r_sub;
#ifdef HAVE_COMPRESSION
   size_t r_zip, r_open;
#endif
   int (*wall_ok)(const char *, const char *, unsigned, size_t, size_t)  = NULL;
   int (*plain_ok)(const char *, const char *, unsigned, size_t, size_t) = NULL;
   int (*carch_ok)(const char *, const char *, unsigned, size_t, size_t) = NULL;
   menu_file_list_cbs_t probe_cbs;

   filebrowser_clear_type();
   memset(&probe_cbs, 0, sizeof(probe_cbs));
   probe_cbs.enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_IMAGE;
   menu_cbs_init_bind_ok(&probe_cbs, "cover.png", "", FILE_TYPE_IMAGE, 0, "", 0);
   wall_ok = probe_cbs.action_ok;
   CHECK(wall_ok != NULL, "session menu: missing wallpaper reference handler");

   configuration_set_bool(settings,
         settings->bools.menu_navigation_browser_filter_supported_extensions_enable,
         false);
   configuration_set_bool(settings,
         settings->bools.multimedia_builtin_mediaplayer_enable,
         true);
   configuration_set_bool(settings,
         settings->bools.multimedia_builtin_imageviewer_enable,
         false);
#ifdef HAVE_COMPRESSION
   CHECK(zip_write_stored_two(media_zip, "art.png", "PNG", "bgm.ogg", "OGG") > 0,
         "session menu: could not write media zip");
#endif

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE);
   if (row != (size_t)-1)
      session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION,
         "session menu: media probe did not enter session browser");

   memset(&probe_cbs, 0, sizeof(probe_cbs));
   probe_cbs.enum_idx = MSG_UNKNOWN;
   menu_cbs_init_bind_ok(&probe_cbs, "rom1.bin",
         "rom1.bin",
         FILE_TYPE_PLAIN, 0,
         MENU_ENUM_LABEL_SESSION_ADD_ROM_STR,
         STRLEN_CONST(MENU_ENUM_LABEL_SESSION_ADD_ROM_STR));
   plain_ok = probe_cbs.action_ok;
   CHECK(plain_ok != NULL, "session menu: missing plain add-rom handler");

   memset(&probe_cbs, 0, sizeof(probe_cbs));
   probe_cbs.enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_IMAGE;
   menu_cbs_init_bind_ok(&probe_cbs, "art.png",
         MENU_ENUM_LABEL_FILE_BROWSER_IMAGE_STR,
         FILE_TYPE_IMAGE, 0,
         MENU_ENUM_LABEL_SESSION_ADD_ROM_STR,
         STRLEN_CONST(MENU_ENUM_LABEL_SESSION_ADD_ROM_STR));
   CHECK(probe_cbs.action_ok == plain_ok && probe_cbs.action_ok != wall_ok,
         "session menu: FILE_TYPE_IMAGE bound wallpaper handler in session browser");

   memset(&probe_cbs, 0, sizeof(probe_cbs));
   probe_cbs.enum_idx = MSG_UNKNOWN;
   menu_cbs_init_bind_ok(&probe_cbs, "art.png",
         MENU_ENUM_LABEL_FILE_BROWSER_IMAGE_STR,
         FILE_TYPE_IN_CARCHIVE, 0,
         MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR,
         STRLEN_CONST(MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR));
   carch_ok = probe_cbs.action_ok;
   CHECK(carch_ok != NULL && carch_ok != plain_ok && carch_ok != wall_ok,
         "session menu: FILE_TYPE_IN_CARCHIVE media callback mismatch");

   r_sub = session_menu_find_path("sub", FILE_TYPE_DIRECTORY);
   CHECK(r_sub != (size_t)-1, "session menu: sub directory missing in media probe");
   if (r_sub != (size_t)-1)
   {
      size_t r_img;
      session_menu_press(r_sub, MENU_ACTION_OK, true);
      r_img = session_menu_find_path("ignored.png", 0);
      CHECK(r_img != (size_t)-1,
            "session menu: ignored.png missing when filter_ext is false");
      if (r_img != (size_t)-1)
      {
         menu_rows_t *buf = session_menu_selection_buf();
         menu_file_list_cbs_t *cbs = buf
            ? (menu_file_list_cbs_t*)buf->list[r_img].actiondata : NULL;
         CHECK(buf && buf->list[r_img].type == FILE_TYPE_PLAIN,
               "session menu: plain image in session browser got type %u",
               buf ? buf->list[r_img].type : 0);
         CHECK(cbs && cbs->action_ok == plain_ok && cbs->action_ok != wall_ok,
               "session menu: plain image in session browser bound wrong action_ok");
         session_menu_press(r_img, MENU_ACTION_OK, true);
         CHECK(string_is_equal(menu_session_setup_get_rom(0), sub_img)
               && filebrowser_get_type() == FILEBROWSER_NONE,
               "session menu: clicking ignored.png failed to stage \"%s\"",
               menu_session_setup_get_rom(0));
      }
      else
         session_menu_press(0, MENU_ACTION_CANCEL, true);
   }
   if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
      session_menu_press(0, MENU_ACTION_CANCEL, true);

#ifdef HAVE_COMPRESSION
   menu_session_setup_clear_roms();
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 1);
   if (row != (size_t)-1)
      session_menu_press(row, MENU_ACTION_OK, true);
   r_zip = session_menu_find_path("media.zip", FILE_TYPE_CARCHIVE);
   CHECK(r_zip != (size_t)-1, "session menu: media.zip not listed");
   if (r_zip != (size_t)-1)
   {
      session_menu_check_archive_entry_limit(r_zip);
      r_zip = session_menu_find_path("media.zip", FILE_TYPE_CARCHIVE);
      session_menu_press(r_zip, MENU_ACTION_OK, true);
      r_open = session_menu_find_enum(MENU_ENUM_LABEL_OPEN_ARCHIVE, 0);
      CHECK(r_open != (size_t)-1, "session menu: Open Archive missing on media.zip");
      if (r_open != (size_t)-1)
      {
         size_t r_art, r_bgm;
         session_menu_press(r_open, MENU_ACTION_OK, true);
         r_art = session_menu_find_path("art.png", 0);
         r_bgm = session_menu_find_path("bgm.ogg", 0);
         CHECK(r_art != (size_t)-1 && r_bgm != (size_t)-1,
               "session menu: media.zip members missing (%lu, %lu)",
               (unsigned long)r_art, (unsigned long)r_bgm);
         if (r_art != (size_t)-1 && r_bgm != (size_t)-1)
         {
            menu_rows_t *buf = session_menu_selection_buf();
            menu_file_list_cbs_t *art_cbs = buf
               ? (menu_file_list_cbs_t*)buf->list[r_art].actiondata : NULL;
            menu_file_list_cbs_t *bgm_cbs = buf
               ? (menu_file_list_cbs_t*)buf->list[r_bgm].actiondata : NULL;
            CHECK(buf && buf->list[r_art].type == FILE_TYPE_IN_CARCHIVE
                  && buf->list[r_bgm].type == FILE_TYPE_IN_CARCHIVE,
                  "session menu: archive media member lost FILE_TYPE_IN_CARCHIVE (%u, %u)",
                  buf ? buf->list[r_art].type : 0,
                  buf ? buf->list[r_bgm].type : 0);
            CHECK(art_cbs && art_cbs->action_ok == carch_ok
                  && art_cbs->action_ok != plain_ok
                  && art_cbs->action_ok != wall_ok
                  && art_cbs->action_ok != detect_ok,
                  "session menu: art.png in archive bound wrong action_ok");
            CHECK(bgm_cbs && bgm_cbs->action_ok == carch_ok
                  && bgm_cbs->action_ok != plain_ok
                  && bgm_cbs->action_ok != detect_ok,
                  "session menu: bgm.ogg in archive bound wrong action_ok");
            session_menu_press(r_art, MENU_ACTION_OK, true);
            CHECK(session_menu_ends_with(menu_session_setup_get_rom(1), "media.zip#art.png")
                  && filebrowser_get_type() == FILEBROWSER_NONE
                  && string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR),
                  "session menu: art.png archive pick got \"%s\" (type=%d)",
                  menu_session_setup_get_rom(1), (int)filebrowser_get_type());
         }
      }
   }
   if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
   {
      session_menu_press(0, MENU_ACTION_CANCEL, true);
      if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
         session_menu_press(0, MENU_ACTION_CANCEL, true);
      if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
         session_menu_press(0, MENU_ACTION_CANCEL, true);
   }
   remove(media_zip);
#endif
   menu_session_setup_clear_roms();
   configuration_set_bool(settings,
         settings->bools.menu_navigation_browser_filter_supported_extensions_enable,
         true);
   configuration_set_bool(settings,
         settings->bools.multimedia_builtin_mediaplayer_enable,
         saved_media_play);
   configuration_set_bool(settings,
         settings->bools.multimedia_builtin_imageviewer_enable,
         true);
}

static int32_t session_menu_unexpected_core_stat(const char *path, int64_t *size)
{
   (void)size;
   CHECK(false, "session menu: tried to stat a remote playlist core: %s", path);
   return 0;
}

static const char *session_menu_probed_core;
static unsigned session_menu_core_stats;

static int32_t session_menu_local_core_stat(const char *path, int64_t *size)
{
   if (string_is_equal(path, session_menu_probed_core))
      session_menu_core_stats++;
   return retro_vfs_stat_64_impl(path, size);
}

static void session_menu_probe_core_stat(const char *core)
{
   struct retro_vfs_interface iface = {0};
   struct retro_vfs_interface_info vfs = {0};
   if (core)
   {
      iface.stat_64 = session_menu_local_core_stat;
      iface.stat = retro_vfs_stat_impl;
      iface.mkdir = retro_vfs_mkdir_impl;
      vfs.required_interface_version = 4;
      vfs.iface = &iface;
      session_menu_probed_core = core;
      session_menu_core_stats = 0;
   }
   path_vfs_init(&vfs);
}

static void session_menu_check_external_core(const char *core, bool probe)
{
   size_t row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT, 0);
   if (probe)
      session_menu_probe_core_stat(core);
   session_menu_press(row, MENU_ACTION_OK, false);
   if (probe)
      CHECK(!session_menu_core_stats,
            "session menu: playlist action synchronously stat'd the external core");
   session_menu_wait_idle();
   pump(LOAD_FRAMES);
   if (probe)
      session_menu_probe_core_stat(NULL);
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR)
         && string_is_equal(menu_session_setup_get_core_path(), core)
         && string_is_equal(menu_session_setup_get_core_name(), path_basename(core)),
         "session menu: external playlist core was not seeded exactly (core=\"%s\", name=\"%s\")",
         menu_session_setup_get_core_path(), menu_session_setup_get_core_name());
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 1);
   session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION
         && session_menu_find_path("ignored.png", FILE_TYPE_PLAIN) != (size_t)-1,
         "session menu: Console 2 filtered an external core's ROMs");
   session_menu_press(0, MENU_ACTION_CANCEL, true);
}

static void session_menu_pending_core_rows(const char *rom, const char *core,
      bool valid)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned i;

   session_menu_open(DISPLAYLIST_SESSION_SETUP, MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR,
         MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP, "Start Session");
   CHECK(menu_session_setup_seed_from_playlist(rom, core)
         && menu_session_setup_core_check_pending()
         && menu_session_setup_set_rom(1, rom),
         "session menu: could not stage both ROMs during core check (valid=%d)", valid);
   menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   /* Paint the pending state before the main thread can retire the check. */
   runloop_iterate();
   CHECK(session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START, 0) == (size_t)-1,
         "session menu: Start was visible while the core check was pending (valid=%d)", valid);

   for (i = 0; i < LOAD_FRAMES && menu_session_setup_core_check_pending(); i++)
      pump(1);
   pump(1);
   CHECK(!menu_session_setup_core_check_pending()
         && string_is_equal(menu_session_setup_get_core_path(), valid ? core : "")
         && session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START, 0) != (size_t)-1,
         "session menu: Start did not refresh after the core check (valid=%d)", valid);
}

static void session_menu_playlist_probe(const char *lpl_path,
      char *sub_rom, char *nohw_core, char *outside_core,
      char *sub_buf, size_t sub_buf_len)
{
   size_t row;
   playlist_config_t *cfg = (playlist_config_t*)calloc(1, sizeof(*cfg));
   core_info_t *core_info = NULL;
   struct playlist_entry pl_entry;
   struct playlist_entry upd;
   char same_name[600];

   CHECK(cfg != NULL, "session menu: out of memory");
   if (!cfg)
      return;
   playlist_config_set_path(cfg, lpl_path);
   cfg->capacity = 8;
   CHECK(playlist_init_cached(cfg), "session menu: playlist_init_cached failed");
   free(cfg);
   memset(&pl_entry, 0, sizeof(pl_entry));
   pl_entry.path      = sub_rom;
   pl_entry.label     = (char*)"Sub Game";
   pl_entry.core_path = (char*)FILE_PATH_DETECT;
   pl_entry.core_name = (char*)FILE_PATH_DETECT;
   CHECK(playlist_get_cached() && playlist_push(playlist_get_cached(), &pl_entry),
         "session menu: playlist_push failed");

   menu_session_setup_set_core(NULL, NULL);
   menu_session_setup_clear_roms();
   menu_state_get_ptr()->driver_data->rpl_entry_selection_ptr = 0;
   CHECK(session_menu_open(DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS,
            MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR,
            MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS, "Sub Game") > 0,
         "session menu: horizontal content actions failed");
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT, 0);
   CHECK(row != (size_t)-1,
         "session menu: Start Session with Content missing in playlist actions");
   if (row != (size_t)-1)
   {
      session_menu_read_row(row, NULL, 0, sub_buf, sub_buf_len);
      CHECK(string_is_equal(sub_buf,
               msg_hash_to_str(MENU_ENUM_SUBLABEL_SESSION_START_WITH_CONTENT)),
            "session menu: Start Session with Content sublabel \"%s\"", sub_buf);
      session_menu_press(row, MENU_ACTION_OK, true);
   }
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR)
         && string_is_equal(menu_session_setup_get_rom(0), sub_rom)
         && menu_session_setup_count() == 1
         && menu_session_setup_get_core_path()[0] == '\0',
         "session menu: playlist DETECT seed failed (top=\"%s\", rom=\"%s\", core=\"%s\")",
         session_menu_top_label(), menu_session_setup_get_rom(0),
         menu_session_setup_get_core_path());

   memset(&upd, 0, sizeof(upd));
   upd.core_path = nohw_core;
   upd.core_name = (char*)"Harness NoHW";
   playlist_update(playlist_get_cached(), 0, &upd);
   menu_session_setup_set_core(NULL, NULL);
   menu_session_setup_clear_roms();
   menu_state_get_ptr()->driver_data->rpl_entry_selection_ptr = 0;
   session_menu_open(DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS,
         MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR,
         MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS, "Sub Game");
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT, 0);
   if (row != (size_t)-1)
      session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR)
         && string_is_equal(menu_session_setup_get_rom(0), sub_rom)
         && string_is_equal(menu_session_setup_get_core_path(), nohw_core),
         "session menu: playlist explicit core seed failed (core=\"%s\")",
         menu_session_setup_get_core_path());

   /* With Core A staged and no core loaded, a DETECT entry must clear
    * the stale core rather than keeping Core A. */
   CHECK(path_is_empty(RARCH_PATH_CORE),
         "session menu: expected no loaded core for stale-core playlist probe");
   memset(&upd, 0, sizeof(upd));
   upd.core_path = (char*)FILE_PATH_DETECT;
   upd.core_name = (char*)FILE_PATH_DETECT;
   playlist_update(playlist_get_cached(), 0, &upd);
   menu_session_setup_set_core(nohw_core, NULL);
   CHECK(string_is_equal(menu_session_setup_get_core_path(), nohw_core),
         "session menu: pre-staging Core A failed");
   menu_state_get_ptr()->driver_data->rpl_entry_selection_ptr = 0;
   session_menu_open(DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS,
         MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR,
         MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS, "Sub Game");
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT, 0);
   if (row != (size_t)-1)
      session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(menu_session_setup_get_core_path()[0] == '\0'
         && menu_session_setup_get_core_name()[0] == '\0',
         "session menu: DETECT playlist entry left stale core \"%s\"",
         menu_session_setup_get_core_path());

   CHECK(path_is_valid(outside_core) && !core_info_find(outside_core, &core_info),
         "session menu: explicit out-of-directory fixture is missing or indexed");
   memset(&upd, 0, sizeof(upd));
   upd.core_path = outside_core;
   upd.core_name = (char*)"External Harness Core";
   playlist_update(playlist_get_cached(), 0, &upd);
   session_menu_open(DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS,
         MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR,
         MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS, "Sub Game");
   session_menu_check_external_core(outside_core, !task_queue_is_threaded());
   CHECK(string_is_equal(menu_session_setup_get_rom(0), sub_rom),
         "session menu: external playlist did not seed the first ROM");

   /* The same explicit entry works on the ordinary playlist Run path. */
   session_menu_open(DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS,
         MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR,
         MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS, "Sub Game");
   row = session_menu_find_enum(MENU_ENUM_LABEL_RUN, 0);
   session_menu_press(row, MENU_ACTION_OK, false);
   pump(LOAD_FRAMES);
   CHECK(row != (size_t)-1 && core_is_up() && runloop_is_inited()
         && runloop_state_get_ptr()->current_core_type == CORE_TYPE_PLAIN
         && string_is_equal(path_basename(path_get(RARCH_PATH_CORE)), path_basename(outside_core))
         && string_is_equal(path_get(RARCH_PATH_CONTENT), sub_rom),
         "session menu: ordinary Run could not start the external playlist core");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   pump(LOAD_FRAMES);

   snprintf(same_name, sizeof(same_name), "%s/%s", harness_dir, path_basename(nohw_core));
   CHECK(session_menu_copy_file(same_name, outside_core),
         "session menu: same-name external core fixture failed");
   upd.core_path = same_name;
   playlist_update(playlist_get_cached(), 0, &upd);
   open_menu();
   session_menu_open(DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS,
         MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR,
         MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS, "Sub Game");
   session_menu_check_external_core(same_name, !task_queue_is_threaded());

   snprintf(sub_buf, sub_buf_len, "%s/missing/%s",
         harness_dir, path_basename(nohw_core));
   CHECK(menu_session_setup_seed_from_playlist(sub_rom, sub_buf),
         "session menu: could not seed the missing explicit core fixture");
   pump(LOAD_FRAMES);
   CHECK(!*menu_session_setup_get_core_path(),
         "session menu: missing explicit core was replaced by an installed namesake");
   session_menu_pending_core_rows(sub_rom, outside_core, true);
   session_menu_pending_core_rows(sub_rom, sub_buf, false);
   menu_session_setup_set_rom(0, sub_rom);
   menu_session_setup_set_rom(1, sub_rom);
   session_menu_open(DISPLAYLIST_SESSION_SETUP, MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR,
         MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP, "Start Session");
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START, 0);
   CHECK(menu_session_setup_seed_from_playlist(sub_rom, sub_buf),
         "session menu: could not seed the stale completion fixture");
   CHECK(row != (size_t)-1 && menu_session_setup_set_rom(1, sub_rom),
         "session menu: could not stage the Start-before-check fixture");
   session_menu_press(row, MENU_ACTION_OK, false);
   CHECK(!task_content_load_pending(),
         "session menu: Start queued a launch with an unverified playlist core");
   if (task_content_load_pending())
      task_content_cancel_session_load(CONTENT_SESSION_CANCEL_CLOSE);
   menu_session_setup_set_core(nohw_core, NULL);
   pump(LOAD_FRAMES);
   CHECK(!menu_session_setup_core_check_pending()
         && string_is_equal(menu_session_setup_get_core_path(), nohw_core),
         "session menu: checking a missing core overwrote a newer selection");

   {
      bool probe = !task_queue_is_threaded();
      unsigned reset;
      for (reset = 0; reset < 2; reset++)
      {
         if (probe)
            session_menu_probe_core_stat(sub_buf);
         CHECK(menu_session_setup_seed_from_playlist(sub_rom, sub_buf)
               && menu_session_setup_core_check_pending(),
               "session menu: superseded core check was not queued");
         if (reset)
            menu_session_setup_deinit();
         CHECK(menu_session_setup_seed_from_playlist(sub_rom, outside_core)
               && menu_session_setup_core_check_pending(),
               "session menu: replacement core check was not queued");
         pump(LOAD_FRAMES);
         CHECK(!menu_session_setup_core_check_pending()
               && string_is_equal(menu_session_setup_get_core_path(), outside_core),
               "session menu: obsolete core check disturbed its replacement (reset=%u)", reset);
         if (probe)
         {
            session_menu_probe_core_stat(NULL);
            CHECK(!session_menu_core_stats,
                  "session menu: obsolete core check ran its stat (reset=%u)", reset);
         }
      }
   }

   {
      struct retro_vfs_interface iface = {0};
      struct retro_vfs_interface_info vfs = {0};
      iface.stat_64 = session_menu_unexpected_core_stat;
      vfs.required_interface_version = 4;
      vfs.iface = &iface;
      path_vfs_init(&vfs);
      CHECK(menu_session_setup_seed_from_playlist(sub_rom, "smb://server/cores/remote.so")
            && !*menu_session_setup_get_core_path(),
            "session menu: seeded an unverified SMB core");
      vfs.iface = NULL;
      path_vfs_init(&vfs);
   }

   playlist_free_cached();
}

static void session_menu_load_core_overlap(const char *cores_dir,
      const char *session_core, const char *other_core,
      const char *first_rom, const char *second_rom)
{
   const char *roms[2];
   unsigned phase;

   roms[0] = first_rom;
   roms[1] = second_rom;
   for (phase = 0; phase < 2; phase++)
   {
      struct session_load_result result = {0};
      char old_path[768], old_last[768];
      enum rarch_core_type old_type;
      size_t row;
      unsigned i;

      open_menu();
      session_menu_open(DISPLAYLIST_CORES, MENU_ENUM_LABEL_CORE_LIST_STR,
            MENU_ENUM_LABEL_CORE_LIST, cores_dir);
      row = session_menu_find_path(path_basename(other_core), FILE_TYPE_CORE);
      CHECK(row != (size_t)-1, "session Load Core: alternate core row missing");
      if (row == (size_t)-1)
         return;
      CHECK(task_push_load_session_with_core(session_core, roms, 2, NULL,
                session_load_reply, &result),
            "session Load Core: validation was not queued");
      if (phase)
         for (i = 0; i < LOAD_FRAMES && !runloop_is_content_switching()
               && !result.calls; i++)
         {
            task_queue_check();
            if (task_queue_is_threaded())
               retro_sleep(1);
         }
      CHECK(task_content_load_pending() && !result.calls
            && runloop_is_content_switching() == (phase != 0)
            && (!phase || string_is_equal(path_get(RARCH_PATH_CORE), session_core)),
            "session Load Core: did not reach phase %u", phase);
      strlcpy(old_path, path_get(RARCH_PATH_CORE), sizeof(old_path));
      strlcpy(old_last, path_get(RARCH_PATH_CORE_LAST), sizeof(old_last));
      old_type = runloop_state_get_ptr()->current_core_type;
      session_menu_press(row, MENU_ACTION_OK, false);
      CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_CORE_LIST_STR)
            && string_is_equal(old_path, path_get(RARCH_PATH_CORE))
            && string_is_equal(old_last, path_get(RARCH_PATH_CORE_LAST))
            && runloop_state_get_ptr()->current_core_type == old_type,
            "session Load Core: alternate selection changed the picker or core in phase %u",
            phase);
      CHECK(session_wait_up(600) && result.calls == 1 && !result.error
            && string_is_equal(path_get(RARCH_PATH_CORE), session_core),
            "session Load Core: selected session core did not start in phase %u", phase);
      command_event(CMD_EVENT_UNLOAD_CORE, NULL);
      pump(LOAD_FRAMES);
   }

   open_menu();
   session_menu_open(DISPLAYLIST_CORES, MENU_ENUM_LABEL_CORE_LIST_STR,
         MENU_ENUM_LABEL_CORE_LIST, cores_dir);
   session_menu_press(session_menu_find_path(path_basename(other_core),
            FILE_TYPE_CORE), MENU_ACTION_OK, false);
   CHECK(string_is_equal(path_get(RARCH_PATH_CORE), other_core)
         && string_is_equal(path_get(RARCH_PATH_CORE_LAST), other_core)
         && !string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_CORE_LIST_STR),
         "session Load Core: alternate core was not selected after retirement");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   pump(LOAD_FRAMES);
}

static void lane_session_menu_flow(void)
{
   settings_t *settings = config_get_ptr();
   struct session_menu_paths
   {
      char nohw[512];
      char cores_dir[512];
      char nohw_core[640];
      char other_core[640];
      char bad_core[640];
      char info_file[768];
      char other_info[768];
      char sess_dir[512];
      char sub_dir[640];
#ifdef HAVE_COMPRESSION
      char zip_path[768];
      char media_zip[768];
      char long_member[NAME_MAX_LENGTH + 32];
#else
      char rom1_path[768];
      char rom2_path[768];
#endif
      char sub_rom[768];
      char fail_rom[768];
      char replaced_rom[800];
      char moved_rom[800];
      char sub_img[768];
      char lpl_path[768];
      char title_buf[128];
      char val_buf[256];
      char sub_buf[512];
   } *p = (struct session_menu_paths*)calloc(1, sizeof(*p));
   char *saved_content_dir = NULL;
   char *saved_lib_dir     = NULL;
   bool saved_filter_ext   = settings->bools.menu_navigation_browser_filter_supported_extensions_enable;
   bool saved_img_view     = settings->bools.multimedia_builtin_imageviewer_enable;
   bool saved_media_play   = settings->bools.multimedia_builtin_mediaplayer_enable;
   bool saved_info_cache   = settings->bools.core_info_cache_enable;
   bool cache_supported    = false;
   bool rom1_sub_ok        = false;
   bool sess_rom0_ok       = false;
   unsigned had            = failures;
   unsigned wait_i;
   size_t row, r_core, r_sub, r_sub_rom, r_start, r_clear;
#ifdef HAVE_COMPRESSION
   size_t r_zip, r_open, r_load, r_rom1;
   int (*detect_ok)(const char *, const char *, unsigned, size_t, size_t) = NULL;
#else
   size_t r_rom1, r_rom2;
#endif
   FILE *f;

   CHECK(p != NULL, "session menu: out of memory");
   if (!p)
      return;

   harness_sibling(p->nohw, sizeof(p->nohw), "harness_core_nohw.so");
   saved_content_dir = strdup(settings->paths.directory_menu_content);
   saved_lib_dir     = strdup(settings->paths.directory_libretro);

   snprintf(p->cores_dir, sizeof(p->cores_dir), "%s/sess_cores", harness_dir);
   snprintf(p->nohw_core, sizeof(p->nohw_core), "%s/sessnohw_libretro.so", p->cores_dir);
   snprintf(p->other_core, sizeof(p->other_core), "%s/sessother_libretro.so", p->cores_dir);
   snprintf(p->bad_core, sizeof(p->bad_core), "%s/sessbad_libretro.so", p->cores_dir);
   snprintf(p->info_file, sizeof(p->info_file), "%s/sessnohw_libretro.info", harness_dir);
   snprintf(p->other_info, sizeof(p->other_info), "%s/sessother_libretro.info", harness_dir);
   snprintf(p->sess_dir, sizeof(p->sess_dir), "%s/sess_menu_flow", harness_dir);
   snprintf(p->sub_dir, sizeof(p->sub_dir), "%s/sub", p->sess_dir);
#ifdef HAVE_COMPRESSION
   snprintf(p->zip_path, sizeof(p->zip_path), "%s/session_roms.zip", p->sess_dir);
   snprintf(p->media_zip, sizeof(p->media_zip), "%s/media.zip", p->sess_dir);
#else
   snprintf(p->rom1_path, sizeof(p->rom1_path), "%s/rom1.bin", p->sess_dir);
   snprintf(p->rom2_path, sizeof(p->rom2_path), "%s/rom2.bin", p->sess_dir);
#endif
   snprintf(p->sub_rom, sizeof(p->sub_rom), "%s/sub_game.bin", p->sub_dir);
   snprintf(p->fail_rom, sizeof(p->fail_rom), "%s/fail_rom.bin", p->sess_dir);
   snprintf(p->sub_img, sizeof(p->sub_img), "%s/ignored.png", p->sub_dir);
   snprintf(p->lpl_path, sizeof(p->lpl_path), "%s/playlists/session_menu.lpl", harness_dir);

   CHECK(path_mkdir(p->cores_dir) && path_mkdir(p->sess_dir) && path_mkdir(p->sub_dir),
         "session menu: could not create temp dirs");
   CHECK(session_menu_copy_file(p->nohw_core, p->nohw)
         && session_menu_copy_file(p->other_core, core_path),
         "session menu: could not stage temp core copies");
   if ((f = fopen(p->sub_rom, "wb")))
   {
      fputs("SUBROM", f);
      fclose(f);
   }
   if ((f = fopen(p->fail_rom, "wb")))
   {
      fputs("FAILROM", f);
      fclose(f);
   }
   if ((f = fopen(p->bad_core, "wb")))
   {
      fputs("not a shared library", f);
      fclose(f);
   }
   if ((f = fopen(p->sub_img, "wb")))
   {
      fputs("NOTAROM", f);
      fclose(f);
   }
#ifdef HAVE_COMPRESSION
   memset(p->long_member, 'n', NAME_MAX_LENGTH - 5);
   memcpy(p->long_member + NAME_MAX_LENGTH - 5,
         ".bin/nested.bin", sizeof(".bin/nested.bin"));
   {
      char prefix[NAME_MAX_LENGTH];
      memcpy(prefix, p->long_member, sizeof(prefix) - 1);
      prefix[sizeof(prefix) - 1] = '\0';
      CHECK(zip_write_stored_two(p->zip_path, "rom1.bin", "ROM1", "rom2.bin", "ROM2") > 0
            && zip_write_stored_two(p->media_zip, prefix, "PREFIX",
               p->long_member, "NESTED") > 0,
         "session menu: could not write 2-entry zip");
   }
#else
   if ((f = fopen(p->rom1_path, "wb")))
   {
      fputs("ROM1", f);
      fclose(f);
   }
   if ((f = fopen(p->rom2_path, "wb")))
   {
      fputs("ROM2", f);
      fclose(f);
   }
#endif

   if ((f = fopen(p->info_file, "wb")))
   {
      fputs("display_name = \"Harness NoHW\"\ncorename = \"Harness NoHW\"\nsupported_extensions = \"bin\"\n", f);
      fclose(f);
   }
   if ((f = fopen(p->other_info, "wb")))
   {
      fputs("display_name = \"Harness Other\"\ncorename = \"Harness Other\"\nsupported_extensions = \"smc\"\n", f);
      fclose(f);
   }
   configuration_set_string(settings, settings->paths.directory_libretro, p->cores_dir);
   configuration_set_bool(settings, settings->bools.core_info_cache_enable, false);
   core_info_deinit_list();
   CHECK(core_info_init_list(harness_dir, p->cores_dir, "so|dll", false, false, &cache_supported),
         "session menu: core_info_init_list failed");

   configuration_set_string(settings, settings->paths.directory_menu_content, p->sess_dir);
   configuration_set_bool(settings,
         settings->bools.menu_navigation_browser_filter_supported_extensions_enable, true);
   configuration_set_bool(settings,
         settings->bools.multimedia_builtin_imageviewer_enable, true);

   /* 1. Empty RARCH_PATH_CORE + .zip archive picking. */
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   pump(LOAD_FRAMES);
   path_clear(RARCH_PATH_CORE);
   open_menu();
   CHECK(path_is_empty(RARCH_PATH_CORE),
         "session menu: RARCH_PATH_CORE not empty after unload");
   menu_session_setup_clear_roms();
   menu_session_setup_set_core(NULL, NULL);
   filebrowser_clear_type();

#ifdef HAVE_COMPRESSION
   /* Reference handler bound by normal Browse Archive when RARCH_PATH_CORE is empty. */
   detect_ok = session_menu_detect_carchive_ok();
   CHECK(detect_ok != NULL,
         "session menu: missing detect-core carchive reference handler");
#endif

   CHECK(session_menu_open(DISPLAYLIST_MAIN_MENU, MENU_ENUM_LABEL_MAIN_MENU_STR,
            MENU_ENUM_LABEL_MAIN_MENU, "Main Menu") > 0,
         "session menu: Main Menu failed to open");
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_SETUP, 0);
   CHECK(row != (size_t)-1, "session menu: Start Session missing from Main Menu");
   if (row != (size_t)-1)
      session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR),
         "session menu: stack top is \"%s\", expected deferred_session_setup",
         session_menu_top_label());
   menu_entries_get_title(p->title_buf, sizeof(p->title_buf));
   CHECK(string_is_equal(p->title_buf, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SESSION_SETUP)),
         "session menu: setup title \"%s\" mismatch", p->title_buf);

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_CORE, MENU_SETTINGS_SESSION_CORE);
   CHECK(row != (size_t)-1, "session menu: Core row missing");
   if (row != (size_t)-1)
   {
      session_menu_read_row(row, p->val_buf, sizeof(p->val_buf), p->sub_buf, sizeof(p->sub_buf));
      CHECK(string_is_equal(p->val_buf, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SESSION_NOT_SELECTED)),
            "session menu: unselected Core value \"%s\"", p->val_buf);
   }

#ifdef HAVE_COMPRESSION
   /* Console 1 -> Browse Archive -> rom1.bin (FILE_TYPE_IN_CARCHIVE). */
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE);
   CHECK(row != (size_t)-1, "session menu: Console 1 row missing");
   session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION
         && menu_session_setup_get_active_slot() == 0,
         "session menu: Console 1 did not enter FILEBROWSER_SELECT_FILE_SESSION");

   r_zip = session_menu_find_path("session_roms.zip", FILE_TYPE_CARCHIVE);
   CHECK(r_zip != (size_t)-1, "session menu: session_roms.zip not listed");
   if (r_zip != (size_t)-1)
   {
      session_menu_press(r_zip, MENU_ACTION_OK, true);
      r_open = session_menu_find_enum(MENU_ENUM_LABEL_OPEN_ARCHIVE, 0);
      CHECK(r_open != (size_t)-1, "session menu: Open Archive entry missing");
      if (r_open != (size_t)-1)
      {
         session_menu_press(r_open, MENU_ACTION_OK, true);
         r_rom1 = session_menu_find_path("rom1.bin", FILE_TYPE_IN_CARCHIVE);
         CHECK(r_rom1 != (size_t)-1, "session menu: rom1.bin not listed in archive");
         if (r_rom1 != (size_t)-1)
         {
            menu_rows_t *buf = session_menu_selection_buf();
            menu_file_list_cbs_t *cbs = buf
               ? (menu_file_list_cbs_t*)buf->list[r_rom1].actiondata : NULL;
            CHECK(cbs && cbs->action_ok && cbs->action_ok != detect_ok,
                  "session menu: FILE_TYPE_IN_CARCHIVE bound detect-core handler!");
            session_menu_press(r_rom1, MENU_ACTION_OK, true);
         }
      }
   }
   CHECK(session_menu_ends_with(menu_session_setup_get_rom(0), "session_roms.zip#rom1.bin"),
         "session menu: Console 1 got \"%s\", expected #rom1.bin",
         menu_session_setup_get_rom(0));
   CHECK(filebrowser_get_type() == FILEBROWSER_NONE,
         "session menu: filebrowser_type leaked after archive member pick (%d)",
         (int)filebrowser_get_type());
   CHECK(path_is_empty(RARCH_PATH_CORE),
         "session menu: archive member pick touched RARCH_PATH_CORE");
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR),
         "session menu: did not flush back to setup after archive member pick");

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE);
   if (row != (size_t)-1)
      session_menu_press(row, MENU_ACTION_OK, true);
   r_zip = session_menu_find_path("session_roms.zip", FILE_TYPE_CARCHIVE);
   if (r_zip != (size_t)-1)
      session_menu_press(r_zip, MENU_ACTION_OK, true);
   r_open = session_menu_find_enum(MENU_ENUM_LABEL_OPEN_ARCHIVE, 0);
   if (r_open != (size_t)-1)
      session_menu_press(r_open, MENU_ACTION_OK, true);
   r_rom1 = session_menu_find_path("rom1.bin", FILE_TYPE_IN_CARCHIVE);
   CHECK(r_rom1 != (size_t)-1, "session archive: could not reopen the member picker");
   if (r_rom1 != (size_t)-1)
   {
      session_menu_check_archive_path_limits(r_rom1);
      {
         char staged[800];
         snprintf(staged, sizeof(staged), "%s#rom1.bin", p->zip_path);
         menu_session_setup_set_rom(0, staged);
      }
      session_menu_wait_idle();
      pump(2);
   }

   /* Console 2 -> Load Archive (action_ok_load_archive) with empty RARCH_PATH_CORE. */
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 1);
   CHECK(row != (size_t)-1, "session menu: Console 2 row missing");
   session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION
         && menu_session_setup_get_active_slot() == 1,
         "session menu: Console 2 did not enter session filebrowser");
   r_zip = session_menu_find_path("session_roms.zip", FILE_TYPE_CARCHIVE);
   CHECK(r_zip != (size_t)-1, "session menu: session_roms.zip missing for Console 2");
   if (r_zip != (size_t)-1)
   {
      session_menu_press(r_zip, MENU_ACTION_OK, true);
      r_load = session_menu_find_enum(MENU_ENUM_LABEL_LOAD_ARCHIVE, 0);
      CHECK(r_load != (size_t)-1, "session menu: Load Archive entry missing");
      if (r_load != (size_t)-1)
         session_menu_press(r_load, MENU_ACTION_OK, true);
   }
   CHECK(string_is_equal(menu_session_setup_get_rom(1), p->zip_path),
         "session menu: Console 2 Load Archive got \"%s\", expected \"%s\"",
         menu_session_setup_get_rom(1), p->zip_path);
   CHECK(filebrowser_get_type() == FILEBROWSER_NONE,
         "session menu: filebrowser_type leaked after Load Archive");
   CHECK(path_is_empty(RARCH_PATH_CORE),
         "session menu: Load Archive touched RARCH_PATH_CORE");
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR),
         "session menu: did not flush back to setup after Load Archive");

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 1);
   session_menu_press(row, MENU_ACTION_OK, true);
   r_zip = session_menu_find_path("session_roms.zip", FILE_TYPE_CARCHIVE);
   if (r_zip != (size_t)-1)
      session_menu_press(r_zip, MENU_ACTION_OK, true);
   r_load = session_menu_find_enum(MENU_ENUM_LABEL_LOAD_ARCHIVE, 0);
   CHECK(r_load != (size_t)-1, "session picker limit: could not reopen Load Archive");
   if (r_load != (size_t)-1)
      session_menu_check_file_path_limits(r_load, true);
   menu_session_setup_set_rom(1, p->zip_path);
   session_menu_wait_idle();
   pump(2);

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 1);
   session_menu_press(row, MENU_ACTION_OK, true);
   r_zip = session_menu_find_path("media.zip", FILE_TYPE_CARCHIVE);
   session_menu_press(r_zip, MENU_ACTION_OK, true);
   r_open = session_menu_find_enum(MENU_ENUM_LABEL_OPEN_ARCHIVE, 0);
   session_menu_press(r_open, MENU_ACTION_OK, true);
   r_rom1 = session_menu_find_path(p->long_member, FILE_TYPE_IN_CARCHIVE);
   CHECK(r_rom1 != (size_t)-1, "session archive: full nested member missing from picker");
   if (r_rom1 != (size_t)-1)
   {
      session_menu_press(r_rom1, MENU_ACTION_OK, true);
      CHECK(session_menu_ends_with(menu_session_setup_get_rom(1), p->long_member),
            "session archive: dispatch selected the wrong member: %s",
            menu_session_setup_get_rom(1));
   }
   menu_session_setup_set_rom(1, p->zip_path);
#else
   /* Without compression, pick plain rom1.bin and rom2.bin interactively. */
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE);
   CHECK(row != (size_t)-1, "session menu: Console 1 row missing");
   session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION
         && menu_session_setup_get_active_slot() == 0,
         "session menu: Console 1 did not enter FILEBROWSER_SELECT_FILE_SESSION");
   r_rom1 = session_menu_find_path("rom1.bin", FILE_TYPE_PLAIN);
   CHECK(r_rom1 != (size_t)-1, "session menu: rom1.bin not listed");
   if (r_rom1 != (size_t)-1)
      session_menu_press(r_rom1, MENU_ACTION_OK, true);
   CHECK(string_is_equal(menu_session_setup_get_rom(0), p->rom1_path),
         "session menu: Console 1 got \"%s\", expected \"%s\"",
         menu_session_setup_get_rom(0), p->rom1_path);
   CHECK(filebrowser_get_type() == FILEBROWSER_NONE,
         "session menu: filebrowser_type leaked after plain pick (%d)",
         (int)filebrowser_get_type());
   CHECK(path_is_empty(RARCH_PATH_CORE),
         "session menu: plain pick touched RARCH_PATH_CORE");
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR),
         "session menu: did not flush back to setup after plain pick");

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 1);
   CHECK(row != (size_t)-1, "session menu: Console 2 row missing");
   session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION
         && menu_session_setup_get_active_slot() == 1,
         "session menu: Console 2 did not enter session filebrowser");
   r_rom2 = session_menu_find_path("rom2.bin", FILE_TYPE_PLAIN);
   CHECK(r_rom2 != (size_t)-1, "session menu: rom2.bin not listed");
   if (r_rom2 != (size_t)-1)
      session_menu_press(r_rom2, MENU_ACTION_OK, true);
   CHECK(string_is_equal(menu_session_setup_get_rom(1), p->rom2_path),
         "session menu: Console 2 got \"%s\", expected \"%s\"",
         menu_session_setup_get_rom(1), p->rom2_path);
   CHECK(filebrowser_get_type() == FILEBROWSER_NONE,
         "session menu: filebrowser_type leaked after Console 2 pick");
   CHECK(path_is_empty(RARCH_PATH_CORE),
         "session menu: Console 2 pick touched RARCH_PATH_CORE");
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR),
         "session menu: did not flush back to setup after Console 2 pick");
#endif

   /* Start Session sublabel + refusal when core is empty (2 ROMs staged). */
   r_start = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START,
         MENU_SETTINGS_SESSION_START);
   CHECK(r_start != (size_t)-1, "session menu: Start Session missing with 2 ROMs");
   if (r_start != (size_t)-1)
   {
      session_menu_read_row(r_start, NULL, 0, p->sub_buf, sizeof(p->sub_buf));
      CHECK(string_is_equal(p->sub_buf,
               msg_hash_to_str(MENU_ENUM_SUBLABEL_SESSION_START_NO_CORE)),
            "session menu: Start Session no-core sublabel \"%s\"", p->sub_buf);
      session_menu_press(r_start, MENU_ACTION_OK, true);
      CHECK(!runloop_is_content_switching() && core_session_pending() == 0
            && menu_session_setup_count() == 2,
            "session menu: Start Session with empty core started or cleared ROMs");
   }

   /* 2. Cancel leak check: 1-level & 2-level cancel. */
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 2);
   CHECK(row != (size_t)-1, "session menu: Console 3 row missing");
   session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION,
         "session menu: Console 3 did not set FILEBROWSER_SELECT_FILE_SESSION");
   session_menu_press(0, MENU_ACTION_CANCEL, true);
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR)
         && filebrowser_get_type() == FILEBROWSER_NONE,
         "session menu: cancel from filebrowser leaked type %d (top \"%s\")",
         (int)filebrowser_get_type(), session_menu_top_label());

#ifdef HAVE_COMPRESSION
   session_menu_press(row, MENU_ACTION_OK, true);
   r_zip = session_menu_find_path("session_roms.zip", FILE_TYPE_CARCHIVE);
   if (r_zip != (size_t)-1)
   {
      session_menu_press(r_zip, MENU_ACTION_OK, true);
      session_menu_press(0, MENU_ACTION_CANCEL, true);
      CHECK(filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION,
            "session menu: cancel from archive action cleared session browser early");
   }
   session_menu_press(0, MENU_ACTION_CANCEL, true);
   CHECK(filebrowser_get_type() == FILEBROWSER_NONE
         && string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR),
         "session menu: 2-level cancel leaked type %d",
         (int)filebrowser_get_type());
#endif

   /* 3. Core picker, extension filtering, Start-to-clear, value/sublabel, launch. */
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_CORE, MENU_SETTINGS_SESSION_CORE);
   session_menu_press(row, MENU_ACTION_OK, true);
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_CORE_LIST_STR),
         "session menu: core picker top is \"%s\"", session_menu_top_label());
   menu_entries_get_title(p->title_buf, sizeof(p->title_buf));
   CHECK(string_is_equal(p->title_buf, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SESSION_CORE)),
         "session menu: core picker title \"%s\"", p->title_buf);
   r_core = session_menu_find_path("sessnohw_libretro", FILE_TYPE_CORE);
   if (r_core != (size_t)-1)
   {
      char long_core[NAME_MAX_LENGTH + 64];
      memset(long_core, 'c', NAME_MAX_LENGTH);
#ifdef _WIN32
      memcpy(long_core, "C:\\", 3);
#else
      long_core[0] = '/';
#endif
      memcpy(long_core + NAME_MAX_LENGTH, "/sessnohw_libretro.so",
            sizeof("/sessnohw_libretro.so"));
      session_menu_press_path(r_core, long_core);
      CHECK(string_is_equal(menu_session_setup_get_core_path(), long_core),
            "session menu: long core selection shortened to \"%s\"",
            menu_session_setup_get_core_path());
      session_menu_wait_idle();
      row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_CORE, MENU_SETTINGS_SESSION_CORE);
      session_menu_press(row, MENU_ACTION_OK, true);
   }
   r_core = session_menu_find_path("sessnohw_libretro", FILE_TYPE_CORE);
   CHECK(r_core != (size_t)-1, "session menu: sessnohw_libretro missing from core picker");
   if (r_core != (size_t)-1)
      session_menu_press(r_core, MENU_ACTION_OK, true);
   CHECK(string_is_equal(session_menu_top_label(), MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR)
         && string_is_equal(menu_session_setup_get_core_path(), p->nohw_core)
         && string_is_equal(menu_session_setup_get_core_name(), "Harness NoHW"),
         "session menu: core select failed (core=\"%s\", name=\"%s\")",
         menu_session_setup_get_core_path(), menu_session_setup_get_core_name());
   CHECK(menu_session_setup_count() == 2,
         "session menu: core select clobbered staged ROMs");

   /* Start-to-clear on Core row, then re-pick Harness NoHW. */
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_CORE, MENU_SETTINGS_SESSION_CORE);
   session_menu_press(row, MENU_ACTION_START, true);
   CHECK(menu_session_setup_get_core_path()[0] == '\0',
         "session menu: Start on Core did not clear core");
   session_menu_read_row(row, p->val_buf, sizeof(p->val_buf), p->sub_buf, sizeof(p->sub_buf));
   CHECK(string_is_equal(p->val_buf, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SESSION_NOT_SELECTED)),
         "session menu: Core value after Start-clear was \"%s\"", p->val_buf);
   session_menu_press(row, MENU_ACTION_OK, true);
   r_core = session_menu_find_path("sessnohw_libretro", FILE_TYPE_CORE);
   if (r_core != (size_t)-1)
      session_menu_press(r_core, MENU_ACTION_OK, true);
   session_menu_read_row(row, p->val_buf, sizeof(p->val_buf), NULL, 0);
   CHECK(string_is_equal(p->val_buf, "Harness NoHW"),
         "session menu: Core value after pick was \"%s\"", p->val_buf);

   /* Console 3 -> enter subdir -> pick plain .bin (checks DIR whitelist + ext filter). */
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 2);
   session_menu_press(row, MENU_ACTION_OK, true);
   r_sub = session_menu_find_path("sub", FILE_TYPE_DIRECTORY);
   CHECK(r_sub != (size_t)-1, "session menu: sub directory missing");
   if (r_sub != (size_t)-1)
   {
      session_menu_press(r_sub, MENU_ACTION_OK, true);
      CHECK(session_menu_find_path("ignored.png", 0) == (size_t)-1,
            "session menu: ignored.png leaked past core extension / imageviewer skip");
      r_sub_rom = session_menu_find_path("sub_game.bin", FILE_TYPE_PLAIN);
      CHECK(r_sub_rom != (size_t)-1, "session menu: sub_game.bin missing in subdir");
      if (r_sub_rom != (size_t)-1)
         session_menu_press(r_sub_rom, MENU_ACTION_OK, true);
   }
   CHECK(string_is_equal(menu_session_setup_get_rom(2), p->sub_rom)
         && filebrowser_get_type() == FILEBROWSER_NONE,
         "session menu: Console 3 plain ROM failed (\"%s\")",
         menu_session_setup_get_rom(2));

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 2);
   session_menu_press(row, MENU_ACTION_OK, true);
   r_sub_rom = session_menu_find_path("sub_game.bin", FILE_TYPE_PLAIN);
   CHECK(r_sub_rom != (size_t)-1, "session picker limit: could not reopen plain picker");
   if (r_sub_rom != (size_t)-1)
      session_menu_check_file_path_limits(r_sub_rom, false);
   menu_session_setup_set_rom(2, p->sub_rom);
   session_menu_wait_idle();
   pump(2);

   /* Start-to-clear Console 2 -> sparse [0, 2] + value/sublabel assertions. */
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 1);
   session_menu_press(row, MENU_ACTION_START, true);
   CHECK(menu_session_setup_get_rom(1)[0] == '\0'
         && menu_session_setup_count() == 2,
         "session menu: Start on Console 2 did not clear slot 1");

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE);
   session_menu_read_row(row, p->val_buf, sizeof(p->val_buf), p->sub_buf, sizeof(p->sub_buf));
#ifdef HAVE_COMPRESSION
   rom1_sub_ok = session_menu_ends_with(p->sub_buf, "session_roms.zip#rom1.bin");
#else
   rom1_sub_ok = string_is_equal(p->sub_buf, p->rom1_path);
#endif
   CHECK(string_is_equal(p->val_buf, "rom1.bin") && rom1_sub_ok,
         "session menu: Console 1 rendered val=\"%s\" sub=\"%s\"", p->val_buf, p->sub_buf);

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 1);
   session_menu_read_row(row, p->val_buf, sizeof(p->val_buf), p->sub_buf, sizeof(p->sub_buf));
   CHECK(string_is_equal(p->val_buf, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SESSION_EMPTY))
         && string_is_equal(p->sub_buf, msg_hash_to_str(MENU_ENUM_SUBLABEL_SESSION_SLOT_REQUIRED)),
         "session menu: Console 2 empty rendered val=\"%s\" sub=\"%s\"", p->val_buf, p->sub_buf);

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 2);
   session_menu_read_row(row, p->val_buf, sizeof(p->val_buf), p->sub_buf, sizeof(p->sub_buf));
   CHECK(string_is_equal(p->val_buf, "sub_game.bin")
         && string_is_equal(p->sub_buf, p->sub_rom),
         "session menu: Console 3 rendered val=\"%s\" sub=\"%s\"", p->val_buf, p->sub_buf);

   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 3);
   session_menu_read_row(row, p->val_buf, sizeof(p->val_buf), p->sub_buf, sizeof(p->sub_buf));
   CHECK(string_is_equal(p->val_buf, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SESSION_EMPTY))
          && string_is_equal(p->sub_buf, msg_hash_to_str(MENU_ENUM_SUBLABEL_SESSION_ADD_ROM)),
         "session menu: Console 4 empty rendered val=\"%s\" sub=\"%s\"", p->val_buf, p->sub_buf);

   r_start = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START,
         MENU_SETTINGS_SESSION_START);
   CHECK(r_start != (size_t)-1, "session menu: Start Session missing with sparse [0, 2]");
   if (r_start != (size_t)-1)
   {
      session_menu_read_row(r_start, NULL, 0, p->sub_buf, sizeof(p->sub_buf));
      CHECK(string_is_equal(p->sub_buf, "rom1.bin\nsub_game.bin"),
            "session menu: Start Session sublabel \"%s\"", p->sub_buf);
      session_menu_press(r_start, MENU_ACTION_OK, false);
   }
   row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_ADD_ROM,
         MENU_SETTINGS_SESSION_SLOT_BASE + 3);
   session_menu_press(row, MENU_ACTION_OK, false);
   CHECK(task_content_load_pending()
         && filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION,
         "session menu: could not open another Console picker during validation");
   CHECK(session_wait_up(600), "session menu: launched 2-console session did not come up");
   CHECK(core_session_pending() == 2,
         "session menu: expected 2 pending consoles, got %u", core_session_pending());
#ifdef HAVE_COMPRESSION
   sess_rom0_ok = core_session_rom(0)
      && session_menu_ends_with(core_session_rom(0), "session_roms.zip#rom1.bin");
#else
   sess_rom0_ok = core_session_rom(0)
      && string_is_equal(core_session_rom(0), p->rom1_path);
#endif
   CHECK(sess_rom0_ok
         && core_session_rom(1) && string_is_equal(core_session_rom(1), p->sub_rom),
         "session menu: launched ROMs mismatch (\"%s\", \"%s\")",
         core_session_rom(0) ? core_session_rom(0) : "(null)",
         core_session_rom(1) ? core_session_rom(1) : "(null)");
   CHECK(menu_session_setup_count() == 0,
          "session menu: staged ROMs not cleared after successful launch");
   CHECK(filebrowser_get_type() == FILEBROWSER_NONE,
         "session menu: Quick Menu flush leaked the Console picker");
   open_menu();
   session_menu_open(DISPLAYLIST_LOAD_CONTENT_LIST,
         MENU_ENUM_LABEL_LOAD_CONTENT_LIST_STR, MENU_ENUM_LABEL_LOAD_CONTENT_LIST,
         "Load Content");
   row = session_menu_find_enum(MENU_ENUM_LABEL_FAVORITES, 0);
   CHECK(row != (size_t)-1, "session menu: Load Content has no Start Directory");
   if (row != (size_t)-1)
      session_menu_press(row, MENU_ACTION_OK, true);
   row = session_menu_find_path("fail_rom.bin", FILE_TYPE_PLAIN);
   CHECK(row != (size_t)-1,
         "session menu: no plain ROM in normal Start Directory");
   if (row != (size_t)-1)
   {
      session_menu_press(row, MENU_ACTION_OK, false);
      CHECK(menu_session_setup_count() == 0,
            "session menu: normal Start Directory bound the Console picker");
      for (wait_i = 0; wait_i < 600 && task_content_load_pending(); wait_i++)
         pump(1);
   }

   open_menu();
   menu_session_setup_set_core(p->nohw_core, "Harness NoHW");
   menu_session_setup_set_rom(0, p->fail_rom);
   menu_session_setup_set_rom(1, p->sub_rom);
   session_menu_open(DISPLAYLIST_SESSION_SETUP,
         MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR,
         MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP, "Start Session");
   r_start = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START,
         MENU_SETTINGS_SESSION_START);
   session_menu_press(r_start, MENU_ACTION_OK, false);
   CHECK(task_content_load_pending(),
         "session menu: edited-selection launch was not queued");
   menu_session_setup_clear_rom(0);
   menu_session_setup_set_rom(2, p->sub_rom);
   session_menu_press(r_start, MENU_ACTION_OK, false);
   CHECK(session_wait_up(600) && core_session_pending() == 2
         && string_is_equal(core_session_rom(0), p->fail_rom)
         && string_is_equal(core_session_rom(1), p->sub_rom),
         "session menu: launch did not use the accepted ROM snapshot");
   CHECK(menu_session_setup_count() == 2
         && !*menu_session_setup_get_rom(0)
         && string_is_equal(menu_session_setup_get_rom(2), p->sub_rom),
         "session menu: success erased staging edited during validation");
   menu_session_setup_clear_roms();

   /* Clear All test on a freshly staged slot. */
   open_menu();
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   pump(LOAD_FRAMES);
   path_clear(RARCH_PATH_CORE);
   open_menu();
   menu_session_setup_set_core(NULL, NULL);
   menu_session_setup_set_rom(0, p->sub_rom);
   CHECK(session_menu_open(DISPLAYLIST_SESSION_SETUP,
            MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR,
            MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP, "Start Session") == 6,
         "session menu: expected 6 rows before Clear All");
   r_clear = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_CLEAR,
         MENU_SETTINGS_SESSION_CLEAR);
   CHECK(r_clear != (size_t)-1, "session menu: Clear All row missing");
   if (r_clear != (size_t)-1)
      session_menu_press(r_clear, MENU_ACTION_OK, true);
   CHECK(menu_session_setup_count() == 0
         && session_menu_selection_buf()
         && session_menu_selection_buf()->size == 5,
         "session menu: Clear All did not clear/shrink setup list");

   /* 3b. Media/image files and FILE_TYPE_IMAGE stay ROM picks in session browser. */
   session_menu_media_probe(settings, saved_media_play, p->sub_img
#ifdef HAVE_COMPRESSION
         , p->media_zip, detect_ok
#endif
         );

   /* 4. Playlist -> Start Session with Content (DETECT + explicit core + stale core). */
   session_menu_playlist_probe(p->lpl_path, p->sub_rom, p->nohw_core,
         p->nohw, p->sub_buf, sizeof(p->sub_buf));

   session_menu_load_core_overlap(p->cores_dir, p->nohw_core, p->other_core,
         p->sub_rom, p->fail_rom);

   /* 5. Failed session launch preserves staged ROMs and stays on Start Session;
    *    successful launch clears staged ROMs via completion callback. */
   open_menu();
   menu_session_setup_clear_roms();
   menu_session_setup_set_core(p->bad_core, "Bad Core");
   menu_session_setup_set_rom(0, p->fail_rom);
   menu_session_setup_set_rom(1, p->sub_rom);
   CHECK(session_menu_open(DISPLAYLIST_SESSION_SETUP,
            MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR,
            MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP, "Start Session") == 7,
         "session menu: expected 7 rows for failed launch test");
   r_start = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START,
         MENU_SETTINGS_SESSION_START);
   CHECK(r_start != (size_t)-1, "session menu: Start Session missing before failed launch");
   if (r_start != (size_t)-1)
      session_menu_press(r_start, MENU_ACTION_OK, false);
   for (wait_i = 0; wait_i < 600
         && (task_content_load_pending() || runloop_is_content_switching()); wait_i++)
      pump(1);
   CHECK(!task_content_load_pending() && !runloop_is_content_switching(),
         "session menu: failed launch remained pending");
   CHECK(runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY
         && core_session_pending() == 0,
         "session menu: failed launch did not fall back to dummy without session");
   CHECK(menu_session_setup_count() == 2
         && string_is_equal(menu_session_setup_get_rom(0), p->fail_rom)
         && string_is_equal(menu_session_setup_get_rom(1), p->sub_rom),
         "session menu: failed launch cleared staged ROMs (count=%u)",
         menu_session_setup_count());
   CHECK(string_is_equal(session_menu_top_label(),
            MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR)
         && !(menu_state_get_ptr()->flags & MENU_ST_FLAG_PENDING_QUICK_MENU),
         "session menu: failed launch flushed to Quick Menu (top=\"%s\")",
         session_menu_top_label());

   menu_session_setup_set_core(p->nohw_core, "Harness NoHW");
   CHECK(session_menu_open(DISPLAYLIST_SESSION_SETUP,
            MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR,
            MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP, "Start Session") == 7,
         "session menu: expected 7 rows for retry launch test");
   r_start = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START,
         MENU_SETTINGS_SESSION_START);
   if (r_start != (size_t)-1)
      session_menu_press(r_start, MENU_ACTION_OK, false);
   CHECK(session_wait_up(600), "session menu: retry launch after failure did not come up");
   CHECK(core_session_pending() == 2 && menu_session_setup_count() == 0,
         "session menu: retry launch did not clear staged ROMs via cb (count=%u)",
         menu_session_setup_count());
   CHECK(!string_is_equal(session_menu_top_label(),
            MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR),
         "session menu: successful launch did not leave Start Session");

   /* A staged ROM replaced by a directory must leave the session running. */
   open_menu();
   menu_session_setup_set_core(p->nohw_core, "Harness NoHW");
   snprintf(p->replaced_rom, sizeof(p->replaced_rom), "%s/replaced.bin", p->sess_dir);
   snprintf(p->moved_rom, sizeof(p->moved_rom), "%s/moved.bin", p->sess_dir);
   if ((f = fopen(p->replaced_rom, "wb")))
   {
      fputs("ROM before replacement", f);
      fclose(f);
   }
   CHECK(f, "session menu: could not write the ROM to replace");
   menu_session_setup_set_rom(0, p->sub_rom);
   menu_session_setup_set_rom(2, p->replaced_rom);
   CHECK(session_menu_open(DISPLAYLIST_SESSION_SETUP,
            MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR,
            MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP, "Start Session") == 7,
         "session menu: expected Start Session before replacing the ROM");
   CHECK(rename(p->replaced_rom, p->moved_rom) == 0 && path_mkdir(p->replaced_rom),
         "session menu: could not replace the staged ROM with a directory");
   r_start = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_START,
         MENU_SETTINGS_SESSION_START);
   session_menu_press(r_start, MENU_ACTION_OK, false);
   CHECK(task_content_load_pending() && !runloop_is_content_switching(),
         "session menu: validation was not queued before switching");
   CHECK(session_wait_up(600) && core_session_pending() == 2
         && string_is_equal(core_session_rom(0), p->fail_rom)
         && string_is_equal(core_session_rom(1), p->sub_rom),
         "session menu: rejected selection changed the live session");
   CHECK(menu_session_setup_count() == 2
         && string_is_equal(menu_session_setup_get_rom(0), p->sub_rom)
         && string_is_equal(menu_session_setup_get_rom(2), p->replaced_rom)
         && string_is_equal(session_menu_top_label(),
               MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR)
         && !(menu_state_get_ptr()->flags & MENU_ST_FLAG_PENDING_QUICK_MENU),
         "session menu: validation error lost the staged selection or menu");
   menu_session_setup_clear_roms();

   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   pump(LOAD_FRAMES);

   remove(p->lpl_path);
   remove(p->info_file);
   remove(p->other_info);
   remove(p->nohw_core);
   remove(p->other_core);
   remove(p->bad_core);
   remove(p->sub_rom);
   remove(p->fail_rom);
   remove(p->moved_rom);
   remove(p->sub_img);
#ifdef HAVE_COMPRESSION
   remove(p->zip_path);
#else
   remove(p->rom1_path);
   remove(p->rom2_path);
#endif
   rmdir(p->cores_dir);
   rmdir(p->sub_dir);
   CHECK(rmdir(p->replaced_rom) == 0, "session menu: replacement directory was not removed");
   rmdir(p->sess_dir);
   free(p);

   if (saved_content_dir)
   {
      configuration_set_string(settings, settings->paths.directory_menu_content,
            saved_content_dir);
      free(saved_content_dir);
   }
   if (saved_lib_dir)
   {
      configuration_set_string(settings, settings->paths.directory_libretro,
            saved_lib_dir);
      free(saved_lib_dir);
   }
   configuration_set_bool(settings,
         settings->bools.menu_navigation_browser_filter_supported_extensions_enable,
         saved_filter_ext);
   configuration_set_bool(settings,
         settings->bools.multimedia_builtin_imageviewer_enable, saved_img_view);
   configuration_set_bool(settings,
         settings->bools.multimedia_builtin_mediaplayer_enable, saved_media_play);
   configuration_set_bool(settings,
         settings->bools.core_info_cache_enable, saved_info_cache);
   core_info_deinit_list();
   core_info_free_current_core();
   core_info_init_list(harness_dir, settings->paths.directory_libretro,
         "so|dll", false, saved_info_cache, &cache_supported);

   menu_session_setup_clear_roms();
   menu_session_setup_set_core(NULL, NULL);
   filebrowser_clear_type();

   /* Restore single-console harness_core for subsequent lanes. */
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "session menu: could not restore single-console core");
   pump(LOAD_FRAMES);
   CHECK(core_is_up() && core_session_pending() == 0,
         "session menu: single-console restore failed");

   /* 6. Start-to-clear Core while a core is actively loaded must stay empty
    *    when DISPLAYLIST_SESSION_SETUP rebuilds, until re-entering from Main Menu. */
   {
      char active_core[512];
      strlcpy(active_core, path_get(RARCH_PATH_CORE), sizeof(active_core));
      CHECK(active_core[0] != '\0'
            && runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY,
            "session menu: expected active non-dummy core before Start-clear test");
      open_menu();
      menu_session_setup_clear_roms();
      menu_session_setup_set_core(NULL, NULL);
      CHECK(session_menu_open(DISPLAYLIST_MAIN_MENU, MENU_ENUM_LABEL_MAIN_MENU_STR,
               MENU_ENUM_LABEL_MAIN_MENU, "Main Menu") > 0,
            "session menu: Main Menu open failed before Start-clear test");
      row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_SETUP, 0);
      CHECK(row != (size_t)-1, "session menu: Start Session missing in active-core test");
      if (row != (size_t)-1)
         session_menu_press(row, MENU_ACTION_OK, true);
      CHECK(string_is_equal(menu_session_setup_get_core_path(), active_core),
            "session menu: active running core did not seed Core row (\"%s\")",
            menu_session_setup_get_core_path());
      row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_CORE,
            MENU_SETTINGS_SESSION_CORE);
      CHECK(row != (size_t)-1, "session menu: Core row missing in active-core test");
      if (row != (size_t)-1)
         session_menu_press(row, MENU_ACTION_START, true);
      CHECK(menu_session_setup_get_core_path()[0] == '\0',
            "session menu: Start on Core did not clear while core running (\"%s\")",
            menu_session_setup_get_core_path());
      CHECK(session_menu_open(DISPLAYLIST_SESSION_SETUP,
               MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR,
               MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP, "Start Session") == 5,
            "session menu: rebuild after Start-clear failed");
      CHECK(menu_session_setup_get_core_path()[0] == '\0',
            "session menu: Core snapped back to running core after rebuild (\"%s\")",
            menu_session_setup_get_core_path());
      /* Re-entering Start Session from Main Menu re-seeds when Core is empty. */
      CHECK(session_menu_open(DISPLAYLIST_MAIN_MENU, MENU_ENUM_LABEL_MAIN_MENU_STR,
               MENU_ENUM_LABEL_MAIN_MENU, "Main Menu") > 0,
            "session menu: Main Menu reopen failed");
      row = session_menu_find_enum(MENU_ENUM_LABEL_SESSION_SETUP, 0);
      if (row != (size_t)-1)
         session_menu_press(row, MENU_ACTION_OK, true);
      CHECK(string_is_equal(menu_session_setup_get_core_path(), active_core),
            "session menu: fresh Main Menu entry did not re-seed Core (\"%s\")",
            menu_session_setup_get_core_path());
      menu_session_setup_clear_roms();
      menu_session_setup_set_core(NULL, NULL);
      filebrowser_clear_type();
   }

   if (failures == had)
      fprintf(stderr, "[pass] session-menu-flow lane\n");
}
#endif

#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
/* A load without content names its saves after the core, not after
 * the content loaded before it. */
static void lane_contentless_names(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   content_ctx_info_t info;
   char nohw[600];
   char game[600];
   FILE *f;
   unsigned had = failures;

   harness_sibling(nohw, sizeof(nohw), "harness_core_nohw.so");
   snprintf(game, sizeof(game), "%s/names.bin", harness_dir);
   if ((f = fopen(game, "wb")))
   {
      fputs("harness content", f);
      fclose(f);
   }
   memset(&info, 0, sizeof(info));
   open_menu();

   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the contentless load was not started");
   pump(LOAD_FRAMES);
   CHECK(task_push_load_content_with_new_core_from_menu(nohw, game,
            &info, CORE_TYPE_PLAIN, NULL, NULL),
         "the content load was not started");
   pump(LOAD_FRAMES * 4);
   CHECK(core_is_up() && strstr(path_get(RARCH_PATH_BASENAME), "names"),
         "the content load did not name its saves after the content (\"%s\")",
         path_get(RARCH_PATH_BASENAME));

   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the second contentless load was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the second contentless load did not go through");
   CHECK(path_is_empty(RARCH_PATH_BASENAME),
         "the contentless load kept the content's name \"%s\"",
         path_get(RARCH_PATH_BASENAME));
   CHECK(    !strstr(runloop_st->name.savestate, "names")
         &&  strstr(runloop_st->name.savestate, "content_load_harness"),
         "the contentless load saves states to \"%s\"",
         runloop_st->name.savestate);

   remove(game);
   if (failures == had)
      fprintf(stderr, "[pass] contentless-names lane\n");
}
#endif

#ifdef HAVE_REWIND
/* The rewind buffer is one full serialize of the core: a load leaves
 * it for the frame after, which takes it before the core runs. */
static void lane_rewind_after_load(void)
{
   struct load_frame log[LOAD_FRAMES];
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool rewind_enable          = settings->bools.rewind_enable;
   unsigned n, i;
   unsigned had = failures;

   configuration_set_bool(settings, settings->bools.rewind_enable, true);
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load was not started");
   for (n = 0; n < LOAD_FRAMES && runloop_is_content_switching(); n++)
   {
      runloop_iterate();
      task_queue_check();
      CHECK(!(runloop_st->rewind_st.flags
               & STATE_MGR_REWIND_ST_FLAG_INIT_ATTEMPTED),
            "frame %u of the load set up the rewind buffer", n);
   }
   CHECK(!runloop_is_content_switching() && core_is_up(),
         "the load did not finish");
   CHECK(runloop_st->rewind_st.flags & STATE_MGR_REWIND_ST_FLAG_INIT_PENDING,
         "the load did not leave the rewind buffer for the frame after");
   for (i = 0; i < 2 && !(runloop_st->rewind_st.flags
            & STATE_MGR_REWIND_ST_FLAG_INIT_ATTEMPTED); i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   CHECK(i == 1,
         "the rewind buffer was set up %u frames after the load, not on "
         "the first", i);
   CHECK(!(runloop_st->rewind_st.flags & STATE_MGR_REWIND_ST_FLAG_INIT_PENDING),
         "the rewind buffer is still pending after it was set up");

   command_event(CMD_EVENT_REWIND_DEINIT, NULL);
   configuration_set_bool(settings, settings->bools.rewind_enable,
         rewind_enable);
   if (failures == had)
      fprintf(stderr, "[pass] rewind-after-load lane\n");
}
#endif

#if defined(HAVE_DYNAMIC) && defined(HAVE_THREADS)
/* A staged load opens the core's library on the task worker, off the
 * frame-loop thread, and the core stage takes that handle; a same-core
 * reload still comes up on fresh statics, because the open waits for
 * the old handle to be released. */
static void lane_core_preloaded(void)
{
   settings_t *settings = config_get_ptr();
   unsigned long load_tid, init_tid;
   unsigned had = failures;

   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   open_menu();

   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the core did not come up");
   CHECK(core_inits() == 1, "the core came up %u times", core_inits());

   load_tid = core_export_ul("harness_core_load_tid");
   init_tid = core_export_ul("harness_core_init_tid");
   CHECK(load_tid != 0 && init_tid != 0, "the core did not record its threads");
   CHECK(load_tid != init_tid,
         "the library was opened on the frame-loop thread, not a worker");

   /* Same core again: the old handle is released before the open, so
    * the reloaded instance's statics are its own */
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the reload did not go through");
   CHECK(core_inits() == 1,
         "the reload came up on the previous instance's statics (inits %u)",
         core_inits());
   CHECK(core_export_ul("harness_core_load_tid") != core_export_ul("harness_core_init_tid"),
         "the reload's library open was not on a worker");

   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(2);

   if (failures == had)
      fprintf(stderr, "[pass] core-preloaded lane\n");
}
#endif

static void lane_one_at_a_time(void)
{
   struct load_frame log[LOAD_FRAMES];
   unsigned n;
   unsigned had = failures;

   open_menu();
   hook_install();

   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload was not started");
   CHECK(!task_push_load_contentless_core_from_menu(core_path),
         "a second load was started over one in flight");
   CHECK(runloop_is_content_switching(),
         "the refused request ended the load in flight");

   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && !runloop_is_content_switching(),
         "the load did not finish within %u frames", LOAD_FRAMES);
   CHECK(core_is_up() && core_inits() == 1, "the first load did not go through");
   runloop_iterate();

   if (failures == had)
      fprintf(stderr, "[pass] one-at-a-time lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: cloud backups left to the sync                                */
/* ------------------------------------------------------------------ */

/* A content load lists nothing under <core assets>/cloud_backups: the
 * temps unfinished cloud sync copies left there go at the next sync,
 * a few entries a frame. */
static void lane_cloud_backups_left(const char *dir)
{
   struct load_frame log[LOAD_FRAMES];
   char saved[DIR_MAX_LENGTH];
   char assets[600], sub[700], tmp[800];
   int64_t mtime        = 0;
   unsigned n;
   unsigned had         = failures;
   settings_t *settings = config_get_ptr();

   snprintf(assets, sizeof(assets), "%s/cloud_assets", dir);
   snprintf(sub, sizeof(sub), "%s/cloud_backups/saves", assets);
   CHECK(path_mkdir(sub), "could not make %s", sub);
   snprintf(tmp, sizeof(tmp),
         "%s/save - 2026-11-07 09-00-00 - cloud-sync - deleted.srm.tmp", sub);
   CHECK(filestream_write_file(tmp, "x", 1), "could not write %s", tmp);
   /* Left by an earlier process */
   CHECK(path_get_mtime(tmp, &mtime) && path_set_mtime(tmp, mtime - 3600),
         "could not date %s", tmp);
   strlcpy(saved, settings->paths.directory_core_assets, sizeof(saved));
   strlcpy(settings->paths.directory_core_assets, assets,
         sizeof(settings->paths.directory_core_assets));

   open_menu();
   hook_install();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload was not started");
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && !runloop_is_content_switching(),
         "the load did not finish within %u frames", LOAD_FRAMES);
   runloop_iterate();
   CHECK(core_is_up(), "no core after the load");
   CHECK(path_is_valid(tmp), "the content load swept cloud_backups");

   strlcpy(settings->paths.directory_core_assets, saved,
         sizeof(settings->paths.directory_core_assets));
   filestream_delete(tmp);
   path_rmdir(sub);
   snprintf(sub, sizeof(sub), "%s/cloud_backups", assets);
   path_rmdir(sub);
   path_rmdir(assets);

   if (failures == had)
      fprintf(stderr, "[pass] cloud-backups-left lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: reinit deferred                                               */
/* ------------------------------------------------------------------ */

static void lane_reinit_deferred(void)
{
   struct load_frame log[LOAD_FRAMES];
   unsigned n;
   unsigned had = failures;

   open_menu();
   hook_install();

   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload was not started");
   /* Past the close: the old drivers are up with no core behind them. */
   pump(1);
   CHECK(!core_is_up() && hook_installed(), "not at the close stage");

   command_event(CMD_EVENT_REINIT, NULL);
   CHECK(hook_installed(),
         "a reinit rebuilt the drivers in the middle of the load");

   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && !runloop_is_content_switching(),
         "the load did not finish within %u frames", LOAD_FRAMES);
   CHECK(!hook_installed() && core_is_up(),
         "the load did not rebuild the drivers itself");
   runloop_iterate();

   if (failures == had)
      fprintf(stderr, "[pass] reinit-deferred lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: fallback                                                      */
/* ------------------------------------------------------------------ */

static void lane_fallback(void)
{
   struct load_frame log[LOAD_FRAMES];
   char bogus[512];
   unsigned n;
   unsigned had = failures;

   snprintf(bogus, sizeof(bogus), "%.500s.missing", core_path);

   open_menu();
   hook_install();

   CHECK(task_push_load_contentless_core_from_menu(bogus),
         "the load of a missing core was not started");
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && !runloop_is_content_switching(),
         "the load did not finish within %u frames", LOAD_FRAMES);
   CHECK(video_state_get_ptr()->data != NULL, "no drivers after the fallback");
   CHECK(!hook_installed(), "the drivers were not rebuilt for the fallback");
   CHECK(runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY,
         "the fallback is not the dummy core");
   runloop_iterate();
   CHECK(menu_is_up(), "menu not up after a failed load");

   /* Back on the harness core for the shutdown. */
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload after the fallback was not started");
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && core_is_up()
         && runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY,
         "the reload after the fallback did not go through");
   runloop_iterate();

   if (failures == had)
      fprintf(stderr, "[pass] fallback lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: hardware-render request                                       */
/* ------------------------------------------------------------------ */

/* The core makes its hardware-render request during the core stage,
 * while the previous session's drivers are still up.  The request is
 * for a context those drivers never built: freeing them must not
 * destroy it (the core's context_destroy before any context_reset -
 * a hardware core then runs with no context), and drivers_init must
 * still see it.  Context flags set in that window are for the next
 * context too, so they defer rather than land on the one being freed. */
/* A context that takes flags, standing in for a GL context's: the
 * null driver's has no set_flags, which defers by itself and proves
 * nothing. */
static unsigned ctx_flags_applied;
static void ctx_set_flags(void *data, uint32_t flags)
{
   (void)data; (void)flags;
   ctx_flags_applied++;
}

static void lane_hw_request(void)
{
   struct load_frame log[LOAD_FRAMES];
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned n;
   unsigned had = failures;

   open_menu();
   hook_install();

   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload was not started");
   /* Past the close and the core stage: the request has been made
    * on the old drivers. */
   pump(2);
   CHECK(core_is_up() && hook_installed(), "not at the core stage");
   CHECK(video_st->hw_render.context_reset != NULL,
         "the core's hardware-render request was not taken");
   {
      gfx_ctx_flags_t flags;
      void (*saved)(void*, uint32_t) = video_st->current_video_context.set_flags;
      video_st->current_video_context.set_flags = ctx_set_flags;
      ctx_flags_applied = 0;
      flags.flags = 0;
      BIT32_SET(flags.flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT);
      video_context_driver_set_flags(&flags);
      video_st->current_video_context.set_flags = saved;
      CHECK(ctx_flags_applied == 0,
            "context flags set mid-load landed on the context being freed");
      CHECK(video_st->deferred_flag_data.flags == flags.flags
            && (video_driver_get_disp_flags()
               & VIDEO_FLAG_DEFERRED_VIDEO_CTX_DRIVER_SET_FLAGS),
            "context flags set mid-load were not deferred to the next context");
   }

   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && !hook_installed() && core_is_up(),
         "the load did not go through");
   CHECK(core_export("harness_core_hw_destroys") == 0,
         "the new core's context was destroyed before it was reset (%u)",
         core_export("harness_core_hw_destroys"));
   CHECK(video_st->hw_render.context_reset != NULL
         && video_st->hw_render.context_destroy != NULL,
         "the hardware-render request did not survive the driver rebuild");
   runloop_iterate();

   if (failures == had)
      fprintf(stderr, "[pass] hw-request lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: the queue survives the load                                   */
/* ------------------------------------------------------------------ */

/* A load onto a running session applies the task-queue settings and
 * leaves the queue alone: the worker keeps its thread and a task in
 * flight keeps running.  Under the threaded queue the worker's thread
 * id is the witness - a queue rebuilt by the load spawns a new one. */
static sthread_tls_t probe_tls;
static void         *probe_seen[2];
static unsigned      probe_done;
static retro_atomic_int_t long_task_release;
static unsigned      long_task_retired;

/* The first probe marks the worker's thread-local slot; the second
 * reads it.  A worker thread the load rebuilt carries no mark. */
static void probe_handler(retro_task_t *task)
{
   probe_seen[probe_done] = sthread_tls_get(&probe_tls);
   sthread_tls_set(&probe_tls, (void*)1);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}
static void probe_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   (void)task; (void)task_data; (void)user_data; (void)err;
   probe_done++;
}
static void long_handler(retro_task_t *task)
{
   if (retro_atomic_load_acquire_int(&long_task_release))
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   else
      retro_sleep(1);
}
static void long_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   (void)task; (void)task_data; (void)user_data; (void)err;
   long_task_retired++;
}

static retro_task_t *push_task(retro_task_handler_t handler,
      retro_task_callback_t callback)
{
   retro_task_t *task = task_init();
   if (!task)
      return NULL;
   task->handler  = handler;
   task->callback = callback;
   task->flags   |= RETRO_TASK_FLG_MUTE;
   task_queue_push(task);
   return task;
}

static void lane_queue_survives(void)
{
   settings_t *settings = config_get_ptr();
   unsigned had = failures;
   unsigned i;

   /* Threaded Tasks on, as the setting the menu writes; the queue
    * swaps at the next check. */
   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   task_queue_check();
   if (!task_queue_is_threaded())
   {
      fprintf(stderr, "[skip] queue-survives lane (no threaded queue)\n");
      return;
   }

   probe_done        = 0;
   long_task_retired = 0;
   retro_atomic_store_release_int(&long_task_release, 0);
   CHECK(sthread_tls_create(&probe_tls), "no thread-local slot");
   CHECK(push_task(probe_handler, probe_callback) != NULL, "probe not pushed");
   for (i = 0; i < 200 && probe_done < 1; i++)
      pump(1);
   CHECK(probe_done == 1, "the first probe did not retire");
   CHECK(push_task(long_handler, long_callback) != NULL, "long task not pushed");
   pump(2);

   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload was not started");
   for (i = 0; i < LOAD_FRAMES && runloop_is_content_switching(); i++)
      pump(1);
   CHECK(!runloop_is_content_switching() && core_is_up(),
         "the load did not go through");
   CHECK(task_queue_is_threaded(), "the load turned the threaded queue off");
   CHECK(long_task_retired == 0, "the task in flight retired during the load");

   retro_atomic_store_release_int(&long_task_release, 1);
   CHECK(push_task(probe_handler, probe_callback) != NULL, "probe not pushed");
   for (i = 0; i < 200 && (probe_done < 2 || !long_task_retired); i++)
      pump(1);
   CHECK(probe_done == 2, "the second probe did not retire");
   CHECK(long_task_retired == 1, "the task in flight did not retire after the load");
   CHECK(probe_seen[0] == NULL && probe_seen[1] == (void*)1,
         "the load rebuilt the queue: a new worker thread after it");
   sthread_tls_delete(&probe_tls);

   /* Back to the inline queue for the rest. */
   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   task_queue_check();
   CHECK(!task_queue_is_threaded(), "the queue did not swap back");
   pump(1);

   if (failures == had)
      fprintf(stderr, "[pass] queue-survives lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: the close waits for a save in flight, presenting             */
/* ------------------------------------------------------------------ */

/* A save state task still inside the core when content closes: the
 * close must wait for it (the task calls the core's serialize, and
 * the close unloads the library), and the wait is spent in the frame
 * loop - frames presented, retro_run never entered - rather than
 * blocking inside one frame. */
/* Frames a close or quit waits with the save held inside the core */
#define SAVE_HELD_FRAMES 3
/* A close or quit that has not ended in this long never will */
#define SAVE_WAIT_MAX_USEC 60000000

static void core_hold_serialize(unsigned on)
{
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*fn)(unsigned) = lib
      ? (void (*)(unsigned))dylib_proc(lib, "harness_core_hold_serialize")
      : NULL;
   if (fn)
      fn(on);
}

static void lane_close_waits_for_save(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned had = failures;
   unsigned i, runs_at_wait = 0, presented_waiting = 0, waited = 0;
   bool ran_while_closing = false, held = false;
   retro_time_t deadline;
   settings_t *settings = config_get_ptr();

   /* The core runs (menu closed) so a save can be taken. */
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   pump(2);
   CHECK(core_is_up() && !menu_is_up(), "not running the core");

   /* A background save on the threaded queue serializes on a worker,
    * where the harness core holds it: the save is in flight when the
    * close comes however fast the machine writes it. */
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   task_queue_check();
   if (task_queue_is_threaded())
   {
      set_save_state_in_background(true);
      core_hold_serialize(1);
      held = true;
   }
   else
      fprintf(stderr, "[note] close-waits-for-save lane: no threaded "
            "queue, the save is not held\n");

   configuration_set_int(settings, settings->ints.state_slot, 0);
   CHECK(command_event(CMD_EVENT_SAVE_STATE, NULL), "save state not started");
   CHECK(content_save_state_in_progress(NULL), "no save task in flight");

   hook_install();
   open_menu();
   menu_st->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
   pump(1);
   CHECK(runloop_is_content_switching(), "the close did not start a staged load");

   /* The save is written under the per-frame I/O window, so the frames
    * it takes follow the machine's speed: a dozen on a release build,
    * some five hundred under TSan.  The bound is time, as the frames
    * are not paced; it only stops a close that never ends. */
   deadline = cpu_features_get_time_usec() + SAVE_WAIT_MAX_USEC;
   for (i = 0;    cpu_features_get_time_usec() < deadline
               && runloop_is_content_switching(); i++)
   {
      unsigned before = presented;
      pump(1);
      if (runloop_is_content_closing())
      {
         /* The old core is still loaded while the close waits: its
          * run count must stand still. */
         if (!waited)
            runs_at_wait = core_export("harness_core_runs");
         else if (core_export("harness_core_runs") != runs_at_wait)
            ran_while_closing = true;
         waited++;
         presented_waiting += presented - before;
         CHECK(!content_save_state_in_progress(NULL) || hook_installed(),
               "drivers rebuilt while the close was still waiting");
         if (held && waited == SAVE_HELD_FRAMES)
         {
            CHECK(core_export("harness_core_serialize_held"),
                  "the save was not inside the core while the close "
                  "waited");
            core_hold_serialize(0);
            held = false;
         }
      }
   }
   /* Never leave a worker inside the core */
   core_hold_serialize(0);
   set_save_state_in_background(false);
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   task_queue_check();
   CHECK(!runloop_is_content_switching(), "the close did not finish");
   CHECK(waited >= 1, "the close never waited for the save (%u frames)", waited);
   CHECK(presented_waiting >= 1,
         "no frame presented while the close waited (%u waits)", waited);
   CHECK(!content_save_state_in_progress(NULL), "the save task did not finish");
   CHECK(!ran_while_closing, "retro_run entered while the close waited");
   CHECK(runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY,
         "not on the dummy core after the close");

   /* Back on the harness core. */
   pump(2);
   {
      content_ctx_info_t content_info = {0};
      struct load_frame log[LOAD_FRAMES];
      unsigned n;
      CHECK(task_push_start_current_core(&content_info), "Start Core not started");
      n = run_load(log, LOAD_FRAMES);
      CHECK(n < LOAD_FRAMES && core_is_up(), "Start Core did not go through");
      pump(1);
   }

   if (failures == had)
      fprintf(stderr, "[pass] close-waits-for-save lane (%u frames waited, "
            "%u presented)\n", waited, presented_waiting);
}

#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
/* Whether the menu's current list holds an entry labelled @label */
static bool menu_list_has_label(const char *label)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *buf           = menu_list
      ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   size_t i;
   if (!buf)
      return false;
   for (i = 0; i < buf->size; i++)
      if (string_is_equal(buf->list[i].label, label))
         return true;
   return false;
}

/* ------------------------------------------------------------------ */
/* Lane: a waiting close leaves no core on the Main Menu              */
/* ------------------------------------------------------------------ */

/* Close Content on a core no one loaded by hand (a playlist launch
 * leaves no last core), while a save is still being written: the
 * menu is up and populated through the frames the close waits, with
 * the old core's system information still standing.  Once the close
 * is through no core is loaded, and the Main Menu offers Load Core,
 * not Unload Core. */
static void lane_close_waits_main_menu(void)
{
   struct menu_state *menu_st  = menu_state_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   unsigned had = failures;
   unsigned i, waited = 0;
   bool held = false, stale_seen = false;
   retro_time_t deadline;

   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   pump(2);
   CHECK(core_is_up() && !menu_is_up(), "not running the core");

   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   task_queue_check();
   if (task_queue_is_threaded())
   {
      set_save_state_in_background(true);
      core_hold_serialize(1);
      held = true;
   }

   configuration_set_int(settings, settings->ints.state_slot, 0);
   CHECK(command_event(CMD_EVENT_SAVE_STATE, NULL), "save state not started");

   open_menu();
   path_clear(RARCH_PATH_CORE_LAST);
   menu_st->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
   pump(1);
   CHECK(runloop_is_content_switching(), "the close did not start a staged load");

   deadline = cpu_features_get_time_usec() + SAVE_WAIT_MAX_USEC;
   for (i = 0;    cpu_features_get_time_usec() < deadline
               && runloop_is_content_switching(); i++)
   {
      pump(1);
      if (runloop_is_content_closing())
      {
         waited++;
         if (menu_list_has_label(MENU_ENUM_LABEL_CORE_LIST_UNLOAD_STR))
            stale_seen = true;
         if (held && waited == SAVE_HELD_FRAMES)
         {
            core_hold_serialize(0);
            held = false;
         }
      }
   }
   core_hold_serialize(0);
   set_save_state_in_background(false);
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   task_queue_check();
   CHECK(!runloop_is_content_switching(), "the close did not finish");
   pump(3);

   CHECK(!(runloop_st->system.info.library_name
            && *runloop_st->system.info.library_name),
         "a core is still named after the close (\"%s\")",
         runloop_st->system.info.library_name);
   CHECK(!menu_list_has_label(MENU_ENUM_LABEL_CORE_LIST_UNLOAD_STR),
         "the Main Menu offers Unload Core with no core loaded "
         "(%u frames waited, listed while waiting: %d)",
         waited, (int)stale_seen);
   CHECK(menu_list_has_label(MENU_ENUM_LABEL_CORE_LIST_STR),
         "the Main Menu does not offer Load Core after the close");

   /* Back on the harness core for the lanes after this one */
   {
      content_ctx_info_t content_info = {0};
      struct load_frame log[LOAD_FRAMES];
      unsigned n;
      path_set(RARCH_PATH_CORE, core_path);
      path_set(RARCH_PATH_CORE_LAST, core_path);
      CHECK(task_push_start_dummy_core(&content_info),
            "the dummy session was not started");
      n = run_load(log, LOAD_FRAMES);
      CHECK(n < LOAD_FRAMES, "the dummy session did not come up");
      CHECK(task_push_start_current_core(&content_info),
            "Start Core not started");
      n = run_load(log, LOAD_FRAMES);
      CHECK(n < LOAD_FRAMES && core_is_up(), "Start Core did not go through");
      pump(1);
   }

   if (failures == had)
      fprintf(stderr, "[pass] close-waits-main-menu lane (%u frames "
            "waited)\n", waited);
}
#endif

/* ------------------------------------------------------------------ */
/* Lane: a quit waits for a save in flight, presenting                */
/* ------------------------------------------------------------------ */

/* A quit while a save state is being written: the state file must be
 * whole before the exit, and the wait is spent in the frame loop -
 * frames presented, retro_run never entered - rather than inside the
 * quit.  CMD_EVENT_QUIT returns with the quit pending; runloop_iterate()
 * goes on returning 1 until the save is through, then finishes the
 * quit (shutdown begins only then) and returns -1.  The session ends
 * here, so this lane runs last. */
static bool state_task_in_flight(void)
{
   return content_save_state_in_progress(NULL)
       || content_load_state_in_progress(NULL);
}

static void lane_quit_waits_for_save(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   unsigned had = failures;
   unsigned i, runs_at_quit, presented_waiting = 0, waited = 0;
   bool shutdown_early = false, held = false, armed = false, seen_held = false;
   retro_time_t deadline;
   int ret = 1;

   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   pump(2);
   CHECK(core_is_up() && !menu_is_up(), "not running the core");

   /* The contentless core saves into a folder of its own, which the
    * lanes before have not made. */
   {
      char state_dir[PATH_MAX_LENGTH];
      fill_pathname_basedir(state_dir, runloop_st->name.savestate,
            sizeof(state_dir));
      path_mkdir(state_dir);
   }
   /* As in the close lane: a background save on the threaded queue,
    * held inside the core, so the quit finds it in flight however fast
    * the machine writes it. */
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   task_queue_check();
   if (task_queue_is_threaded())
   {
      set_save_state_in_background(true);
      core_hold_serialize(1);
      held  = true;
      armed = true;
   }
   else
      fprintf(stderr, "[note] quit-waits-for-save lane: no threaded "
            "queue, the save is not held\n");

   /* The slot's file exists from the lanes before, so the save first
    * loads it into the undo buffer and is only pushed once that load
    * is through: the quit has to wait for the pair. */
   configuration_set_int(settings, settings->ints.state_slot, 0);
   CHECK(command_event(CMD_EVENT_SAVE_STATE, NULL), "save state not started");
   CHECK(state_task_in_flight(), "no state task in flight");

   hook_install();
   runs_at_quit = core_export("harness_core_runs");
   command_event(CMD_EVENT_QUIT, NULL);
   CHECK(state_task_in_flight(),
         "the quit returned with the save already written: it waited "
         "inside the command");
   CHECK(!(runloop_st->flags & RUNLOOP_FLAG_SHUTDOWN_INITIATED),
         "shutdown began before the save was written");

   /* As the main loop drives it, the queue checked after each frame.
    * The bound is time, not frames: this loop's frames are not paced,
    * and a threaded queue's tasks take what time they take - a
    * hundred thousand frames go by in the 100 ms the save needs. It
    * only stops a quit that never ends. */
   deadline = cpu_features_get_time_usec() + SAVE_WAIT_MAX_USEC;
   for (i = 0; cpu_features_get_time_usec() < deadline; i++)
   {
      unsigned before = presented;
      ret = runloop_iterate();
      task_queue_check();
      if (ret == -1)
         break;
      waited++;
      presented_waiting += presented - before;
      if (runloop_st->flags & RUNLOOP_FLAG_SHUTDOWN_INITIATED)
         shutdown_early = true;
      /* The save reaches the core once its backup load is through:
       * held there for some frames, then let go. */
      if (held && waited >= SAVE_HELD_FRAMES
            && core_export("harness_core_serialize_held"))
      {
         seen_held = true;
         core_hold_serialize(0);
         held = false;
      }
   }
   /* Never leave a worker inside the core */
   core_hold_serialize(0);
   CHECK(!armed || seen_held,
         "the save was never inside the core while the quit waited");
   set_save_state_in_background(false);
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   task_queue_check();
   CHECK(ret == -1, "the loop did not end after the save (%u frames)", waited);
   CHECK(waited >= 1, "the quit never waited for the save (%u frames)", waited);
   CHECK(presented_waiting >= 1,
         "no frame presented while the quit waited (%u frames)", waited);
   CHECK(!shutdown_early, "shutdown began while the save was still writing");
   CHECK(!state_task_in_flight(), "the save did not finish");
   CHECK(core_export("harness_core_runs") == runs_at_quit,
         "retro_run entered while the quit waited");
   CHECK(runloop_st->flags & RUNLOOP_FLAG_SHUTDOWN_INITIATED,
         "the quit did not finish");

   if (failures == had)
      fprintf(stderr, "[pass] quit-waits-for-save lane (%u frames waited, "
            "%u presented)\n", waited, presented_waiting);
}

/* ------------------------------------------------------------------ */
/* Lane: host setup waits for the relay query from the frame loop      */
/* ------------------------------------------------------------------ */

#ifdef HAVE_NETWORKING
/* Hosting through a lobby relay: the relay's address is asked of the
 * lobby server, and host setup is put off to a main-thread task until
 * the answer is in (or its bound passes) instead of waiting inside the
 * command.  The query is a real HTTP task: whether the lobby answers,
 * refuses or cannot be reached, the command must return with the
 * setup queued, frames must keep presenting, and the setup must run
 * once the query is settled. */
static void lane_host_setup_deferred(void)
{
   settings_t *settings = config_get_ptr();
   unsigned had = failures;
   unsigned i, frames = 0, before;
   retro_time_t started, took;

   configuration_set_bool(settings, settings->bools.netplay_use_mitm_server, true);
   strlcpy(settings->arrays.netplay_mitm_server, "nyc",
         sizeof(settings->arrays.netplay_mitm_server));

   hook_install();
   open_menu();
   netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL);

   started = cpu_features_get_time_usec();
   command_event(CMD_EVENT_NETPLAY_INIT, NULL);
   took    = cpu_features_get_time_usec() - started;

   CHECK(netplay_host_setup_pending(),
         "host setup was not deferred on the pending relay query");
   CHECK(took < 100000, "the command blocked for %lld us", (long long)took);

   before = presented;
   for (i = 0; i < 20000 && netplay_host_setup_pending(); i++)
   {
      pump(1);
      frames++;
      retro_sleep(1);
   }
   CHECK(!netplay_host_setup_pending(), "host setup never ran");
   CHECK(presented - before >= 1,
         "no frame presented while host setup waited (%u frames)", frames);

   command_event(CMD_EVENT_NETPLAY_DEINIT, NULL);
   netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
   configuration_set_bool(settings, settings->bools.netplay_use_mitm_server, false);
   pump(1);

   if (failures == had)
      fprintf(stderr, "[pass] host-setup-deferred lane (%u frames, command %lld us)\n",
            frames, (long long)took);
}
#endif

/* ------------------------------------------------------------------ */
/* Lane: acceptance - no task or list work holds a frame              */
/* ------------------------------------------------------------------ */

/* The UI non-blocking plan's acceptance test: with Threaded Tasks off,
 * a run through menu navigation, playlist browsing, overlay switching,
 * the Explore index and a content load produces no handler that holds
 * the frame thread past a frame's budget.  The watchdog is the queue's
 * own slow-handler callback, the one debug builds register; a content
 * load's stages that run the core's own load and the driver rebuild
 * are not counted (task_content_is_load_stage).  Timings mean nothing
 * under a sanitizer, so there the paths run but only report. */

#define ACCEPT_BUDGET_USEC 16000
#define ACCEPT_ENTRIES     10000

static unsigned     accept_over;
static retro_time_t accept_worst;
static char         accept_worst_title[128];

static void accept_slow_cb(retro_task_t *task, retro_time_t usec)
{
   if (task_content_is_load_stage(task))
      return;
   accept_over++;
   if (usec > accept_worst)
   {
      accept_worst = usec;
      strlcpy(accept_worst_title, task->title ? task->title : "(untitled)",
            sizeof(accept_worst_title));
   }
}

/* Frames as the main loop runs them, with the watchdog kept armed:
 * a debug build's configure re-registers its own on every load. */
static void accept_pump(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      task_queue_set_slow_handler_cb(accept_slow_cb, ACCEPT_BUDGET_USEC);
      runloop_iterate();
      task_queue_check();
   }
}

static bool accept_task_any(retro_task_t *task, void *user_data)
{
   (void)task; (void)user_data;
   return true;
}

/* Frames until the queue holds nothing, bounded. */
static unsigned accept_settle(unsigned cap)
{
   task_finder_data_t find;
   unsigned n = 0;
   find.func     = accept_task_any;
   find.userdata = NULL;
   do
   {
      accept_pump(1);
      n++;
   } while (n < cap && (task_queue_find(&find)
            || playlist_init_cached_pending()
            || runloop_is_content_switching()));
   return n;
}

static menu_rows_t *accept_selection_buf(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   return menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
}

/* Builds a screen the way opening it does. */
static size_t accept_open_screen(enum menu_displaylist_ctl_state type,
      const char *label, enum msg_hash_enums label_enum, const char *path)
{
   menu_displaylist_info_t info;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf           = accept_selection_buf();
   menu_rows_t *menu_stack    = MENU_LIST_GET(menu_st->entries.list, 0);

   if (!buf || !menu_stack)
      return 0;
   menu_entries_clear(buf);
   menu_entries_append(menu_stack, path, label, label_enum,
         MENU_SETTING_ACTION, 0, 0, NULL);
   menu_displaylist_info_init(&info);
   info.list          = buf;
   info.path          = strdup(path);
   info.label         = strdup(label);
   info.enum_idx      = label_enum;
   info.type          = MENU_SETTING_ACTION;
   info.directory_ptr = 0;
   menu_displaylist_ctl(type, &info, config_get_ptr());
   menu_displaylist_process(&info);
   menu_displaylist_info_free(&info);
   return buf->size;
}

/* OK on the entry whose path contains @needle, as a tap does. */
static bool accept_press_ok(const char *needle)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf           = accept_selection_buf();
   size_t i;
   if (!buf)
      return false;
   for (i = 0; i < buf->size; i++)
   {
      const char *p = buf->list[i].path;
      if (p && strstr(p, needle))
      {
         char entry_path_text[NAME_MAX_LENGTH];
         char entry_value_text[NAME_MAX_LENGTH];
         struct menu_row_view entry;
         menu_st->selection_ptr = i;
         MENU_ENTRY_INITIALIZE(entry);
         entry.path_buffer = entry_path_text;
         entry.value_buffer = entry_value_text;
         entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED
                      | MENU_ENTRY_FLAG_LABEL_ENABLED
                      | MENU_ENTRY_FLAG_VALUE_ENABLED;
         menu_entry_get(&entry, 0, i, NULL, true);
         menu_entry_action(&entry, i, MENU_ACTION_OK);
         return true;
      }
   }
   return false;
}

/* A little msgpack, enough to write a libretrodb file. */
typedef struct { uint8_t *d; size_t len, cap; } accept_buf_t;

static void accept_put(accept_buf_t *b, const void *p, size_t n)
{
   if (b->len + n > b->cap)
   {
      size_t want = b->cap ? b->cap * 2 : 256;
      while (want < b->len + n)
         want *= 2;
      b->d   = (uint8_t*)realloc(b->d, want);
      b->cap = want;
   }
   memcpy(b->d + b->len, p, n);
   b->len += n;
}
static void accept_byte(accept_buf_t *b, uint8_t v) { accept_put(b, &v, 1); }
static void accept_str(accept_buf_t *b, const char *s)
{
   size_t n = strlen(s);
   if (n < 32)
      accept_byte(b, (uint8_t)(0xa0 | n));
   else
   {
      accept_byte(b, 0xd9);
      accept_byte(b, (uint8_t)n);
   }
   accept_put(b, s, n);
}
static void accept_uint(accept_buf_t *b, unsigned v)
{
   accept_byte(b, 0xcd);
   accept_byte(b, (uint8_t)(v >> 8));
   accept_byte(b, (uint8_t)v);
}

static uint32_t accept_crc(unsigned sys, unsigned g)
{
   return 0x100000u * (sys + 1) + g * 7u + 1u;
}

/* One database of ACCEPT_ENTRIES records that the playlist of the
 * same name matches by crc, so the Explore index has every entry to
 * categorise. */
static bool accept_write_db(const char *path, unsigned sys)
{
   static const char *genres[] = { "Action", "Puzzle", "Racing" };
   accept_buf_t body, meta;
   uint8_t hdr[16];
   uint64_t off;
   unsigned g;
   int i;
   FILE *f;

   memset(&body, 0, sizeof(body));
   memset(&meta, 0, sizeof(meta));
   for (g = 0; g < ACCEPT_ENTRIES; g++)
   {
      char name[64];
      uint32_t crc = accept_crc(sys, g);
      uint8_t c[4];
      snprintf(name, sizeof(name), "Accept S%u N%05u", sys, g);
      c[0] = (uint8_t)(crc >> 24); c[1] = (uint8_t)(crc >> 16);
      c[2] = (uint8_t)(crc >> 8);  c[3] = (uint8_t)crc;
      accept_byte(&body, 0x85);
      accept_str(&body, "name");        accept_str(&body, name);
      accept_str(&body, "crc");
      accept_byte(&body, 0xc4); accept_byte(&body, 4); accept_put(&body, c, 4);
      accept_str(&body, "developer");   accept_str(&body, genres[(g / 3) % 3]);
      accept_str(&body, "genre");       accept_str(&body, genres[g % 3]);
      accept_str(&body, "releaseyear"); accept_uint(&body, 1985 + (g % 12));
   }
   accept_byte(&body, 0xc0);
   accept_byte(&meta, 0x81);
   accept_str(&meta, "count");
   accept_uint(&meta, ACCEPT_ENTRIES);

   off = 16 + (uint64_t)body.len;
   memcpy(hdr, "RARCHDB", 7);
   hdr[7] = 0;
   for (i = 0; i < 8; i++)
      hdr[8 + i] = (uint8_t)(off >> (56 - 8 * i));
   if ((f = fopen(path, "wb")))
   {
      fwrite(hdr, 1, sizeof(hdr), f);
      fwrite(body.d, 1, body.len, f);
      fwrite(meta.d, 1, meta.len, f);
      fclose(f);
   }
   free(body.d);
   free(meta.d);
   return f != NULL;
}

static bool accept_write_playlist(const char *path, unsigned sys,
      const char *db)
{
   unsigned g;
   FILE *f = fopen(path, "wb");
   if (!f)
      return false;
   fprintf(f, "{\n  \"version\": \"1.5\",\n  \"items\": [\n");
   for (g = 0; g < ACCEPT_ENTRIES; g++)
      fprintf(f,
            "    { \"path\": \"/nowhere/s%u/g%05u.bin\", \"label\": \"Accept S%u N%05u\","
            " \"core_path\": \"DETECT\", \"core_name\": \"DETECT\","
            " \"crc32\": \"%08X|crc\", \"db_name\": \"%s\" }%s\n",
            sys, g, sys, g, (unsigned)accept_crc(sys, g), db,
            (g + 1 < ACCEPT_ENTRIES) ? "," : "");
   fprintf(f, "  ]\n}\n");
   fclose(f);
   return true;
}

static bool accept_write_overlay(const char *dir, char *cfg, size_t len)
{
   unsigned o, d;
   char img[600];
   FILE *f;
   snprintf(img, sizeof(img), "%s/img.png", dir);
   if (!(f = fopen(img, "wb")))
      return false;
   fputc(0, f);
   fclose(f);
   snprintf(cfg, len, "%s/accept.cfg", dir);
   if (!(f = fopen(cfg, "wb")))
      return false;
   fprintf(f, "overlays = 3\n");
   for (o = 0; o < 3; o++)
   {
      fprintf(f, "overlay%u_name = ol%u\n", o, o);
      fprintf(f, "overlay%u_full_screen = true\n", o);
      fprintf(f, "overlay%u_rect = \"0.0,0.0,1.0,1.0\"\n", o);
      fprintf(f, "overlay%u_overlay = img.png\n", o);
      fprintf(f, "overlay%u_descs = 40\n", o);
      for (d = 0; d < 40; d++)
      {
         fprintf(f, "overlay%u_desc%u = \"a,0.5,0.5,rect,0.1,0.1\"\n", o, d);
         fprintf(f, "overlay%u_desc%u_overlay = img.png\n", o, d);
      }
   }
   fclose(f);
   return true;
}

static void lane_acceptance(const char *dir)
{
   settings_t *settings = config_get_ptr();
   unsigned had = failures;
   char pl_dir[512], db_dir[512], path[640], ol_cfg[600];
   unsigned s, frames = 0;
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
   bool timed = false;
#else
   bool timed = true;
#endif

   snprintf(pl_dir, sizeof(pl_dir), "%s/accept_playlists", dir);
   snprintf(db_dir, sizeof(db_dir), "%s/accept_rdb", dir);
   path_mkdir(pl_dir);
   path_mkdir(db_dir);
   for (s = 0; s < 2; s++)
   {
      char db[64];
      snprintf(db, sizeof(db), "Accept System %u.lpl", s);
      snprintf(path, sizeof(path), "%s/%s", pl_dir, db);
      CHECK(accept_write_playlist(path, s, db), "fixture playlist not written");
      snprintf(path, sizeof(path), "%s/Accept System %u.rdb", db_dir, s);
      CHECK(accept_write_db(path, s), "fixture database not written");
   }
   CHECK(accept_write_overlay(pl_dir, ol_cfg, sizeof(ol_cfg)),
         "fixture overlay not written");
   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   strlcpy(settings->paths.directory_playlist, pl_dir,
         sizeof(settings->paths.directory_playlist));

   accept_over  = 0;
   accept_worst = 0;
   accept_worst_title[0] = '\0';
   open_menu();
   frames += accept_settle(200);

   /* Menu navigation: the main menu, every setting, the history. */
   accept_open_screen(DISPLAYLIST_MAIN_MENU,
         MENU_ENUM_LABEL_MAIN_MENU_STR, MENU_ENUM_LABEL_MAIN_MENU, "");
   frames += accept_settle(200);
   accept_open_screen(DISPLAYLIST_SETTINGS_ALL,
         MENU_ENUM_LABEL_SETTINGS_STR, MENU_ENUM_LABEL_SETTINGS, "");
   frames += accept_settle(200);
   accept_open_screen(DISPLAYLIST_HISTORY,
         MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR,
         MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY, "");
   frames += accept_settle(200);

   /* Playlist browsing: the Playlists screen, then each playlist. */
   for (s = 0; s < 2; s++)
   {
      char leaf[32];
      snprintf(leaf, sizeof(leaf), "Accept System %u.lpl", s);
      CHECK(accept_open_screen(DISPLAYLIST_DATABASE_PLAYLISTS,
            MENU_ENUM_LABEL_PLAYLISTS_TAB_STR, MENU_ENUM_LABEL_PLAYLISTS_TAB,
            pl_dir) > 0, "the Playlists screen was empty");
      CHECK(accept_press_ok(leaf), "no %s to open", leaf);
      frames += accept_settle(2000);
      CHECK(accept_selection_buf() && accept_selection_buf()->size > 1,
            "playlist %s did not list its entries", leaf);
   }

#ifdef HAVE_OVERLAY
   /* Overlay switching: load a pack, then step through it. */
   strlcpy(settings->paths.path_overlay, ol_cfg,
         sizeof(settings->paths.path_overlay));
   configuration_set_bool(settings, settings->bools.input_overlay_enable, true);
   command_event(CMD_EVENT_OVERLAY_INIT, NULL);
   frames += accept_settle(2000);
   for (s = 0; s < 3; s++)
   {
      command_event(CMD_EVENT_OVERLAY_NEXT, NULL);
      frames += accept_settle(200);
   }
   configuration_set_bool(settings, settings->bools.input_overlay_enable, false);
   command_event(CMD_EVENT_OVERLAY_UNLOAD, NULL);
   frames += accept_settle(200);
#endif

#ifdef HAVE_LIBRETRODB
   /* The Explore index over the same playlists. */
   menu_explore_free();
   CHECK(task_push_menu_explore_init(pl_dir, db_dir), "explore not pushed");
   frames += accept_settle(4000);
   CHECK(menu_explore_state_entry_count(NULL) == 2 * ACCEPT_ENTRIES,
         "the Explore index holds %u entries, not %u",
         (unsigned)menu_explore_state_entry_count(NULL), 2 * ACCEPT_ENTRIES);
   menu_explore_free();
#endif

   /* A content load. */
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load was not started");
   frames += accept_settle(200);
   CHECK(core_is_up(), "the load did not go through");

   task_queue_set_slow_handler_cb(NULL, 0);
   for (s = 0; s < 2; s++)
   {
      snprintf(path, sizeof(path), "%s/Accept System %u.lpl", pl_dir, s);
      remove(path);
      snprintf(path, sizeof(path), "%s/Accept System %u.rdb", db_dir, s);
      remove(path);
   }
   remove(ol_cfg);
   snprintf(path, sizeof(path), "%s/img.png", pl_dir);
   remove(path);
   rmdir(pl_dir);
   rmdir(db_dir);

   if (timed)
      CHECK(accept_over == 0,
            "%u handler call(s) held the frame thread past %d ms; worst %lld us "
            "(%s)", accept_over, ACCEPT_BUDGET_USEC / 1000,
            (long long)accept_worst, accept_worst_title);
   if (failures == had)
      fprintf(stderr, "[%s] acceptance lane (%u frames, %u over budget%s%s)\n",
            timed ? "pass" : "report", frames, accept_over,
            accept_over ? ", worst: " : "", accept_over ? accept_worst_title : "");
}

/* ------------------------------------------------------------------ */
/* Lanes: answered once the work is through                            */
/* ------------------------------------------------------------------ */

/* A command interface of the test's own: which sender a reply is for
 * is 'source' at the time of the reply, as with the network
 * interface's last datagram source. */
static int      rr_source;
static unsigned rr_replies;
static int      rr_reply_to;          /* the sender the reply went to */
static char     rr_reply[128];
static bool     rr_in_command;        /* inside the command handler */
static unsigned rr_in_command_replies;
static unsigned rr_state_calls;       /* core state calls by the handler */
static unsigned rr_polled_switching;  /* polls during a content load */
#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
static bool rr_replied_on_dummy;
#ifdef HAVE_COMMAND
static const char *rr_pending_request;
static bool rr_dispatched_during_validation;
#endif
#endif

static void rr_record(int to, const char *s, size_t len)
{
   rr_replies++;
   if (rr_in_command)
      rr_in_command_replies++;
   rr_reply_to = to;
#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
   rr_replied_on_dummy = core_is_up() && runloop_is_inited()
      && runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY
      && !runloop_is_content_switching();
#endif
   if (len >= sizeof(rr_reply))
      len = sizeof(rr_reply) - 1;
   memcpy(rr_reply, s, len);
   rr_reply[len] = '\0';
}

static void rr_replier(command_t *cmd, const char *s, size_t len)
{
   (void)cmd;
   rr_record(rr_source, s, len);
}

static void *rr_reply_dest(command_t *cmd)
{
   int *dest = (int*)malloc(sizeof(int));
   (void)cmd;
   if (dest)
      *dest = rr_source;
   return dest;
}

static void rr_reply_to_cb(command_t *cmd, void *dest, const char *s, size_t len)
{
   (void)cmd;
   rr_record(*(int*)dest, s, len);
}

static void rr_poll(command_t *cmd)
{
   (void)cmd;
   if (runloop_is_content_switching())
      rr_polled_switching++;
#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && defined(HAVE_MENU) && defined(HAVE_COMMAND)
   if (rr_pending_request)
   {
      const char *name = rr_pending_request;
      rr_pending_request = NULL;
      rr_dispatched_during_validation = task_content_load_pending()
         && !runloop_is_content_switching() && command_run(cmd, name, "");
   }
#endif
}

static bool rr_run(command_t *cmd,
      bool (*handler)(command_t *cmd, const char *arg), const char *arg)
{
   unsigned before = core_export("harness_core_state_calls");
   bool ok;
   rr_in_command  = true;
   ok             = handler(cmd, arg);
   rr_in_command  = false;
   rr_state_calls = core_export("harness_core_state_calls") - before;
   return ok;
}

/* Runs @handler as a command, then frames until it is answered. */
static bool rr_ask(command_t *cmd,
      bool (*handler)(command_t *cmd, const char *arg), const char *arg)
{
   unsigned n;
   bool ok;
   rr_replies  = rr_in_command_replies = 0;
   rr_reply[0] = '\0';
   ok          = rr_run(cmd, handler, arg);
   for (n = 0; n < 5000 && !rr_replies; n++)
      pump(1);
   return ok;
}

/* Frames a reply has to turn up in once the load it answers is
 * through: it is sent from the same frame. */
#define RR_REPLY_GRACE_FRAMES 30

/* As rr_ask(), for a command that must not be answered: waits for the
 * load the command started to be through, then a grace period for a
 * reply that should not come. rr_ask() waited out its whole bound -
 * 5000 frames, 83 s at 60 Hz - for the reply that never comes. */
static bool rr_ask_unanswered(command_t *cmd,
      bool (*handler)(command_t *cmd, const char *arg), const char *arg)
{
   unsigned n;
   bool ok;
   rr_replies  = rr_in_command_replies = 0;
   rr_reply[0] = '\0';
   ok          = rr_run(cmd, handler, arg);
   for (n = 0; n < 5000
         && (   runloop_is_content_switching()
             || (content_state_get_ptr()->flags
                & CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING)); n++)
      pump(1);
   for (n = 0; n < RR_REPLY_GRACE_FRAMES && !rr_replies; n++)
      pump(1);
   return ok;
}

/* The harness core running, the menu closed. */
static void run_harness_core(void)
{
   if (     !core_is_up()
         || runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY)
   {
      CHECK(task_push_load_contentless_core_from_menu(core_path),
            "the load was not started");
      pump(200);
   }
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   pump(2);
}

#ifdef HAVE_BSV_MOVIE

/* PLAY_REPLAY_SLOT answers with the replay's handle, which the movie
 * task installs from its callback.  The command returns at once and
 * the reply follows from the frame loop, to the sender that asked;
 * the frame is not held while the task runs.  With the interface torn
 * down in between, the reply is dropped and the next command is
 * served. */
static void lane_replay_reply(const char *dir)
{
   runloop_state_t      *runloop_st = runloop_state_get_ptr();
   input_driver_state_t *input_st   = input_state_get_ptr();
   settings_t           *settings   = config_get_ptr();
   command_t cmd;
   char slot[16], path[600];
   unsigned had = failures, before, n;

   if (!core_is_up())
   {
      CHECK(task_push_load_contentless_core_from_menu(core_path),
            "the load was not started");
      pump(200);
   }
   CHECK(core_is_up(), "no core to record a replay against");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   pump(2);

   snprintf(runloop_st->name.replay, sizeof(runloop_st->name.replay),
         "%s/harness.replay", dir);
   configuration_set_bool(settings, settings->bools.replay_auto_index, false);
   configuration_set_int(settings, settings->ints.replay_slot, 3);
   CHECK(command_event(CMD_EVENT_RECORD_REPLAY, NULL), "recording did not start");
   pump(10);
   /* a checkpoint for SEEK_REPLAY below to land on */
   command_event(CMD_EVENT_SAVE_REPLAY_CHECKPOINT, NULL);
   pump(20);
   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   pump(2);
   runloop_get_replay_path(path, sizeof(path), 3);
   CHECK(path_is_valid(path), "no replay was written to %s", path);

   memset(&cmd, 0, sizeof(cmd));
   cmd.replier    = rr_replier;
   cmd.reply_dest = rr_reply_dest;
   cmd.reply_to   = rr_reply_to_cb;
   snprintf(slot, sizeof(slot), "%d", 3);

   rr_replies = rr_in_command_replies = 0;
   rr_source  = 1;
   CHECK(rr_run(&cmd, command_play_replay_slot, slot), "PLAY_REPLAY_SLOT did not start playback");
   CHECK(rr_in_command_replies == 0,
         "PLAY_REPLAY_SLOT answered before returning: it held the frame "
         "until the movie task was through");
   CHECK(movie_playback_start_in_progress(NULL),
         "the playback start was not left to the task");
   /* Another sender's datagram arrives meanwhile. */
   rr_source = 2;
   before    = (unsigned)video_state_get_ptr()->frame_count;
   for (n = 0; n < 200 && !rr_replies; n++)
      pump(1);
   CHECK(rr_replies == 1, "%u replies, not 1", rr_replies);
   CHECK((unsigned)video_state_get_ptr()->frame_count > before,
         "no frame was drawn while the reply was owed");
   CHECK(rr_reply_to == 1, "the reply went to sender %d, not the one that asked",
         rr_reply_to);
   CHECK(strncmp(rr_reply, "PLAY_REPLAY_SLOT ", 17) == 0
         && strcmp(rr_reply, "PLAY_REPLAY_SLOT 0") != 0,
         "reply \"%s\" does not carry the replay handle", rr_reply);
   pump(5);
   CHECK(rr_replies == 1, "the reply was sent again");

   /* SEEK_REPLAY: a line-based interface is answered at once, as it
    * always was; a structured one once the seek has run. */
   {
      char want[64];
      rr_replies = rr_in_command_replies = 0;
      rr_source  = 1;
      CHECK(rr_run(&cmd, command_seek_replay, "25"), "SEEK_REPLAY was refused");
      snprintf(want, sizeof(want), "OK %lld\n",
            (long long)input_st->bsv_movie_state.seek_target_frame);
      CHECK(rr_in_command_replies == 1 && string_is_equal(rr_reply, want),
            "a line-based SEEK_REPLAY was answered \"%s\" (%u in the command)",
            rr_reply, rr_in_command_replies);
      pump(5);
      cmd.structured = true;
      CHECK(rr_ask(&cmd, command_seek_replay, "25"),
            "a structured SEEK_REPLAY was refused");
      want[strlen(want) - 1] = '\0';
      CHECK(rr_in_command_replies == 0,
            "a structured SEEK_REPLAY was answered before the seek ran");
      CHECK(rr_replies == 1 && string_is_equal(rr_reply, want),
            "a structured SEEK_REPLAY was answered \"%s\", not \"%s\"",
            rr_reply, want);
      cmd.structured = false;
   }

   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   pump(2);

   /* The interfaces torn down while the reply is owed. */
   rr_replies = rr_in_command_replies = 0;
   rr_source  = 1;
   CHECK(rr_run(&cmd, command_play_replay_slot, slot), "the second PLAY_REPLAY_SLOT did not start");
   input_driver_deinit_command(input_st);
   pump(20);
   CHECK(rr_replies == 0, "a reply went to a torn-down interface");
   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   pump(2);
   CHECK(rr_run(&cmd, command_play_replay_slot, slot), "a dropped reply left the next command refused");
   pump(20);
   CHECK(rr_replies == 1, "the command after a dropped reply was not answered");
   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   pump(2);

   remove(path);

   /* Auto-index with a limit: each recording counts on from the
    * highest slot on disk and, once it has started, deletes the
    * lowest slot past the limit - never the one it records. */
   {
      static const unsigned fixture[] = {0, 1, 2};
      char other[PATH_MAX_LENGTH];
      unsigned i;
      FILE *file;
      for (i = 0; i < 3; i++)
      {
         runloop_get_replay_path(path, sizeof(path), fixture[i]);
         if ((file = fopen(path, "wb")))
         {
            fputc(0x52, file);
            fclose(file);
         }
      }
      snprintf(other, sizeof(other), "%s/other.replay0", dir);
      if ((file = fopen(other, "wb")))
      {
         fputc(0x52, file);
         fclose(file);
      }
      configuration_set_bool(settings, settings->bools.replay_auto_index, true);
      settings->uints.replay_max_keep = 2;
      command_event_set_replay_auto_index(settings);
      CHECK(settings->ints.replay_slot == 2,
            "replay prune: auto-index found slot %d, not 2",
            settings->ints.replay_slot);
      for (i = 0; i < 2; i++)
      {
         CHECK(command_event(CMD_EVENT_RECORD_REPLAY, NULL),
               "replay prune: recording %u did not start", i);
         pump(10);
         command_event(CMD_EVENT_HALT_REPLAY, NULL);
         pump(2);
      }
      for (i = 0; i <= 4; i++)
      {
         runloop_get_replay_path(path, sizeof(path), i);
         CHECK(path_is_valid(path) == (i >= 2),
               "replay prune: slot %u %s", i,
               i >= 2 ? "was deleted" : "is past the limit and kept");
         remove(path);
      }
      CHECK(path_is_valid(other), "replay prune: another game's replay went");
      remove(other);
      settings->uints.replay_max_keep = 0;
      configuration_set_bool(settings, settings->bools.replay_auto_index, false);
   }

   runloop_st->name.replay[0] = '\0';
   if (failures == had)
      fprintf(stderr, "[pass] replay-reply lane (answered after %u frames)\n", n);
}
#endif

/* LOAD_STATE_SLOT and SAVE_STATE_SLOT answer once their task is
 * through, never from within the command: a command can arrive from
 * the core's own input poll, where serializing re-enters the core. */
static void lane_state_slot_reply(void)
{
   command_t cmd;
   char saved[PATH_MAX_LENGTH], corrupt[PATH_MAX_LENGTH];
   unsigned had = failures;

   run_harness_core();
   memset(&cmd, 0, sizeof(cmd));
   cmd.replier    = rr_replier;
   cmd.reply_dest = rr_reply_dest;
   cmd.reply_to   = rr_reply_to_cb;
   runloop_get_savestate_path(saved,   sizeof(saved),   2);
   runloop_get_savestate_path(corrupt, sizeof(corrupt), 3);
   remove(saved);

   CHECK(rr_ask(&cmd, command_save_state_slot, "2"),
         "SAVE_STATE_SLOT was refused");
   CHECK(rr_state_calls == 0 && rr_in_command_replies == 0,
         "SAVE_STATE_SLOT saved from within the command");
   CHECK(string_is_equal(rr_reply, "SAVE_STATE_SLOT 2") && path_is_valid(saved),
         "SAVE_STATE_SLOT answered \"%s\"", rr_reply);

   CHECK(rr_ask(&cmd, command_load_state_slot, "2"),
         "LOAD_STATE_SLOT was refused");
   CHECK(rr_state_calls == 0 && rr_in_command_replies == 0,
         "LOAD_STATE_SLOT loaded from within the command");
   CHECK(string_is_equal(rr_reply, "LOAD_STATE_SLOT 2"),
         "LOAD_STATE_SLOT answered \"%s\"", rr_reply);

   /* shorter than the core's state: retro_unserialize() refuses it */
   filestream_write_file(corrupt, "short", 5);
   rr_ask(&cmd, command_load_state_slot, "3");
   CHECK(strncmp(rr_reply, "LOAD_STATE_SLOT ERROR", 21) == 0,
         "a state the core refused was answered \"%s\"", rr_reply);

   remove(saved);
   remove(corrupt);
   if (failures == had)
      fprintf(stderr, "[pass] state-slot-reply lane\n");
}

#ifdef HAVE_DYNAMIC
/* ------------------------------------------------------------------ */
/* Lane: state load latency                                            */
/* ------------------------------------------------------------------ */

/* A Load State is never turned away by a task that is not a state
 * task. Screenshots, Bluetooth and Wi-Fi tasks were TASK_TYPE_BLOCKING,
 * which made the queue refuse every save and load pushed while one ran:
 * the hotkey did nothing, silently, for as long as a save's thumbnail
 * or a 4K capture took to encode, or a ten-second Bluetooth scan; and
 * one pressed while a save was still writing was dropped as well. Each
 * case fires Load State as the hotkey does and runs frames until the
 * core has unserialized the state; a load is a few frames' work. */
#define STATE_LOAD_MAX_FRAMES 30
/* The harness's frames take microseconds and the load is the task
 * thread's work: on a busy machine the bound is that many frames of
 * a display's instead. */
#define STATE_LOAD_MAX_USEC (STATE_LOAD_MAX_FRAMES * 16667)

static void core_mark_state(unsigned mark)
{
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*fn)(unsigned) = lib
      ? (void (*)(unsigned))dylib_proc(lib, "harness_core_set_state_mark")
      : NULL;
   if (fn)
      fn(mark);
}

static bool state_any_task(retro_task_t *task, void *user_data)
{
   (void)user_data;
   return !(task_get_flags(task) & RETRO_TASK_FLG_FINISHED);
}

static bool state_tasks_settle(void)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (     !content_save_state_in_progress(NULL)
            && !content_load_state_in_progress(NULL))
         return true;
      pump(1);
   }
   return false;
}

/* Saves the running core marked @mark and waits the save out; the
 * save's own callback may leave a thumbnail screenshot running. */
static bool state_save_marked(unsigned mark)
{
   core_mark_state(mark);
   if (!command_event(CMD_EVENT_SAVE_STATE, NULL))
      return false;
   return state_tasks_settle();
}

/* Fires Load State and runs frames until the core has unserialized
 * @mark; the frames taken, or 0 when it did not land in the bound. */
static unsigned state_load_frames(unsigned mark)
{
   unsigned n;
   retro_time_t start, held = 0;
   /* the core runs on with another mark until the load lands */
   core_mark_state((mark + 1) & 0xff);
   command_event(CMD_EVENT_LOAD_STATE, NULL);
   start = cpu_features_get_time_usec();
   for (n = 1; ; n++)
   {
      retro_time_t now;
      pump(1);
      if (core_export_ul("harness_core_state_loaded") == mark)
         return n < STATE_LOAD_MAX_FRAMES ? n : STATE_LOAD_MAX_FRAMES;
      now = cpu_features_get_time_usec();
      /* held behind a save still writing, the load has not begun: its
       * frames are those after the save, which has a minute */
      if (content_save_state_in_progress(NULL))
      {
         if (now - start > 60000000)
            break;
         held  = now - start;
         n     = 0;
      }
      else if (  n >= STATE_LOAD_MAX_FRAMES
            && now - start - held > STATE_LOAD_MAX_USEC)
         break;
   }
   return 0;
}

static bool state_task_done(retro_task_t *task, void *user_data)
{
   (void)user_data;
   return (task_get_flags(task) & RETRO_TASK_FLG_FINISHED) != 0;
}

/* Waits, running no frame, until the task thread is through with the
 * state task in flight: finished, its callback still to come. */
static bool state_task_wait_done(void)
{
   task_finder_data_t find;
   unsigned i;
   find.func     = state_task_done;
   find.userdata = NULL;
   for (i = 0; i < 5000; i++)
   {
      if (task_queue_find(&find))
      {
         /* and off the thread's hands */
         retro_sleep(20);
         return true;
      }
      retro_sleep(1);
   }
   return false;
}

static void lane_state_load_latency(void)
{
   settings_t *settings = config_get_ptr();
   bool compress        = settings->bools.savestate_file_compression;
   bool thumbnail       = settings->bools.savestate_thumbnail_enable;
   char path[PATH_MAX_LENGTH];
   unsigned had = failures, worst = 0, frames, round;
   static const char *const cases[] = {
      "after the save", "beside the save's thumbnail",
      "beside a screenshot", "after a video reinit",
      "straight after Save State",
      "between a save's backup load and the save" };

   run_harness_core();
   /* threaded tasks and compressed states, as most users run */
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   configuration_set_bool(settings,
         settings->bools.savestate_file_compression, true);
   runloop_get_current_savestate_path(path, sizeof(path));
   remove(path);
   pump(4);

   for (round = 0; round < 3; round++)
   {
      unsigned c;
      for (c = 0; c < 6; c++)
      {
         unsigned mark = 0x10 + round * 6 + c;
         configuration_set_bool(settings,
               settings->bools.savestate_thumbnail_enable, c == 1);
         /* the last: Load State in the same frame as Save State, the
          * save still writing - held behind it, it loads what it wrote */
         if (c >= 4)
         {
            core_mark_state(mark);
            CHECK(command_event(CMD_EVENT_SAVE_STATE, NULL),
                  "the save was not taken (%s)", cases[c]);
            /* the file is there, so the save starts by loading it for
             * the undo: that load done on its thread and the save not
             * yet pushed by its callback, no state task is running -
             * pushed then, the load read the file the save replaces */
            if (c == 5)
               CHECK(state_task_wait_done(),
                     "the save's backup load did not finish");
         }
         else
            CHECK(state_save_marked(mark), "the save did not finish (%s)",
                  cases[c]);
#ifdef HAVE_SCREENSHOTS
         if (c == 2)
         {
            /* taken on the next frame: the load is fired while it runs */
            command_event(CMD_EVENT_TAKE_SCREENSHOT, NULL);
            pump(1);
         }
#endif
         if (c == 3)
         {
            command_event(CMD_EVENT_REINIT, NULL);
            pump(1);
         }
         frames = state_load_frames(mark);
         CHECK(frames, "Load State %s did not land within %u frames",
               cases[c], STATE_LOAD_MAX_FRAMES);
         if (frames > worst)
            worst = frames;
         /* the screenshot and thumbnail out of the way of the next save */
         {
            task_finder_data_t find;
            unsigned i;
            find.func     = state_any_task;
            find.userdata = NULL;
            for (i = 0; i < 600 && task_queue_find(&find); i++)
               pump(1);
         }
         state_tasks_settle();
      }
   }

   remove(path);
   configuration_set_bool(settings,
         settings->bools.savestate_thumbnail_enable, thumbnail);
   configuration_set_bool(settings,
         settings->bools.savestate_file_compression, compress);
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(2);
   if (failures == had)
      fprintf(stderr, "[pass] state-load-latency lane (worst %u frames)\n",
            worst);
}
#endif

#if defined(HAVE_DYNAMIC) && defined(HAVE_SCREENSHOTS)
/* ------------------------------------------------------------------ */
/* Lane: screenshots held                                              */
/* ------------------------------------------------------------------ */

/* A screenshot asked for while another is encoding is held and taken
 * after it. Turned away, the Screenshot hotkey did nothing while a
 * save's thumbnail encoded, and a second screenshot straight after the
 * first was lost. */
static void lane_screenshots_held(const char *dir)
{
   settings_t *settings = config_get_ptr();
   bool thumbnail       = settings->bools.savestate_thumbnail_enable;
   char a[600], b[600], c[600], state[PATH_MAX_LENGTH], thumb[PATH_MAX_LENGTH + 8];
   unsigned had = failures, i;
   task_finder_data_t find;

   run_harness_core();
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   pump(4);
   snprintf(a, sizeof(a), "%s/held_shot_a.png", dir);
   snprintf(b, sizeof(b), "%s/held_shot_b.png", dir);
   snprintf(c, sizeof(c), "%s/held_shot_c.png", dir);
   remove(a);
   remove(b);
   remove(c);
   find.func     = state_any_task;
   find.userdata = NULL;

   /* the second while the first is still encoding */
   CHECK(take_screenshot(dir, a, false, false, true, true),
         "the first screenshot was not taken");
   CHECK(take_screenshot(dir, b, false, false, true, true),
         "a screenshot asked for while one encodes was turned away");
   for (i = 0; i < 600 && task_queue_find(&find); i++)
      pump(1);
   CHECK(path_is_valid(a) && path_is_valid(b),
         "both screenshots were not written (%d, %d)",
         path_is_valid(a), path_is_valid(b));

   /* the hotkey's screenshot behind a save's thumbnail */
   configuration_set_bool(settings,
         settings->bools.savestate_thumbnail_enable, true);
   runloop_get_current_savestate_path(state, sizeof(state));
   snprintf(thumb, sizeof(thumb), "%s.png", state);
   remove(thumb);
   CHECK(command_event(CMD_EVENT_SAVE_STATE, NULL), "the save was not taken");
   CHECK(state_tasks_settle(), "the save did not finish");
   CHECK(take_screenshot(dir, c, false, false, true, true),
         "a screenshot behind a save's thumbnail was turned away");
   for (i = 0; i < 600 && task_queue_find(&find); i++)
      pump(1);
   CHECK(path_is_valid(c), "the screenshot behind the thumbnail was not written");
   CHECK(path_is_valid(thumb), "the save's thumbnail was not written");

   remove(a);
   remove(b);
   remove(c);
   remove(thumb);
   remove(state);
   configuration_set_bool(settings,
         settings->bools.savestate_thumbnail_enable, thumbnail);
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(2);
   if (failures == had)
      fprintf(stderr, "[pass] screenshots-held lane\n");
}
#endif

#ifdef HAVE_DYNAMIC
/* ------------------------------------------------------------------ */
/* Lane: state hold full                                               */
/* ------------------------------------------------------------------ */

static bool queued_message(const char *want);

/* Saves and loads behind the one in flight are held up to a bound;
 * one past it is turned away, and says so rather than the hotkey
 * doing nothing. The held ones still run. */
static void lane_state_hold_full(void)
{
   settings_t *settings = config_get_ptr();
   bool thumbnail       = settings->bools.savestate_thumbnail_enable;
   char path[PATH_MAX_LENGTH];
   unsigned had = failures, i, taken = 0;

   run_harness_core();
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   configuration_set_bool(settings,
         settings->bools.savestate_thumbnail_enable, false);
   runloop_get_current_savestate_path(path, sizeof(path));
   remove(path);
   pump(4);
   CHECK(state_save_marked(0x40), "the first save did not finish");

   queued_message("");
   /* a save in flight, and six loads in the same frame behind it */
   CHECK(command_event(CMD_EVENT_SAVE_STATE, NULL), "the save was not taken");
   for (i = 0; i < 6; i++)
      if (command_event(CMD_EVENT_LOAD_STATE, NULL))
         taken++;
   CHECK(taken > 0 && taken < 6,
         "%u of 6 loads behind a save were taken, not some", taken);
   CHECK(queued_message(msg_hash_to_str(MSG_FAILED_TO_LOAD_STATE)),
         "a load turned away said nothing on screen");

   /* With Increment Save State Index on, the slot moves up before the
    * save is pushed; a save turned away wrote nothing there, and left
    * advanced the slot named one the next load found empty. */
   {
      bool auto_index = settings->bools.savestate_auto_index;
      int  slot       = settings->ints.state_slot;
      configuration_set_bool(settings,
            settings->bools.savestate_auto_index, true);
      CHECK(!command_event(CMD_EVENT_SAVE_STATE, NULL),
            "a save past the hold was taken");
      CHECK(settings->ints.state_slot == slot,
            "a save turned away moved the slot from %d to %d",
            slot, settings->ints.state_slot);
      configuration_set_bool(settings,
            settings->bools.savestate_auto_index, auto_index);
   }
   CHECK(state_tasks_settle(), "the held loads did not finish");

   remove(path);
   configuration_set_bool(settings,
         settings->bools.savestate_thumbnail_enable, thumbnail);
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(2);
   if (failures == had)
      fprintf(stderr, "[pass] state-hold-full lane (%u of 6 taken)\n", taken);
}
#endif

#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
/* ------------------------------------------------------------------ */
/* Lane: playlist Load State slot                                      */
/* ------------------------------------------------------------------ */

static void core_set_state_mark(unsigned mark)
{
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*fn)(unsigned) = lib
      ? (void (*)(unsigned))dylib_proc(lib, "harness_core_set_state_mark")
      : NULL;
   if (fn)
      fn(mark);
}

/* Runs frames until no content load - read ahead or staged - and no
 * state task is in flight: a load waits out a save still inside the
 * core, which under a sanitizer takes many frames. */
static bool load_in_flight(void)
{
   return runloop_is_content_switching()
      || (content_state_get_ptr()->flags & CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING)
      || state_task_in_flight();
}

/* Discovery holds the content's saves, or they load at the next pass */
static bool saves_pending(void)
{
   uint8_t hold = runloop_state_get_ptr()->save_load_hold;
   return (hold & SAVE_LOAD_HOLD_DISCOVERY) || hold == SAVE_LOAD_HOLD_PENDING;
}

/* On while saves_pending() too, 10 s at most: a state task and
 * discovery's run when their thread is scheduled, not within a count
 * of passes. */
static bool settle(void)
{
   retro_time_t end = cpu_features_get_time_usec() + 10000000;
   while (   (saves_pending() || load_in_flight())
          && cpu_features_get_time_usec() < end)
      pump(1);
   pump(2);
   return !load_in_flight() && !saves_pending();
}

/* Saves the running core to @slot, its state marked @mark: retried
 * across frames while another state task holds the queue. */
static bool save_marked_slot(unsigned slot, unsigned mark, const char *path)
{
   settings_t *settings = config_get_ptr();
   unsigned i;

   remove(path);
   core_set_state_mark(mark);
   configuration_set_int(settings, settings->ints.state_slot, (int)slot);
   for (i = 0; i < 200 && !path_is_valid(path); i++)
   {
      if (!state_task_in_flight() && !runloop_is_content_switching())
         command_event(CMD_EVENT_SAVE_STATE, NULL);
      pump(1);
   }
   for (i = 0; i < 1000 && state_task_in_flight(); i++)
      pump(1);
   return path_is_valid(path) && !state_task_in_flight();
}

/* Runs the playlist's first entry from its Load State list, OK on
 * slot @slot as the menu does, and runs the frames of the load. */
static void playlist_run_from_slot(const char *slot)
{
   struct menu_state *menu_st = menu_state_get_ptr();

   menu_st->driver_data->rpl_entry_selection_ptr = 0;
   CHECK(accept_open_screen(DISPLAYLIST_STATE_SLOT_RUN,
            MENU_ENUM_LABEL_STATE_SLOT_RUN_STR,
            MENU_ENUM_LABEL_STATE_SLOT_RUN, "Load State") > 1,
         "the entry's Load State list is empty");
   CHECK(accept_press_ok(slot), "no slot %s in the Load State list", slot);
   CHECK(runloop_is_content_switching(),
         "OK on a Load State slot did not start a staged load");
   CHECK(settle() && core_is_up(),
         "the load from the playlist did not go through");
}

/* A playlist entry run from its Load State list starts at the slot
 * picked there - over an auto state, and with no auto state - though
 * the menu has rebuilt its lists by the time the load reaches the
 * content. */
static void lane_playlist_state_slot(void)
{
   playlist_config_t cfg;
   struct playlist_entry entry;
   content_ctx_info_t info;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   bool auto_load              = settings->bools.savestate_auto_load;
   char game[600], lpl[600], slot_path[PATH_MAX_LENGTH];
   char spare_path[PATH_MAX_LENGTH], auto_path[PATH_MAX_LENGTH + 8];
   FILE *f;
   unsigned had = failures;

   snprintf(game, sizeof(game), "%s/slots.bin", harness_dir);
   if ((f = fopen(game, "wb")))
   {
      fputs("harness content", f);
      fclose(f);
   }
   memset(&info, 0, sizeof(info));
   CHECK(settle(), "a load or state task from before is still in flight");
   open_menu();

   /* Slot 4 holds one state, the auto state another. */
   CHECK(task_push_load_content_with_new_core_from_menu(core_path, game,
            &info, CORE_TYPE_PLAIN, NULL, NULL),
         "the content load was not started");
   CHECK(settle() && core_is_up()
         && strstr(path_get(RARCH_PATH_BASENAME), "slots"),
         "the content load did not go through");

   runloop_get_savestate_path(slot_path,  sizeof(slot_path),  4);
   runloop_get_savestate_path(spare_path, sizeof(spare_path), 7);
   snprintf(auto_path, sizeof(auto_path), "%s.auto",
         runloop_st->name.savestate);

   CHECK(save_marked_slot(4, 0x11, slot_path),
         "slot 4 was not written to %s", slot_path);
   CHECK(save_marked_slot(7, 0x22, spare_path),
         "slot 7 was not written to %s", spare_path);
   remove(auto_path);
   CHECK(rename(spare_path, auto_path) == 0, "no auto state at %s", auto_path);
   configuration_set_int(settings, settings->ints.state_slot, 0);
   configuration_set_bool(settings, settings->bools.savestate_auto_load, true);

   /* The playlist holds the content, with no slot of its own. */
   memset(&cfg, 0, sizeof(cfg));
   snprintf(lpl, sizeof(lpl), "%s/playlists/slots.lpl", harness_dir);
   playlist_config_set_path(&cfg, lpl);
   cfg.capacity = 16;
   CHECK(playlist_init_cached(&cfg), "the playlist was not cached");
   memset(&entry, 0, sizeof(entry));
   entry.path      = game;
   entry.label     = (char*)"slots";
   entry.core_path = core_path;
   entry.core_name = (char*)"content_load_harness";
   CHECK(playlist_get_cached()
         && playlist_push(playlist_get_cached(), &entry),
         "the entry was not added to the playlist");

   /* Leave the content, so the entry's run is a new load. */
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the contentless load was not started");
   CHECK(settle() && core_is_up(), "the contentless load did not go through");

   playlist_run_from_slot("4");
   CHECK(core_export("harness_core_state_loaded") == 0x11,
         "with an auto state, the load started from %s, not slot 4",
         core_export("harness_core_state_loaded") == 0x22
         ? "the auto state" : "no state");
   CHECK(settings->ints.state_slot == 4,
         "the active slot is %d after starting from slot 4",
         settings->ints.state_slot);

   /* Auto, picked by name, loads the auto state with Auto Load State
    * off. */
   configuration_set_bool(settings, settings->bools.savestate_auto_load, false);
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the contentless load before Auto was not started");
   CHECK(settle() && core_is_up(),
         "the contentless load before Auto did not go through");
   playlist_run_from_slot("Auto");
   CHECK(core_export("harness_core_state_loaded") == 0x22,
         "Auto picked with Auto Load State off started from %s",
         core_export("harness_core_state_loaded") == 0x11
         ? "slot 4" : "no state");
   configuration_set_bool(settings, settings->bools.savestate_auto_load, true);

   /* Again with no auto state to fall back on. */
   remove(auto_path);
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the second contentless load was not started");
   CHECK(settle() && core_is_up(),
         "the second contentless load did not go through");
   playlist_run_from_slot("4");
   CHECK(core_export("harness_core_state_loaded") == 0x11,
         "without an auto state, the load started from %s, not slot 4",
         core_export("harness_core_state_loaded") ? "a state" : "no state");
   CHECK(!menu_state_get_ptr()->driver_data->state_slot_run_pending,
         "the Load State pick outlived the load it was made for");

   configuration_set_bool(settings, settings->bools.savestate_auto_load,
         auto_load);
   playlist_free_cached();
   remove(lpl);
   remove(slot_path);
   remove(auto_path);
   {
      char png[PATH_MAX_LENGTH + 8];
      snprintf(png, sizeof(png), "%s.png", slot_path);
      remove(png);
      snprintf(png, sizeof(png), "%s.png", spare_path);
      remove(png);
   }
   remove(game);
   if (failures == had)
      fprintf(stderr, "[pass] playlist-state-slot lane\n");
}
#endif

#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
/* ------------------------------------------------------------------ */
/* Lane: core title held through a load                                */
/* ------------------------------------------------------------------ */

/* The menu's core title, read every frame of a playlist Run, shows
 * the title from before the load or the one after it - nothing in
 * between - and changes at most once. */
static void lane_core_title_held(void)
{
   content_ctx_info_t info;
   char game[600];
   char first[256], last[256], cur[256];
   char other[256] = "";
   unsigned n, changes = 0;
   FILE *f;
   unsigned had = failures;

   snprintf(game, sizeof(game), "%s/title.bin", harness_dir);
   if ((f = fopen(game, "wb")))
   {
      fputs("harness content", f);
      fclose(f);
   }
   memset(&info, 0, sizeof(info));
   CHECK(settle(), "a load or state task from before is still in flight");
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the contentless load was not started");
   CHECK(settle() && core_is_up(), "the contentless load did not go through");

   menu_entries_get_core_title(first, sizeof(first));
   strlcpy(last, first, sizeof(last));
   CHECK(task_push_load_content_from_playlist_from_menu(core_path, game,
            "title", &info, NULL, NULL),
         "the playlist Run was not started");
   for (n = 0; n < 5000; n++)
   {
      bool going = load_in_flight();
      menu_entries_get_core_title(cur, sizeof(cur));
      if (!string_is_equal(cur, last))
      {
         changes++;
         strlcpy(last, cur, sizeof(last));
         if (!string_is_equal(cur, first) && !*other)
            strlcpy(other, cur, sizeof(other));
      }
      if (!going)
         break;
      pump(1);
   }
   CHECK(!load_in_flight() && core_is_up()
         && strstr(path_get(RARCH_PATH_BASENAME), "title"),
         "the playlist Run did not go through");
   /* The one change allowed is to the title the load ends on */
   CHECK(changes <= 1 && (!*other || string_is_equal(other, last)),
         "the core title changed %u time(s) during the load"
         " (\"%s\" -> \"%s\" -> \"%s\")",
         changes, first, other, last);

   remove(game);
   if (failures == had)
      fprintf(stderr, "[pass] core-title-held lane\n");
}
#endif

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
static void session_close_command_reply(command_t *cmd, const char *arg,
      const char *content, bool close)
{
   struct session_load_result result = {0};
   const char *roms[2];
   const char *name = close ? "CLOSE_CONTENT" : "UNLOAD_CORE";
   unsigned i;

   roms[0] = content;
   roms[1] = content;
   CHECK(rr_ask(cmd, command_load_content, arg) && core_is_up()
         && runloop_state_get_ptr()->current_core_type == CORE_TYPE_PLAIN,
         "%s: single-game control did not start (%s)", name, rr_reply);
   CHECK(task_push_load_session_with_core(core_path, roms, 2, NULL,
             session_load_reply, &result),
         "%s: could not queue a staged session", name);
   for (i = 0; i < LOAD_FRAMES && !runloop_is_content_switching() && !result.calls; i++)
   {
      task_queue_check();
      if (task_queue_is_threaded())
         retro_sleep(1);
   }
   CHECK(runloop_is_content_switching() && runloop_is_inited()
         && !core_session_pending() && !result.calls,
         "%s: did not reach the stage between validation and teardown", name);

   rr_replied_on_dummy = false;
   CHECK(rr_ask(cmd, close ? command_close_content : command_unload_core, ""),
         "%s: command was refused", name);
   pump(RR_REPLY_GRACE_FRAMES);
   CHECK(rr_replies == 1 && !rr_in_command_replies && rr_replied_on_dummy
         && string_is_equal(rr_reply, name),
         "%s: got %u replies, last \"%s\" (dummy ready at reply=%d)",
         name, rr_replies, rr_reply, (int)rr_replied_on_dummy);
   CHECK(result.calls == 1 && result.error && !result.up
         && !core_session_pending() && !task_content_load_pending()
         && !content_state_get_ptr()->load_notify.cb
         && !content_state_get_ptr()->unload_notify.cb
         && runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY
         && core_is_up() && runloop_is_inited(),
         "%s: launch or unload did not retire once on the dummy core", name);
}

#ifdef HAVE_COMMAND
static void session_close_during_validation(command_t *cmd, const char *arg,
      const char *content, const char *name)
{
   struct session_load_result result = {0};
   const char *roms[2];
   unsigned i;
   roms[0] = content;
   roms[1] = content;
   CHECK(rr_ask(cmd, command_load_content, arg) && runloop_content_loaded(),
         "%s poll: could not start the live game", name);
   CHECK(task_push_load_session_with_core(core_path, roms, 2, NULL,
             session_load_reply, &result),
         "%s poll: validation was not queued", name);
   rr_replies = 0;
   rr_replied_on_dummy = rr_dispatched_during_validation = false;
   rr_pending_request = name;
   input_driver_poll();
   CHECK(rr_dispatched_during_validation && !rr_replies && !result.calls,
         "%s poll: request did not defer from the live command poll", name);
   rr_pending_request = NULL;
   for (i = 0; i < 600 && (task_content_load_pending() || !rr_replies || !result.calls); i++)
      pump(1);
   pump(RR_REPLY_GRACE_FRAMES);
   CHECK(rr_replies == 1 && rr_replied_on_dummy && string_is_equal(rr_reply, name)
         && result.calls == 1 && result.error && !result.up
         && !task_content_load_pending() && !core_session_pending()
         && !content_state_get_ptr()->unload_notify.cb,
         "%s poll: validation or unload completed incorrectly (reply=%s, count=%u, launch=%u)",
         name, rr_reply, rr_replies, result.calls);
}
#endif
#endif

/* LOAD_CONTENT and CLOSE_CONTENT, asked by a structured interface,
 * answer once the load is through. The command interfaces outlive the
 * load, and are not polled while it runs: what reaches them waits. */
static void lane_content_reply(const char *dir)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   command_t cmd, **slot = &input_st->command[MAX_CMD_DRIVERS - 1];
   char content[600], arg[1200];
   unsigned gen, had = failures;

   run_harness_core();
   /* made as the settings ask: a lane before tore them down by hand */
   input_driver_refresh_command(input_st, config_get_ptr());
   CHECK(!*slot, "no free command interface slot");
   if (*slot)
      return;
   memset(&cmd, 0, sizeof(cmd));
   cmd.poll       = rr_poll;
   cmd.replier    = rr_replier;
   cmd.reply_dest = rr_reply_dest;
   cmd.reply_to   = rr_reply_to_cb;
   cmd.structured = true;
   *slot          = &cmd;
   gen            = input_driver_command_generation();
   snprintf(content, sizeof(content), "%s/harness.bin", dir);
   filestream_write_file(content, "harness", 7);
   snprintf(arg, sizeof(arg), "%s|%s", core_path, content);

   rr_polled_switching = 0;
   CHECK(rr_ask(&cmd, command_load_content, arg), "LOAD_CONTENT was refused");
   CHECK(rr_in_command_replies == 0,
         "LOAD_CONTENT answered before the load was through");
   CHECK(rr_polled_switching == 0,
         "the command interfaces were polled %u times during the load",
         rr_polled_switching);
   CHECK(strncmp(rr_reply, "LOAD_CONTENT ", 13) == 0
         && !strstr(rr_reply, " ERROR"),
         "LOAD_CONTENT answered \"%s\"", rr_reply);
   CHECK(input_driver_command_generation() == gen && *slot == &cmd,
         "the command interfaces were remade by the load");

   /* the dummy core in the failed core's place is no success */
   snprintf(arg, sizeof(arg), "%.500s.missing|%s", core_path, content);
   rr_ask(&cmd, command_load_content, arg);
   CHECK(strncmp(rr_reply, "LOAD_CONTENT ERROR", 18) == 0,
         "a core that failed to load was answered \"%s\"", rr_reply);

   /* a line-based interface has never been told, and is not */
   cmd.structured = false;
   snprintf(arg, sizeof(arg), "%s|%s", core_path, content);
   rr_ask_unanswered(&cmd, command_load_content, arg);
   CHECK(rr_replies == 0, "a line-based interface was answered \"%s\"",
         rr_reply);
   cmd.structured = true;

   rr_ask(&cmd, command_close_content, "");
   CHECK(string_is_equal(rr_reply, "CLOSE_CONTENT"),
         "CLOSE_CONTENT answered \"%s\"", rr_reply);

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
   snprintf(arg, sizeof(arg), "%s|%s", core_path, content);
   session_close_command_reply(&cmd, arg, content, true);
   session_close_command_reply(&cmd, arg, content, false);
#ifdef HAVE_COMMAND
   session_close_during_validation(&cmd, arg, content, "CLOSE_CONTENT");
   session_close_during_validation(&cmd, arg, content, "UNLOAD_CORE");
#endif
#endif

   *slot = NULL;
   remove(content);
   run_harness_core();
   if (failures == had)
      fprintf(stderr, "[pass] content-reply lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: screenshot steps                                              */
/* ------------------------------------------------------------------ */

/* tasks/task_nbio_slice.o's clock (build.sh): while held it moves only
 * as the hog spends its window, so no check opens a fresh one, however
 * late it comes */
static retro_time_t ss_clock;
static bool ss_clock_held;
retro_time_t harness_slice_usec(void)
{
   return ss_clock_held ? ss_clock : cpu_features_get_time_usec();
}

#if defined(HAVE_SCREENSHOTS) && defined(HAVE_RPNG)
/* A task ahead of the screenshot that spends the shared per-frame I/O
 * window on every check, so the screenshot's handler gets only the
 * window's floor: one row a check, on any machine.  The window resets
 * by the clock; waiting out a whole period first makes this open the
 * one that starts it, so the screenshot opens well inside the same
 * window, not across a reset that would hand it a fresh one. */
/* tasks/task_nbio_slice.c's window period */
#define SS_SLICE_PERIOD_USEC 16666
static bool ss_hog_stop;
static retro_time_t ss_hog_open;
static void ss_hog_handler(retro_task_t *task)
{
   nbio_budget_t b;
   if (ss_hog_stop)
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }
   /* by the clock: a signal can cut a sleep short */
   while (     !ss_clock_held
         && cpu_features_get_time_usec() - ss_hog_open < 17000)
      retro_sleep(1);
   task_nbio_slice_open(&b);
   ss_hog_open = b.start;
   if (ss_clock_held)
      ss_clock += b.allowance;
   while (task_nbio_slice_within_budget(&b, 0, 0)) { }
   task_nbio_slice_close(&b);
}

/* A check the harness was descheduled through for a whole period may
 * have handed the screenshot a fresh window; such a run proves nothing
 * either way and is taken again. */
static bool ss_check_late(void)
{
   task_queue_check();
   return cpu_features_get_time_usec() - ss_hog_open
      >= SS_SLICE_PERIOD_USEC;
}

/* The only other task these lanes run is the hog */
static bool ss_is_screenshot(retro_task_t *task, void *user_data)
{
   if (     task->handler == ss_hog_handler
         || (task_get_flags(task) & RETRO_TASK_FLG_FINISHED))
      return false;
   if (user_data)
      *(retro_task_t**)user_data = task;
   return true;
}

static bool ss_in_flight(void)
{
   task_finder_data_t find;
   find.func     = ss_is_screenshot;
   find.userdata = NULL;
   return task_queue_find(&find);
}

static bool ss_png_complete(const char *path)
{
   static const uint8_t magic[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
   uint8_t head[8], tail[8];
   bool ok = false;
   FILE *f = fopen(path, "rb");
   if (!f)
      return false;
   if (     fread(head, 1, 8, f) == 8
         && fseek(f, -8, SEEK_END) == 0
         && fread(tail, 1, 8, f) == 8)
      ok = !memcmp(head, magic, 8) && !memcmp(tail, "IEND", 4);
   fclose(f);
   return ok;
}

/* The task screenshot's outcome: 1 written, 0 failed */
static int ss_task_written = -1;
static void ss_task_done(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   (void)task; (void)task_data; (void)user_data;
   ss_task_written = error ? 0 : 1;
}

/* With Threaded Tasks off a screenshot is encoded a slice at a time
 * from the frame loop, not in one handler call that holds the frame
 * for the whole deflate; the file it leaves is whole.  Cancelled part
 * way, it leaves no file. */
static void lane_screenshot_steps(const char *dir)
{
   settings_t *settings = config_get_ptr();
   retro_task_t *hog;
   char path[600], file[640];
   unsigned had = failures, checks = 0, rows = 240, late = 0, attempt;

   if (!core_is_up())
   {
      CHECK(task_push_load_contentless_core_from_menu(core_path),
            "the load was not started");
      pump(200);
   }
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(3);

   ss_hog_stop = false;
   hog = task_init();
   hog->handler = ss_hog_handler;
   hog->flags  |= RETRO_TASK_FLG_MUTE;
   task_queue_push(hog);

   /* With fullpath the name is the file, as given */
   snprintf(path, sizeof(path), "%s/harness_shot.png", dir);
   snprintf(file, sizeof(file), "%s", path);
   for (attempt = 0; attempt < 3; attempt++)
   {
      remove(file);
      CHECK(take_screenshot(dir, path, false, false, true, true),
            "the screenshot was not started");
      for (checks = 0, late = 0; ss_in_flight() && checks < 4 * rows; checks++)
         late += ss_check_late();
      CHECK(!ss_in_flight(), "the screenshot did not finish in %u checks", checks);
      CHECK(ss_png_complete(file), "the screenshot file is not a whole PNG");
      if (!late)
         break;
   }
   CHECK(!late, "a period-long stall in each of %u attempts", attempt);
   CHECK(late || checks >= rows,
         "the screenshot finished in %u checks for %u rows: encoded in one go",
         checks, rows);
   remove(file);

   /* Cancelled part way through */
   for (attempt = 0; attempt < 3; attempt++)
   {
      unsigned n;
      CHECK(take_screenshot(dir, path, false, false, true, true),
            "the second screenshot was not started");
      for (n = 0, late = 0; n < 20; n++)
         late += ss_check_late();
      if (ss_in_flight() || !late)
         break;
      remove(file);
   }
   CHECK(ss_in_flight(), "the second screenshot was already done");
   {
      retro_task_t *shot = NULL;
      task_finder_data_t find;
      find.func     = ss_is_screenshot;
      find.userdata = &shot;
      if (task_queue_find(&find) && shot)
         task_queue_cancel_task(shot);
   }
   {
      unsigned n;
      for (n = 0; n < 20 && ss_in_flight(); n++)
         task_queue_check();
   }
   CHECK(!ss_in_flight(), "the cancelled screenshot did not retire");
   CHECK(!path_is_valid(file), "a cancelled screenshot left a partial file");

   /* One taken without a task while a task writes the same file: each
    * through its own temporary, the file whole, neither failed */
   for (attempt = 0; attempt < 3; attempt++)
   {
      unsigned n;
      ss_task_written = -1;
      CHECK(take_screenshot_notify(dir, path, false, false, true, true,
               false, ss_task_done, NULL),
            "the task screenshot was not started");
      for (n = 0, late = 0; n < 20; n++)
         late += ss_check_late();
      if (ss_in_flight() || !late)
         break;
      remove(file);
   }
   CHECK(ss_in_flight(), "the task screenshot was already done");
   CHECK(take_screenshot(dir, path, false, false, true, false),
         "the screenshot without a task failed beside the task's");
   {
      unsigned n;
      for (n = 0; n < 4 * rows && ss_in_flight(); n++)
         task_queue_check();
   }
   CHECK(!ss_in_flight(), "the task screenshot did not finish");
   CHECK(ss_task_written == 1,
         "the task screenshot failed beside one without a task (%d)",
         ss_task_written);
   CHECK(ss_png_complete(file), "two writers left no whole PNG");
   {
      char tmp[700];
      snprintf(tmp, sizeof(tmp), "%s.tmp", file);
      CHECK(!path_is_valid(tmp), "the task's temporary was left");
      snprintf(tmp, sizeof(tmp), "%s.direct.tmp", file);
      CHECK(!path_is_valid(tmp), "the direct temporary was left");
   }
   remove(file);

   ss_hog_stop = true;
   pump(3);

   if (failures == had)
      fprintf(stderr, "[pass] screenshot-steps lane (%u checks for %u rows)\n",
            checks, rows);
}

/* The longest file name @dir takes: 0 if none fits in the probe */
static size_t ss_longest_name(const char *dir)
{
   char   path[1400];
   size_t lo = 0, hi = 1023;
   int    d  = snprintf(path, sizeof(path), "%s/", dir);
   if (d < 0 || (size_t)d + hi >= sizeof(path))
      return 0;
   memset(path + d, 'n', hi);
   /* @lo opens, @hi does not */
   while (hi - lo > 1)
   {
      size_t mid = (lo + hi) / 2;
      FILE  *f;
      path[d + mid] = '\0';
      if ((f = fopen(path, "wb")))
      {
         fclose(f);
         remove(path);
         lo = mid;
      }
      else
         hi = mid;
      path[d + mid] = 'n';
   }
   return lo;
}

/* A name too long for the screenshot's own temporary takes
 * "<file>.tmp", then the file itself */
static void lane_screenshot_long_names(const char *dir)
{
   /* the name's length from the longest, and whether a task writes it */
   static const struct { int over; bool task; } cases[] = {
      { -4, false }, { 0, false }, { 0, true }
   };
   char     path[1400];
   size_t   n   = ss_longest_name(dir);
   unsigned had = failures, i, k;
   int      d   = snprintf(path, sizeof(path), "%s/", dir);

   CHECK(n > 16 && d > 0 && (size_t)d + n + 1 < sizeof(path),
         "no name length limit found (%u)", (unsigned)n);
   if (failures != had)
      return;
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      struct stat was, now;
      size_t len = n + cases[i].over;
      FILE  *f;
      memset(path + d, 'S', len - 4);
      strcpy(path + d + len - 4, ".png");
      if ((f = fopen(path, "wb")))
         fclose(f);
      CHECK(stat(path, &was) == 0, "the old file was not made");
      CHECK(take_screenshot(dir, path, false, false, true, cases[i].task),
            "a screenshot %u bytes long was not written (%s)",
            (unsigned)len, cases[i].task ? "task" : "direct");
      for (k = 0; k < 2000 && ss_in_flight(); k++)
         task_queue_check();
      CHECK(ss_png_complete(path),
            "a screenshot %u bytes long is not a whole PNG (%s)",
            (unsigned)len, cases[i].task ? "task" : "direct");
      /* through "<file>.tmp" where that fits: the file replaced whole */
      CHECK(     cases[i].over == 0
            || (stat(path, &now) == 0 && now.st_ino != was.st_ino),
            "a screenshot %u bytes long was written in place", (unsigned)len);
      remove(path);
   }

   /* written in place and cancelled part way: no partial file is left */
   {
      retro_task_t *hog, *shot = NULL;
      task_finder_data_t find;

      configuration_set_bool(config_get_ptr(),
            config_get_ptr()->bools.threaded_data_runloop_enable, false);
      task_queue_unset_threaded();
      /* a period on: the hog's first check starts the window */
      ss_clock      = cpu_features_get_time_usec() + SS_SLICE_PERIOD_USEC;
      ss_clock_held = true;
      ss_hog_stop   = false;
      hog           = task_init();
      hog->handler  = ss_hog_handler;
      hog->flags   |= RETRO_TASK_FLG_MUTE;
      task_queue_push(hog);
      memset(path + d, 'S', n - 4);
      strcpy(path + d + n - 4, ".png");
      remove(path);
      CHECK(take_screenshot(dir, path, false, false, true, true),
            "the in-place screenshot was not started");
      for (k = 0; k < 20; k++)
         task_queue_check();
      CHECK(ss_in_flight() && path_is_valid(path),
            "the in-place screenshot was not being written");
      find.func     = ss_is_screenshot;
      find.userdata = &shot;
      if (task_queue_find(&find) && shot)
         task_queue_cancel_task(shot);
      for (k = 0; k < 20 && ss_in_flight(); k++)
         task_queue_check();
      CHECK(!ss_in_flight(), "the cancelled in-place screenshot did not retire");
      CHECK(!path_is_valid(path),
            "a cancelled screenshot written in place left a partial file");
      remove(path);
      ss_hog_stop = true;
      pump(3);
      ss_clock_held = false;
   }
   if (failures == had)
      fprintf(stderr, "[pass] screenshot-long-names lane (longest %u)\n",
            (unsigned)n);
}

#ifdef HAVE_DYNAMIC
/* The thumbnail tasks: other tasks run beside them after a save */
static retro_task_handler_t ss_thumb_handler;
static bool ss_is_thumbnail(retro_task_t *task, void *user_data)
{
   if (     task->handler != ss_thumb_handler
         || (task_get_flags(task) & RETRO_TASK_FLG_FINISHED))
      return false;
   *(retro_task_t**)user_data = task;
   return true;
}

/* The unthreaded queue runs no handler before its 'when': a held
 * thumbnail stays where it is, however late the checks come */
static void ss_thumbnail_hold(retro_task_t *task, bool hold)
{
   ss_encode_gate = hold;
   task->when     = hold ? cpu_features_get_time_usec() + 600000000 : 0;
}

/* Saves @mark with the encoder gated, then holds the thumbnail the
 * save starts once it has begun encoding into @tmp */
static retro_task_t *ss_save_thumbnail_held(unsigned mark,
      retro_task_finder_t func, const char *tmp, const char *pass)
{
   retro_task_t *shot = NULL;
   task_finder_data_t find;
   unsigned n;

   find.func      = func;
   find.userdata  = &shot;
   remove(tmp);
   ss_encode_gate = true;
   CHECK(state_save_marked(mark),
         "the first save was not written (%s)", pass);
   CHECK(task_queue_find(&find) && shot,
         "the first thumbnail was not started (%s)", pass);
   if (!shot)
   {
      ss_encode_gate = false;
      return NULL;
   }
   ss_thumb_handler = shot->handler;
   /* the hog may take the first check */
   for (n = 0; n < 8 && !path_is_valid(tmp); n++)
      task_queue_check();
   ss_thumbnail_hold(shot, true);
   return shot;
}

/* A state's thumbnail that is not written leaves the slot none: not
 * the picture of the save before, written while this one waited */
static void lane_thumbnail_not_written(void)
{
   settings_t *settings = config_get_ptr();
   bool thumbnail       = settings->bools.savestate_thumbnail_enable;
   char state[PATH_MAX_LENGTH], thumb[PATH_MAX_LENGTH + 8],
        tmp[PATH_MAX_LENGTH + 16];
   retro_task_t *hog, *held, *shot = NULL;
   task_finder_data_t find;
   uint32_t first = 0;
   unsigned had   = failures, n;

   run_harness_core();
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(3);
   configuration_set_bool(settings,
         settings->bools.savestate_thumbnail_enable, true);
   runloop_get_current_savestate_path(state, sizeof(state));
   snprintf(thumb, sizeof(thumb), "%s.png", state);
   snprintf(tmp, sizeof(tmp), "%s.tmp", thumb);
   remove(thumb);

   ss_hog_stop  = false;
   hog          = task_init();
   hog->handler = ss_hog_handler;
   hog->flags  |= RETRO_TASK_FLG_MUTE;
   task_queue_push(hog);
   find.userdata = &shot;

   /* the second save while the first's thumbnail encodes: the save
    * leaves only that one beside the hog */
   held = ss_save_thumbnail_held(0x51, ss_is_screenshot, tmp,
         "the second save");
   CHECK(held && path_is_valid(tmp) && !path_is_valid(thumb),
         "the first thumbnail was not held encoding");
   if (held)
      first = held->ident;
   find.func = ss_is_thumbnail;
   core_mark_state(0x52);
   CHECK(command_event(CMD_EVENT_SAVE_STATE, NULL),
         "the second save was not taken");
   for (n = 0; n < 5000 && content_save_state_in_progress(NULL); n++)
      task_queue_check();
   CHECK(!content_save_state_in_progress(NULL),
         "the second save was not written");
   shot = NULL;
   CHECK(task_queue_find(&find) && shot && shot->ident == first,
         "the first thumbnail was done before the second save");
   if (held)
      ss_thumbnail_hold(held, false);
   /* the first lands, then the second, held behind it, starts */
   for (n = 0; n < 2000; n++)
   {
      shot = NULL;
      if (task_queue_find(&find) && shot && shot->ident != first)
         break;
      task_queue_check();
   }
   CHECK(path_is_valid(thumb), "the first thumbnail was not written");
   CHECK(shot && shot->ident != first, "the second thumbnail did not start");
   /* and fails */
   if (shot && shot->ident != first)
      task_queue_cancel_task(shot);
   for (n = 0; n < 20 && task_queue_find(&find); n++)
      task_queue_check();
   shot = NULL;
   CHECK(!task_queue_find(&find), "the cancelled thumbnail did not retire");
   CHECK(!path_is_valid(thumb),
         "the first save's picture was left beside the second");

   ss_hog_stop = true;
   pump(3);
   remove(thumb);
   remove(state);
   configuration_set_bool(settings,
         settings->bools.savestate_thumbnail_enable, thumbnail);
   if (failures == had)
      fprintf(stderr, "[pass] thumbnail-not-written lane\n");
}

/* Until its callback has run */
static bool ss_thumbnail_live(retro_task_t *task, void *user_data)
{
   if (task->handler != ss_thumb_handler)
      return false;
   if (user_data)
      *(retro_task_t**)user_data = task;
   return true;
}

/* A hardware core's window twice its size, read back as GL and Vulkan
 * do: a state's thumbnail is then scaled down to the core's size */
#define SS_VP_DIMS VIDEO_SCALE_PACK(640, 480)
static video_driver_t ss_vp_video;
static unsigned ss_vp_reads;

static void ss_vp_info(void *data, struct video_viewport *vp)
{
   vp->dims      = SS_VP_DIMS;
   vp->full_dims = SS_VP_DIMS;
}

static bool ss_vp_read(void *data, uint8_t *buffer, bool is_idle)
{
   memset(buffer, 0x40, VIDEO_SCALE_AREA(SS_VP_DIMS) * 3);
   ss_vp_reads++;
   return true;
}

static bool ss_tasks_live(void *data)
{
   return task_queue_find((task_finder_data_t*)data);
}

/* Undo Save State and the RAM state put a state of another moment in
 * the slot: a thumbnail encoding or held for it does not land after */
static void lane_thumbnail_dropped(void)
{
   static const char *what[] = { "Undo Save State", "the RAM state" };
   settings_t *settings = config_get_ptr();
   bool thumbnail       = settings->bools.savestate_thumbnail_enable;
   video_driver_state_t *video_st = video_state_get_ptr();
   video_driver_t *vp_from;
   unsigned out_dims;
   int hw_type;
   char state[PATH_MAX_LENGTH], thumb[PATH_MAX_LENGTH + 8],
        tmp[PATH_MAX_LENGTH + 16], other[PATH_MAX_LENGTH + 16];
   retro_task_t *hog, *shot = NULL;
   task_finder_data_t find, live;
   unsigned had = failures, i, n;

   run_harness_core();
   vp_from                    = video_st->current_video;
   ss_vp_video                = *vp_from;
   ss_vp_video.viewport_info  = ss_vp_info;
   ss_vp_video.read_viewport  = ss_vp_read;
   video_st->current_video    = &ss_vp_video;
   out_dims                   = video_driver_get_output_dims();
   video_driver_set_output_dims(SS_VP_DIMS);
   hw_type = retro_atomic_load_acquire_int(&video_st->hw_context_type);
   retro_atomic_store_release_int(&video_st->hw_context_type,
         RETRO_HW_CONTEXT_OPENGL);
   ss_vp_reads                = 0;
   configuration_set_bool(settings,
         settings->bools.savestate_thumbnail_enable, true);
   runloop_get_current_savestate_path(state, sizeof(state));
   snprintf(thumb, sizeof(thumb), "%s.png", state);
   snprintf(tmp, sizeof(tmp), "%s.tmp", thumb);
   snprintf(other, sizeof(other), "%s.other.png", state);
   remove(thumb);
   find.userdata = &shot;
   live.func     = ss_thumbnail_live;
   live.userdata = &shot;

   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(3);
   ss_hog_stop  = false;
   hog          = task_init();
   hog->handler = ss_hog_handler;
   hog->flags  |= RETRO_TASK_FLG_MUTE;
   task_queue_push(hog);

   for (i = 0; i < 2; i++)
   {
      uint32_t first;
      retro_task_t *held;
      /* one thumbnail held encoding, the next save's held behind it */
      held = ss_save_thumbnail_held(0x61 + i,
            i ? ss_is_thumbnail : ss_is_screenshot, tmp, what[i]);
      CHECK(held && path_is_valid(tmp) && !path_is_valid(thumb),
            "the first thumbnail was not held encoding (%s)", what[i]);
      if (!held)
         break;
      first     = held->ident;
      find.func = ss_is_thumbnail;
      core_mark_state(0x71 + i);
      CHECK(command_event(CMD_EVENT_SAVE_STATE, NULL),
            "the second save was not taken");
      /* the undo's copy of the slot is read first */
      for (n = 0; n < 5000 && (content_undo_save_buf_in_use()
               || content_save_state_in_progress(NULL)); n++)
         task_queue_check();
      CHECK(!content_save_state_in_progress(NULL),
            "the second save was not written (%s)", what[i]);
      shot = NULL;
      CHECK(     task_queue_find(&find) && shot && shot->ident == first
            && !path_is_valid(thumb),
            "the first thumbnail was done before %s", what[i]);
      if (i)
         CHECK(content_save_state_to_ram()
               && content_ram_state_to_file(state, false),
               "%s was not written", what[i]);
      else
      {
         CHECK(command_event(CMD_EVENT_UNDO_SAVE_STATE, NULL),
               "Undo Save State was not taken");
         for (n = 0; n < 5000 && content_save_state_in_progress(NULL); n++)
            task_queue_check();
         CHECK(!content_save_state_in_progress(NULL),
               "Undo Save State was not written");
      }
      ss_thumbnail_hold(held, false);
      /* it retires, and the held one is pushed */
      for (n = 0; n < 2000; n++)
      {
         shot = NULL;
         if (!task_queue_find(&live) || (shot && shot->ident != first))
            break;
         task_queue_check();
      }
      CHECK(shot && shot->ident != first,
            "the second thumbnail was not held (%s)", what[i]);
      CHECK(!path_is_valid(thumb),
            "the thumbnail encoding landed after %s", what[i]);
      for (n = 0; n < 2000 && task_queue_find(&live); n++)
         task_queue_check();
      CHECK(!task_queue_find(&live), "the thumbnails did not retire (%s)",
            what[i]);
      CHECK(!path_is_valid(thumb),
            "the held thumbnail landed after %s", what[i]);
      CHECK(!path_is_valid(tmp),
            "a thumbnail's temporary was left (%s)", what[i]);
      remove(thumb);
   }
   CHECK(ss_vp_reads, "the thumbnails were not read back from the viewport");
   retro_atomic_store_release_int(&video_st->hw_context_type, hw_type);
   video_driver_set_output_dims(out_dims);
   if (video_st->current_video == &ss_vp_video)
      video_st->current_video = vp_from;
   ss_hog_stop = true;
   pump(3);

   /* threaded: one of the slot's picture held behind another shot, or
    * started or written by the time the RAM state is */
   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   pump(4);
   remove(other);
   CHECK(content_save_state_to_ram(), "the threaded RAM state was not kept");
   CHECK(take_screenshot("", other, true, false, true, true),
         "the other shot was not taken");
   CHECK(take_screenshot("", thumb, true, false, true, true),
         "the slot's shot was not taken");
   CHECK(content_ram_state_to_file(state, false),
         "the threaded RAM state was not written");
   task_queue_wait_timeout(ss_tasks_live, &live, 10000000);
   CHECK(!task_queue_find(&live), "the threaded shots did not retire");
   CHECK(path_is_valid(other), "the other shot was not written");
   CHECK(!path_is_valid(thumb),
         "the slot's shot landed after the RAM state (threaded)");
   CHECK(!path_is_valid(tmp), "the slot's shot left its temporary");
   remove(other);

   configuration_set_bool(settings,
         settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(2);
   remove(thumb);
   remove(state);
   configuration_set_bool(settings,
         settings->bools.savestate_thumbnail_enable, thumbnail);
   if (failures == had)
      fprintf(stderr, "[pass] thumbnail-dropped lane\n");
}
#endif

#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
/* A screenshot lands on the image history, the Images tab's list, in
 * a build without the imageviewer core too: the list is the menu's */
static void lane_screenshot_history(const char *dir)
{
   const struct playlist_entry *entry = NULL;
   playlist_t *hist = g_defaults.image_history;
   char path[600];
   size_t before;
   unsigned had = failures, n;

   CHECK(hist, "history: no image history playlist");
   if (!hist)
      return;
   CHECK(config_get_ptr()->bools.history_list_enable,
         "history: history lists are off");
   before = playlist_size(hist);

   snprintf(path, sizeof(path), "%s/harness_history_shot.png", dir);
   remove(path);
   CHECK(take_screenshot(dir, path, false, false, true, true),
         "history: the screenshot was not started");
   for (n = 0; n < 2000 && ss_in_flight(); n++)
      task_queue_check();
   CHECK(!ss_in_flight(), "history: the screenshot did not finish");
   CHECK(ss_png_complete(path), "history: the screenshot file is not a whole PNG");

   CHECK(playlist_size(hist) == before + 1,
         "history: %u entries after the screenshot, %u before",
         (unsigned)playlist_size(hist), (unsigned)before);
   if (playlist_size(hist))
      playlist_get_index(hist, 0, &entry);
   CHECK(entry && entry->path && string_is_equal(
            path_basename(entry->path), "harness_history_shot.png"),
         "history: the newest entry is \"%s\", not the screenshot",
         (entry && entry->path) ? entry->path : "");
   CHECK(entry && string_is_equal(entry->core_name, "imageviewer"),
         "history: the entry's core is \"%s\"",
         (entry && entry->core_name) ? entry->core_name : "");

   remove(path);
   if (failures == had)
      fprintf(stderr, "[pass] screenshot-history lane\n");
}
#endif
#endif

/* ------------------------------------------------------------------ */
/* Lane: fallback, threaded                                            */
/* ------------------------------------------------------------------ */

/* A main-thread task that counts the checks it is run in.  The queue
 * runs it once per task_queue_check(); more means a handler re-entered
 * the queue from inside a check. */
static unsigned probe_runs;
static bool     probe_stop;
static void probe_main_handler(retro_task_t *task)
{
   probe_runs++;
   if (probe_stop)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* A load that fails falls back to the dummy core, and the core stage
 * deinitialises the old core as it goes - with the close already
 * through, nothing is left for that to wait on.  With Threaded Tasks
 * on, the stage runs from inside the check: a wait there would gather
 * the queue again from within it, running the main-thread tasks a
 * second time in the same check. */
#if defined(HAVE_RUNAHEAD) && defined(HAVE_DYNAMIC) && defined(HAVE_THREADS)
/* Until the copy task has an answer: it reads and writes the whole
 * core file, which a loaded runner takes seconds over */
static enum runahead_copy_status secondary_wait(runloop_state_t *runloop_st,
      settings_t *settings)
{
   retro_time_t deadline = cpu_features_get_time_usec() + 10000000;
   for (;;)
   {
      enum runahead_copy_status st =
         secondary_core_ensure_exists(runloop_st, settings);
      if (     st != RUNAHEAD_COPY_PENDING
            || cpu_features_get_time_usec() > deadline)
         return st;
      task_queue_check();
      retro_sleep(1);
   }
}

/* Run-ahead's second instance on the threaded queue: the task copies
 * the core and opens the copy on the worker, and the main thread
 * takes the open handle.  The instance is the copy's own - its
 * statics are not the running core's - and comes up once.  A software
 * core, so the second instance is a whole one. */
static void lane_secondary_threaded(void)
{
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   enum runahead_copy_status st = RUNAHEAD_COPY_PENDING;
   unsigned (*sec_inits)(void)  = NULL;
   unsigned (*sec_keys)(void)   = NULL;
   unsigned primary_keys_before, sec_keys_before;
   const char *slash            = strrchr(core_path, '/');
   char nohw[600];
   unsigned primary_inits;
   unsigned had = failures;

   snprintf(nohw, sizeof(nohw), "%.*s/harness_core_nohw.so",
         slash ? (int)(slash - core_path) : 1, slash ? core_path : ".");
   CHECK(path_is_valid(nohw), "no %s: build.sh builds it", nohw);
   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(nohw),
         "the load was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the core did not come up");
   primary_inits = core_inits();

   st = secondary_wait(runloop_st, settings);
   CHECK(st == RUNAHEAD_COPY_READY, "the second instance was not created (%d)",
         (int)st);
   CHECK(runloop_st->secondary_lib_handle != NULL,
         "no handle for the second instance");
   if (runloop_st->secondary_lib_handle)
      sec_inits = (unsigned (*)(void))dylib_proc(
            runloop_st->secondary_lib_handle, "harness_core_inits");
   CHECK(sec_inits && sec_inits() == 1,
         "the second instance came up %u times", sec_inits ? sec_inits() : 0);
   CHECK(core_inits() == primary_inits,
         "bringing up the second instance re-ran the running core's init");
   CHECK(runloop_st->secondary_lib_handle != runloop_st->lib_handle,
         "the second instance shares the running core's handle");

   /* A key event bound for the core reaches both instances */
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (runloop_st->secondary_lib_handle)
      sec_keys = (unsigned (*)(void))dylib_proc(
            runloop_st->secondary_lib_handle, "harness_core_key_events");
   primary_keys_before = core_export("harness_core_key_events");
   sec_keys_before     = sec_keys ? sec_keys() : 0;
   input_keyboard_event(true, RETROK_KP7, 0, 0, RETRO_DEVICE_KEYBOARD);
   CHECK(core_export("harness_core_key_events") == primary_keys_before + 1,
         "the running core did not get the key event");
   CHECK(sec_keys && sec_keys() == sec_keys_before + 1,
         "the second instance did not get the key event");

   runahead_secondary_core_destroy(runloop_st);
   CHECK(!runloop_st->secondary_key_event,
         "the closed second instance's keyboard callback is still held");
   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(2);

   if (failures == had)
      fprintf(stderr, "[pass] secondary-threaded lane\n");
}
#endif

#if defined(HAVE_RUNAHEAD) && defined(HAVE_DYNAMIC) && defined(HAVE_THREADS)
/* A second instance of a hardware core: what the frontend holds a
 * pointer to - the hardware context's callbacks, the controller
 * description - stays the running core's, and closing the second
 * instance leaves nothing the next close of the running core would
 * call into. */
static void lane_secondary_keeps_callbacks(void)
{
   typedef retro_hw_context_reset_t (*hw_fn_t)(void);
   typedef const struct retro_controller_description *(*types_fn_t)(void);
   settings_t *settings          = config_get_ptr();
   runloop_state_t *runloop_st   = runloop_state_get_ptr();
   enum runahead_copy_status st  = RUNAHEAD_COPY_PENDING;
   struct retro_hw_render_callback *hwr;
   hw_fn_t    primary_hw    = NULL;
   types_fn_t primary_types = NULL;
   unsigned had = failures;

   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   open_menu();
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the core did not come up");
   if (runloop_st->lib_handle)
   {
      primary_hw    = (hw_fn_t)dylib_proc(runloop_st->lib_handle,
            "harness_core_hw_destroy_fn");
      primary_types = (types_fn_t)dylib_proc(runloop_st->lib_handle,
            "harness_core_port_types");
   }
   CHECK(primary_hw && primary_types, "the harness core exports are missing");

   st = secondary_wait(runloop_st, settings);
   CHECK(st == RUNAHEAD_COPY_READY, "the second instance was not created (%d)",
         (int)st);

   hwr = video_driver_get_hw_context();
   CHECK(primary_hw && hwr && hwr->context_destroy == primary_hw(),
         "the hardware context's callbacks are the second instance's");
   CHECK(primary_types
         && runloop_st->system.ports.size > 0
         && runloop_st->system.ports.data[0].types == primary_types(),
         "the controller description is the second instance's");

   runahead_secondary_core_destroy(runloop_st);
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload after the second instance was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the reload after the second instance did not go through");

   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(2);

   if (failures == had)
      fprintf(stderr, "[pass] secondary-keeps-callbacks lane\n");
}
#endif

static void lane_fallback_threaded(void)
{
   settings_t *settings = config_get_ptr();
   char bogus[512];
   retro_task_t *probe;
   unsigned had = failures, checks = 0, n;

   snprintf(bogus, sizeof(bogus), "%.500s.missing", core_path);
   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, true);
   task_queue_set_threaded();
   open_menu();

   probe_runs = 0;
   probe_stop = false;
   probe = task_init();
   probe->handler = probe_main_handler;
   probe->flags  |= RETRO_TASK_FLG_MAIN_THREAD | RETRO_TASK_FLG_MUTE;
   task_queue_push(probe);

   CHECK(task_push_load_contentless_core_from_menu(bogus),
         "the load of a missing core was not started");
   for (n = 0; n < LOAD_FRAMES && runloop_is_content_switching(); n++)
   {
      runloop_iterate();
      task_queue_check();
      checks++;
   }
   CHECK(!runloop_is_content_switching(), "the load did not finish");
   CHECK(runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY,
         "the fallback is not the dummy core");
   CHECK(probe_runs <= checks,
         "main-thread tasks ran %u times in %u checks: the load re-entered "
         "the queue from inside a check", probe_runs, checks);

   probe_stop = true;
   pump(3);
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload after the fallback was not started");
   pump(LOAD_FRAMES);
   CHECK(core_is_up(), "the reload after the fallback did not go through");
   configuration_set_bool(settings, settings->bools.threaded_data_runloop_enable, false);
   task_queue_unset_threaded();
   pump(2);

   if (failures == had)
      fprintf(stderr, "[pass] fallback-threaded lane (%u checks)\n", checks);
}

/* ------------------------------------------------------------------ */
/* Lane: not a core                                                    */
/* ------------------------------------------------------------------ */

/* Empties the message queue: true when a message on it held @want. */
static bool queued_message(const char *want)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool found                  = false;
   const char *m;
   while ((m = runloop_notice_frame(&runloop_st->notices)))
      if (strstr(m, want))
         found = true;
   return found;
}

/* A library that opens but is not a core - it lacks retro_init - is
 * found out only once the load has committed and the old session is
 * gone.  The load falls back to the dummy core: drivers come back, the
 * menu runs against them, and the failure is said.  Frames go on
 * being presented throughout. */
static void lane_not_a_core(void)
{
   struct load_frame log[LOAD_FRAMES];
   char noinit[600];
   const char *slash = strrchr(core_path, '/');
   unsigned n, i, presented_frames = 0;
   unsigned had          = failures;
   settings_t *settings = config_get_ptr();
   bool font_enable     = settings->bools.video_font_enable;

   snprintf(noinit, sizeof(noinit), "%.*s/harness_core_noinit.so",
         slash ? (int)(slash - core_path) : 1, slash ? core_path : ".");
   CHECK(path_is_valid(noinit), "no %s: build.sh builds it", noinit);

   open_menu();
   hook_install();
   queued_message("");   /* nothing left over from earlier lanes */
   /* Frames show queued messages on the OSD, taking them off the
    * queue; with it off they stay there to be read here. */
   settings->bools.video_font_enable = false;

   CHECK(task_push_load_contentless_core_from_menu(noinit),
         "the load of a library that is not a core was not started");
   n = run_load(log, LOAD_FRAMES);
   for (i = 0; i < n; i++)
      presented_frames += log[i].presented;
   CHECK(n < LOAD_FRAMES && !runloop_is_content_switching(),
         "the load did not finish within %u frames", LOAD_FRAMES);
   CHECK(queued_message(msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT)),
         "the failure was not said");
   CHECK(video_state_get_ptr()->data != NULL,
         "no video driver after the failed load");
   CHECK(input_state_get_ptr()->current_data != NULL,
         "no input driver after the failed load");
   CHECK(runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY,
         "the failed load did not fall back to the dummy core");
   CHECK(presented_frames >= 1, "no frame presented during the fallback");
   settings->bools.video_font_enable = font_enable;
   runloop_iterate();
   task_queue_check();
   CHECK(menu_is_up(), "menu not up after a failed load");

   /* And the real core loads again. */
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the reload after the failed load was not started");
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && core_is_up()
         && runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY,
         "the reload after the failed load did not go through");
   runloop_iterate();

   if (failures == had)
      fprintf(stderr, "[pass] not-a-core lane (%u presented)\n",
            presented_frames);
}

#ifdef HAVE_BSV_MOVIE
/* ------------------------------------------------------------------ */
/* Lane: replay start fails                                            */
/* ------------------------------------------------------------------ */

static unsigned rs_notified;
static char     rs_error[128];

/* The caller's notify, as command_reply_handler() passes it. */
static void rs_notify(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   (void)task; (void)task_data; (void)user_data;
   rs_notified++;
   strlcpy(rs_error, error ? error : "", sizeof(rs_error));
}

/* Record Replay passes over a taken slot, but the recording fails to
 * start: the caller is told, the replay slot setting stays and no
 * notice says it moved.
 * Once a recording starts, the setting follows it with the notice. */
static void lane_replay_start_fails(const char *dir)
{
   runloop_state_t      *runloop_st = runloop_state_get_ptr();
   input_driver_state_t *input_st   = input_state_get_ptr();
   settings_t           *settings   = config_get_ptr();
   command_t cmd;
   task_notify_t notify;
   char taken[600], chosen[600];
   unsigned had     = failures;
   bool font_enable = settings->bools.video_font_enable;

   run_harness_core();
   snprintf(runloop_st->name.replay, sizeof(runloop_st->name.replay),
         "%s/fails.replay", dir);
   configuration_set_bool(settings, settings->bools.replay_auto_index, false);
   configuration_set_int(settings, settings->ints.replay_slot, 2);
   runloop_get_replay_path(taken, sizeof(taken), 2);
   runloop_get_replay_path(chosen, sizeof(chosen), 3);
   filestream_write_file(taken, "taken", 5);
   queued_message("");
   /* the OSD off, so frames leave the notices on the queue */
   settings->bools.video_font_enable = false;

   notify.cb        = rs_notify;
   notify.user_data = NULL;
   rs_notified      = 0;
   rs_error[0]      = '\0';
   CHECK(command_event(CMD_EVENT_RECORD_REPLAY, &notify),
         "Record Replay was refused");
   CHECK(!queued_message("has a replay"),
         "the notice came before the recording started");
   /* slot 3 taken before the recording opens it */
   filestream_write_file(chosen, "taken", 5);
   pump(10);
   CHECK(!(input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING),
         "recording over %s", chosen);
   CHECK(settings->ints.replay_slot == 2,
         "a failed start moved the replay slot setting to %d",
         settings->ints.replay_slot);
   CHECK(!queued_message("has a replay"),
         "a failed start said the slot was taken");
   CHECK(rs_notified == 1 && *rs_error,
         "a failed start was answered %u times, error \"%s\"",
         rs_notified, rs_error);

   /* again as a network command, answered once it has started */
   remove(chosen);
   memset(&cmd, 0, sizeof(cmd));
   cmd.replier    = rr_replier;
   cmd.reply_dest = rr_reply_dest;
   cmd.reply_to   = rr_reply_to_cb;
   rr_replies     = 0;
   rr_reply[0]    = '\0';
   rr_source      = 1;
   CHECK(command_run(&cmd, "RECORD_REPLAY", ""),
         "RECORD_REPLAY was refused");
   CHECK(settings->ints.replay_slot == 2,
         "the replay slot setting moved before the recording started");
   CHECK(!queued_message("has a replay"),
         "the notice came before the recording started");
   pump(10);
   CHECK(input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING,
         "the recording did not start");
   CHECK(settings->ints.replay_slot == 3,
         "the replay slot setting is %d, not the recording's 3",
         settings->ints.replay_slot);
   CHECK(queued_message("slot 2 has a replay"),
         "no notice named the taken slot");
   CHECK(rr_replies == 1 && strncmp(rr_reply, "RECORD_REPLAY ", 14) == 0
         && !strstr(rr_reply, "ERROR"),
         "RECORD_REPLAY was answered \"%s\" (%u replies)",
         rr_reply, rr_replies);
   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   pump(2);

   settings->bools.video_font_enable = font_enable;
   remove(taken);
   remove(chosen);
   runloop_st->name.replay[0] = '\0';
   if (failures == had)
      fprintf(stderr, "[pass] replay-start-fails lane\n");
}
#endif

/* ------------------------------------------------------------------ */
/* Lane: close content                                                 */
/* ------------------------------------------------------------------ */

/* The Quick Menu's Close Content: the frame loop unloads the core,
 * which loads the dummy core - a staged load - and asks for the core
 * library to be loaded back afterwards, for Start Core.  That reload
 * must follow the dummy session, not land in the middle of it.  With
 * nothing to wait for, the old core closes in the frame the menu is
 * flushed to the Main Menu, which is still owed a full populate: a
 * header-only refresh leaves the menu driver in its Quick Menu state
 * (Ozone hides its sidebar). */
static void lane_close_content(void)
{
   struct load_frame log[LOAD_FRAMES];
   unsigned n;
   unsigned had = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();

   open_menu();
   hook_install();
   path_set(RARCH_PATH_CORE_LAST, core_path);

   menu_st->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
   pump(1);
   CHECK(runloop_is_content_switching(),
         "closing content did not start a staged load of the dummy core");
   CHECK(menu_st->flags & MENU_ST_FLAG_PENDING_RELOAD_CORE,
         "no core reload pending after the close");
   CHECK(!runloop_st->system.info.library_name,
         "the old core did not close in the frame of the close");
   CHECK(   (menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH)
         && !(menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE),
         "the Main Menu is not owed a full populate after the close");

   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && !runloop_is_content_switching(),
         "the close did not finish within %u frames", LOAD_FRAMES);
   CHECK(runloop_st->current_core_type == CORE_TYPE_DUMMY,
         "the dummy core is not running after the close");
   CHECK(menu_st->flags & MENU_ST_FLAG_PENDING_RELOAD_CORE,
         "the core library was reloaded into the session being built");
   CHECK(menu_is_up(), "menu not up after the close");

   /* The frames after: the menu's flush, then the reload into the
    * finished dummy session. */
   pump(2);
   CHECK(!(menu_st->flags & MENU_ST_FLAG_PENDING_RELOAD_CORE),
         "the core reload did not follow the close");
   CHECK(string_is_equal(runloop_st->system.info.library_name,
            "content_load_harness"),
         "the session does not carry the reloaded core (\"%s\")",
         runloop_st->system.info.library_name);
   CHECK(runloop_st->current_core_type == CORE_TYPE_DUMMY,
         "the reload started the core");

   /* Start Core, as the menu would, to leave a core running. */
   {
      content_ctx_info_t content_info = {0};
      CHECK(task_push_start_current_core(&content_info),
            "Start Core was not started");
      n = run_load(log, LOAD_FRAMES);
      CHECK(n < LOAD_FRAMES && core_is_up()
            && runloop_st->current_core_type != CORE_TYPE_DUMMY,
            "Start Core did not go through");
      runloop_iterate();
   }

   if (failures == had)
      fprintf(stderr, "[pass] close-content lane\n");
}

/* Staged loads started over @frames frames, the close's included. */
static unsigned count_loads(unsigned frames)
{
   unsigned i, loads = 0;
   bool was = runloop_is_content_switching();
   for (i = 0; i < frames; i++)
   {
      bool now;
      runloop_iterate();
      task_queue_check();
      now = runloop_is_content_switching();
      if (now && !was)
         loads++;
      was = now;
   }
   return loads;
}

static void start_current_core(const char *why)
{
   struct load_frame log[LOAD_FRAMES];
   content_ctx_info_t content_info = {0};
   unsigned n;
   CHECK(task_push_start_current_core(&content_info),
         "%s: Start Core was not started", why);
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && core_is_up()
         && runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY,
         "%s: Start Core did not go through", why);
   runloop_iterate();
}

/* A Close Content beside a core's own shutdown loads the dummy core
 * once; beside only a stale flush marker it still unloads. */
static void lane_close_after_core_shutdown(void)
{
   unsigned had = failures, loads;
   struct menu_state *menu_st  = menu_state_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   bool dummy_on_shutdown      = settings->bools.load_dummy_on_core_shutdown;

   if (runloop_st->current_core_type == CORE_TYPE_DUMMY)
      start_current_core("core shutdown close");
   open_menu();

   settings->bools.load_dummy_on_core_shutdown = true;
   runloop_st->flags |= RUNLOOP_FLAG_CORE_SHUTDOWN_INITIATED
                      | RUNLOOP_FLAG_SHUTDOWN_INITIATED;
   menu_st->flags    |= MENU_ST_FLAG_PENDING_ENV_SHUTDOWN_FLUSH
                      | MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
   loads = count_loads(LOAD_FRAMES);
   settings->bools.load_dummy_on_core_shutdown = dummy_on_shutdown;
   CHECK(loads == 1, "core shutdown with a close pending loaded the "
         "dummy core %u times", loads);
   CHECK(runloop_st->current_core_type == CORE_TYPE_DUMMY
         && !runloop_is_content_switching(),
         "the dummy core is not up after the core's shutdown");
   pump(4);

   start_current_core("stale flush close");
   open_menu();
   menu_st->flags |= MENU_ST_FLAG_PENDING_ENV_SHUTDOWN_FLUSH
                   | MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
   loads = count_loads(LOAD_FRAMES);
   CHECK(loads == 1 && runloop_st->current_core_type == CORE_TYPE_DUMMY,
         "a close beside a stale flush marker did not unload "
         "(%u loads)", loads);
   pump(4);
   start_current_core("after core shutdown close");

   if (failures == had)
      fprintf(stderr, "[pass] close beside a core shutdown\n");
}

#ifdef HAVE_CONFIGFILE
/* With the menu up a config replace runs after that frame's input
 * poll and baseline, so a held button is not reported again. */
static void lane_config_replace_menu_input(void)
{
   unsigned had = failures;
   char config[600];
   struct menu_state *menu_st = menu_state_get_ptr();

   open_menu();
   strlcpy(config, path_get(RARCH_PATH_CONFIG), sizeof(config));
   CHECK(*config, "config replace: no configuration loaded");
   strlcpy(menu_st->pending_config_path, config,
         sizeof(menu_st->pending_config_path));
   menu_st->input_time_us = 0;
   menu_st->flags        |= MENU_ST_FLAG_PENDING_CONFIG_REPLACE;
   runloop_iterate();
   task_queue_check();
   CHECK(!(menu_st->flags & MENU_ST_FLAG_PENDING_CONFIG_REPLACE),
         "config replace: the request did not run with the menu up");
   CHECK(menu_st->input_time_us != 0,
         "config replace: ran before the menu's input poll of its frame");
   pump(4);
   CHECK(menu_is_up(), "config replace: menu not up after the replace");

   if (failures == had)
      fprintf(stderr, "[pass] config replace after the menu input poll\n");
}
#endif

/* Close Content walks the menu stack back to a known parent; an
 * entry without a label is stepped over, not walked forever.  The
 * alarm turns a walk that never ends into a failure. */
static void close_walk_hung(int sig)
{
   (void)sig;
   fprintf(stderr, "FAIL %s: Close Content never left the menu stack "
         "walk on an entry without a label\n", __FILE__);
   _exit(1);
}

static void lane_close_unlabelled_stack(void)
{
   struct load_frame log[LOAD_FRAMES];
   unsigned n;
   unsigned had                = failures;
   struct menu_state *menu_st  = menu_state_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   menu_rows_t *stack;

   open_menu();
   stack = MENU_LIST_GET(menu_st->entries.list, 0);
   CHECK(stack && stack->size, "no menu stack to close from");
   if (!stack || !stack->size)
      return;
   /* The label may be lent from a read-only table: relabel, not free. */
   menu_rows_set_label_at_offset(stack, stack->size - 1, "");
   path_set(RARCH_PATH_CORE_LAST, core_path);

   menu_st->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
   signal(SIGALRM, close_walk_hung);
   alarm(10);
   pump(1);
   alarm(0);
   signal(SIGALRM, SIG_DFL);
   CHECK(!(menu_st->flags & MENU_ST_FLAG_PENDING_CLOSE_CONTENT),
         "the close was not taken");

   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && !runloop_is_content_switching(),
         "the close did not finish within %u frames", LOAD_FRAMES);
   pump(2);

   /* Start Core, to leave a core running as the lane before did. */
   {
      content_ctx_info_t content_info = {0};
      CHECK(task_push_start_current_core(&content_info),
            "Start Core was not started");
      n = run_load(log, LOAD_FRAMES);
      CHECK(n < LOAD_FRAMES && core_is_up()
            && runloop_st->current_core_type != CORE_TYPE_DUMMY,
            "Start Core did not go through");
      runloop_iterate();
   }

   if (failures == had)
      fprintf(stderr, "[pass] close-unlabelled-stack lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: dummy session describes the selected core                    */
/* ------------------------------------------------------------------ */

/* How a static build boots: the dummy session carries the selected
 * core's system info, or the menu offers no Start Core. */
static void lane_dummy_selected_core(void)
{
   struct load_frame log[LOAD_FRAMES];
   content_ctx_info_t content_info = {0};
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned n;
   unsigned had = failures;

   open_menu();
   path_set(RARCH_PATH_CORE, core_path);

   CHECK(task_push_start_dummy_core(&content_info),
         "the dummy session was not started");
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && !runloop_is_content_switching(),
         "the dummy session did not come up within %u frames",
         LOAD_FRAMES);
   CHECK(runloop_st->current_core_type == CORE_TYPE_DUMMY,
         "the dummy core is not running");
   CHECK(runloop_st->system.load_no_content,
         "the selected core's no-game support is missing (no Start Core)");
   CHECK(string_is_equal(runloop_st->system.info.library_name,
            "content_load_harness"),
         "the session names \"%s\", not the selected core",
         runloop_st->system.info.library_name);

   /* Start Core, to leave a core running */
   CHECK(task_push_start_current_core(&content_info),
         "Start Core was not started");
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && core_is_up()
         && runloop_st->current_core_type != CORE_TYPE_DUMMY,
         "Start Core did not go through");
   runloop_iterate();

   if (failures == had)
      fprintf(stderr, "[pass] dummy selected-core lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: focus that comes with the frames                             */
/* ------------------------------------------------------------------ */

/* A window given focus only once it presents, as an OpenXR session
 * is: a core started from the dummy session is presented and runs,
 * with Pause When Not Focused on. */
#define FOCUS_AFTER_FRAMES 3
#define FOCUS_LANE_FRAMES  30

static video_driver_t focus_null;
static unsigned focus_presented;

static void *focus_init(const video_info_t *video)
{
   focus_presented = 0;
   return focus_null.init(video);
}

static bool focus_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   focus_presented++;
   return focus_null.frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static bool focus_has(void *data)
{
   (void)data;
   return focus_presented >= FOCUS_AFTER_FRAMES;
}

static void lane_focus_follows_frames(void)
{
   struct load_frame log[LOAD_FRAMES];
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool saved_pause            = settings->bools.pause_nonactive;
   unsigned i, n, runs;
   unsigned had = failures;

   configuration_set_bool(settings, settings->bools.pause_nonactive, true);
   focus_null       = video_null;
   video_null.init  = focus_init;
   video_null.frame = focus_frame;
   video_null.focus = focus_has;

   /* as after starting RetroArch with no core: none has run a frame */
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   pump(LOAD_FRAMES);
   open_menu();
   CHECK(runloop_st->current_core_type == CORE_TYPE_DUMMY,
         "the core was not unloaded");

   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "the load was not started");
   n = run_load(log, LOAD_FRAMES);
   CHECK(n < LOAD_FRAMES && core_is_up()
         && runloop_st->current_core_type != CORE_TYPE_DUMMY,
         "the load did not go through");
   CHECK(!video_driver_has_focus(),
         "the rebuilt window has focus before it presented");

   runs = core_export("harness_core_runs");
   for (i = 0; i < FOCUS_LANE_FRAMES; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   CHECK(focus_presented >= FOCUS_AFTER_FRAMES,
         "%u frames presented to the unfocused window in %u iterations: "
         "it never gets its focus", focus_presented, FOCUS_LANE_FRAMES);
   CHECK(core_export("harness_core_runs") > runs + FOCUS_LANE_FRAMES / 2,
         "the core ran %u frames in %u iterations",
         core_export("harness_core_runs") - runs, FOCUS_LANE_FRAMES);
   CHECK(!(runloop_st->flags & RUNLOOP_FLAG_PAUSED),
         "the core is still paused with the window focused");

   video_null = focus_null;
   configuration_set_bool(settings, settings->bools.pause_nonactive,
         saved_pause);
   if (failures == had)
      fprintf(stderr, "[pass] focus follows frames lane\n");
}

/* ------------------------------------------------------------------ */

#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
/* Focused producer/reader regressions run in their own frontend session. */
static void review_core_info(void)
{
   char directory[PATH_MAX_LENGTH], id[256], path[PATH_MAX_LENGTH];
   bool cache_supported = false;
   FILE *file;
   settings_t *settings = config_get_ptr();
   fill_pathname_basedir(directory, core_path, sizeof(directory));
   core_info_get_file_id(path_basename(core_path), id, sizeof(id));
   snprintf(path, sizeof(path), "%s/%s.info", harness_dir, id);
   file = fopen(path, "wb");
   CHECK(file != NULL, "review: core info fixture could not be written");
   if (!file)
      return;
   fputs("corename = \"content_load_harness\"\nsupports_no_game = \"true\"\n"
         "savestate = \"true\"\nsavestate_support_level = \"deterministic\"\n", file);
   fclose(file);
   configuration_set_string(settings, settings->paths.directory_libretro, directory);
   configuration_set_bool(settings, settings->bools.core_info_cache_enable, false);
   configuration_set_bool(settings, settings->bools.show_hidden_files, false);
   core_info_deinit_list();
   CHECK(core_info_init_list(harness_dir, directory, "so|dll", false, false, &cache_supported)
         && core_info_load(core_path), "review: real core info lookup failed");
}

static bool review_start_content(char *game, size_t size)
{
   content_ctx_info_t info = {0};
   FILE *file;
   settings_t *settings = config_get_ptr();
   snprintf(game, size, "%s/review.bin", harness_dir);
   file = fopen(game, "wb");
   if (!file)
      return false;
   fputs("state review", file);
   fclose(file);
   configuration_set_bool(settings, settings->bools.savestate_thumbnail_enable, false);
   configuration_set_bool(settings, settings->bools.savestate_file_compression, false);
   configuration_set_bool(settings, settings->bools.sort_savestates_enable, false);
   configuration_set_bool(settings, settings->bools.sort_savestates_by_content_enable, false);
   set_save_state_in_background(false);
   open_menu();
   return task_push_load_content_with_new_core_from_menu(core_path, game,
         &info, CORE_TYPE_PLAIN, NULL, NULL) && settle() && runloop_content_loaded();
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
static void lane_session_core_file(void)
{
   char game[600], selected[600], moved[600], core[600];
   const char *roms[2];
   unsigned phase;

   roms[0] = game;
   roms[1] = game;
   snprintf(selected, sizeof(selected), "%s/gone_libretro.so", harness_dir);
   snprintf(moved, sizeof(moved), "%s/moved_libretro.so", harness_dir);
   CHECK(session_menu_copy_file(selected, core_path)
         && rename(selected, moved) == 0,
         "session core file: could not remove the selected fixture");
   for (phase = 0; phase < 2; phase++)
   {
      struct session_load_result result = {0};
      bool switched = false;
      unsigned i;
      if (phase)
         CHECK(path_mkdir(selected), "session core file: directory fixture failed");
      CHECK(review_start_content(game, sizeof(game)),
            "session core file: could not start the live game");
      strlcpy(core, path_get(RARCH_PATH_CORE), sizeof(core));
      CHECK(task_push_load_session_with_core(selected, roms, 2, NULL,
                session_load_reply, &result),
            "session core file: validation was not queued");
      for (i = 0; i < 600 && task_content_load_pending(); i++)
      {
         pump(1);
         switched |= runloop_is_content_switching();
      }
      CHECK(result.calls == 1 && string_is_equal(result.error,
               msg_hash_to_str(MSG_FAILED_TO_OPEN_LIBRETRO_CORE)) && !result.up && !switched
            && !task_content_load_pending() && !core_session_pending()
            && runloop_content_loaded()
            && string_is_equal(path_get(RARCH_PATH_CONTENT), game)
            && string_is_equal(path_get(RARCH_PATH_CORE), core),
            "session core file: %s core disturbed the game (switch=%d, replies=%u, error=%s)",
            phase ? "directory" : "removed", (int)switched, result.calls,
            result.error ? result.error : "(none)");
   }
}

#ifdef HAVE_CONFIGFILE
static void lane_session_config(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   char selected[600], config[600], game[600], nohw[600];
   unsigned phase;

   harness_sibling(nohw, sizeof(nohw), "harness_core_nohw.so");
   for (phase = 0; phase < 2; phase++)
   {
      struct session_load_result result = {0};
      const char *roms[2];
      unsigned i;
      roms[0] = game;
      roms[1] = phase ? game : "missing-config-session.bin";
      CHECK(review_start_content(game, sizeof(game)),
            "session config: could not start the live game");
      open_menu();
      strlcpy(config, path_get(RARCH_PATH_CONFIG), sizeof(config));
      snprintf(selected, sizeof(selected), "%s/session-config-%u.cfg",
            harness_dir, phase);
      CHECK(session_menu_copy_file(selected, config),
            "session config: could not copy the replacement configuration");
      CHECK(task_push_load_session_with_core(nohw, roms, 2, NULL,
                session_load_reply, &result),
            "session config: validation was not queued");
      strlcpy(menu_st->pending_config_path, selected, sizeof(menu_st->pending_config_path));
      menu_st->flags |= MENU_ST_FLAG_PENDING_CONFIG_REPLACE;
      runloop_iterate();
      CHECK(!result.calls && (menu_st->flags & MENU_ST_FLAG_PENDING_CONFIG_REPLACE)
            && string_is_equal(path_get(RARCH_PATH_CONFIG), config)
            && !path_is_empty(RARCH_PATH_CORE),
            "session config: changed live paths or consumed the request during validation");
      for (i = 0; i < 600 && (task_content_load_pending()
            || (menu_st->flags & MENU_ST_FLAG_PENDING_CONFIG_REPLACE)); i++)
         pump(1);
      CHECK(i < 600 && result.calls == 1 && (phase ? result.up : !!result.error)
            && string_is_equal(path_get(RARCH_PATH_CONFIG), selected)
            && runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY,
            "session config: replacement did not finish after validation %s "
            "(frames=%u, replies=%u, up=%d, menu=%d, queued=%d, config=%s)",
            phase ? "succeeded" : "failed", i, result.calls, (int)result.up,
            (int)menu_is_up(), !!(menu_st->flags & MENU_ST_FLAG_PENDING_CONFIG_REPLACE),
            path_get(RARCH_PATH_CONFIG));
   }
}
#endif
#endif

static runtime_log_t *review_log_mode(const char *game, bool per_core)
{
   settings_t *settings = config_get_ptr();
   return runtime_log_init(game, core_path, settings->paths.directory_runtime_log,
         settings->paths.directory_playlist, per_core);
}

static runtime_log_t *review_log(const char *game)
{
   return review_log_mode(game, true);
}

static void lane_suspend_slot(bool aggregate)
{
   char game[600], other[600], runtime[600];
   runtime_log_t *before, *after;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings = config_get_ptr();
   content_ctx_info_t info = {0};
   retro_time_t elapsed;
   FILE *file;
   unsigned i;
   snprintf(runtime, sizeof(runtime), "%s/runtime", harness_dir);
   configuration_set_string(settings, settings->paths.directory_runtime_log, runtime);
   configuration_set_bool(settings, settings->bools.content_runtime_log, true);
   configuration_set_bool(settings, settings->bools.content_runtime_log_aggregate, false);
   configuration_set_bool(settings, settings->bools.savestate_auto_index, true);
   settings->uints.savestate_max_keep = 3;
   CHECK(review_start_content(game, sizeof(game)), "suspend: content did not load");
   for (i = 0; i < 3; i++)
      CHECK(state_save_marked(0x10 + i), "suspend: initial save failed");
   CHECK(settings->ints.state_slot == 2, "suspend: initial ring did not reach slot 2");
   CHECK(task_push_load_contentless_core_from_menu(core_path) && settle(),
         "suspend: the clean exit did not complete");
   before = review_log(game);
   CHECK(before && before->state_slot == 2 && before->play_count > 0,
         "suspend: no clean-exit slot 2 log was established");
   if (!before)
      return;
   CHECK(task_push_load_content_with_new_core_from_menu(core_path, game,
            &info, CORE_TYPE_PLAIN, NULL, NULL) && settle(), "suspend: reload failed");
   CHECK(settings->ints.state_slot == 2, "suspend: reload did not restore slot 2");
   CHECK(state_save_marked(0x23) && state_save_marked(0x24), "suspend: wrap saves failed");
   CHECK(settings->ints.state_slot == 0 && runloop_savestate_exists(0)
         && runloop_savestate_exists(2) && runloop_savestate_exists(3)
         && !runloop_savestate_exists(1), "suspend: expected ring {0,2,3} not reached");
   if (aggregate)
   {
      configuration_set_bool(settings, settings->bools.content_runtime_log, false);
      configuration_set_bool(settings, settings->bools.content_runtime_log_aggregate, true);
   }
   /* Cached content owns the log even if the next content path changed. */
   snprintf(other, sizeof(other), "%s/other.bin", harness_dir);
   file = fopen(other, "wb");
   CHECK(file != NULL, "suspend: could not create the other content");
   if (file) { fputs("other", file); fclose(file); }
   path_set(RARCH_PATH_CONTENT, other);
   elapsed = runloop_st->core_runtime_usec;
   retroarch_save_for_suspend();
   retroarch_save_for_suspend();
   if (aggregate)
   {
      /* The slot goes where the exit writes it: the aggregate log,
       * which the next start reads; the disabled per-core log stays
       * as the last per-core exit left it. */
      after = review_log_mode(game, false);
      CHECK(after && path_is_valid(after->path) && after->state_slot == 0
            && after->play_count == 0,
            "suspend: aggregate log missing slot 0, or counted the session");
      free(after);
      CHECK(runloop_runtime_log_state_slot(settings, game, core_path,
               runloop_st->name.savestate) == 0,
            "suspend: the start would not read slot 0 from the aggregate log");
      after = review_log(game);
      CHECK(after && after->state_slot == 2
            && after->play_count == before->play_count,
            "suspend: the disabled per-core log was written");
   }
   else
   {
      after = review_log(game);
      CHECK(after && after->state_slot == 0, "suspend: existing stale slot 2 won over completed slot 0");
      CHECK(after && after->play_count == before->play_count
            && !memcmp(&after->runtime, &before->runtime, sizeof(after->runtime))
            && !memcmp(&after->last_played, &before->last_played, sizeof(after->last_played)),
            "suspend: slot persistence counted the running session");
   }
   CHECK(runloop_st->core_runtime_usec == elapsed
         && !strcmp(runloop_st->runtime_content_path, game),
         "suspend: the active session accounting or owner was reset");
   free(after);
   after = review_log(other);
   CHECK(after && !path_is_valid(after->path), "suspend: the next content received the old content's log");
   free(after);
   path_set(RARCH_PATH_CONTENT, game);
   /* A deliberate older selection remains meaningful with auto-index on. */
   configuration_set_int(settings, settings->ints.state_slot, 2);
   retroarch_save_for_suspend();
   after = review_log_mode(game, !aggregate);
   CHECK(after && after->state_slot == 2
         && after->play_count == (aggregate ? 0 : before->play_count),
         "suspend: a deliberate older selection was lost");
   free(after);
   free(before);
}

static void lane_playlist_preselection(void)
{
   char game[600], lpl[600], state[PATH_MAX_LENGTH], foreign[600];
   char game_states[PATH_MAX_LENGTH], empty[600], sorted_dir[PATH_MAX_LENGTH];
   playlist_config_t cfg;
   struct playlist_entry entry;
   runtime_log_t *log;
   settings_t *settings = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   FILE *file;
   CHECK(review_start_content(game, sizeof(game)), "playlist: content did not load");
   strlcpy(game_states, runloop_st->name.savestate, sizeof(game_states));
   configuration_set_bool(settings, settings->bools.savestate_auto_index, false);
   runloop_get_savestate_path(state, sizeof(state), 4);
   CHECK(save_marked_slot(4, 0x44, state), "playlist: slot 4 was not saved");
   log = review_log(game);
   CHECK(log != NULL, "playlist: no runtime log");
   if (!log)
      return;
   memset(&cfg, 0, sizeof(cfg));
   snprintf(lpl, sizeof(lpl), "%s/playlists/review.lpl", harness_dir);
   playlist_config_set_path(&cfg, lpl);
   cfg.capacity = 16;
   CHECK(playlist_init_cached(&cfg), "playlist: cache failed");
   memset(&entry, 0, sizeof(entry));
   entry.core_path = core_path;
   entry.core_name = (char*)"content_load_harness";
   /* An entry with no state anywhere; a push goes in at the top, so
    * it ends up second. */
   snprintf(empty, sizeof(empty), "%s/empty.bin", harness_dir);
   entry.path = empty;
   CHECK(playlist_push(playlist_get_cached(), &entry), "playlist: empty entry was not added");
   entry.path = game;
   CHECK(playlist_push(playlist_get_cached(), &entry), "playlist: entry was not added");
   open_menu();
   menu_st->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
   pump(1);
   CHECK(settle(), "playlist: close did not complete");
   pump(3);
   CHECK(!(runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING), "playlist: content is still running");
   snprintf(foreign, sizeof(foreign), "%s/foreign.bin", harness_dir);
   path_set(RARCH_PATH_NAMES, foreign);
   runloop_get_savestate_path(state, sizeof(state), 9);
   file = fopen(state, "wb");
   CHECK(file != NULL, "playlist: unrelated state fixture failed");
   if (file) { fputc(0x99, file); fclose(file); }
   log->state_slot = 9;
   runtime_log_save(log);
   configuration_set_int(settings, settings->ints.state_slot, 7);
   configuration_set_bool(settings, settings->bools.savestate_auto_index, true);
   menu_st->driver_data->rpl_entry_selection_ptr = 0;
   /* The entry's core is probed, not loaded: a load is what quits a
    * static build, and on this one it drops a staged subsystem */
   runloop_st->subsystem_current_count = 1;
   CHECK(accept_open_screen(DISPLAYLIST_STATE_SLOT_RUN, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR,
            MENU_ENUM_LABEL_STATE_SLOT_RUN, "Load State") == 1001,
         "playlist: Load State list was not built");
   CHECK(runloop_st->subsystem_current_count == 1,
         "playlist: the Load State list loaded the entry's core");
   runloop_st->subsystem_current_count = 0;
   CHECK(menu_st->selection_ptr == 5 && settings->ints.state_slot == 7,
         "playlist: missing or other-game slot 9 was preselected, or global slot changed");
   /* Resolving the entry's states loads no content path and names
    * only the states, which the dropdown thumbnails read. */
   CHECK(string_is_equal(path_get(RARCH_PATH_CONTENT), foreign),
         "playlist: the Load State list changed the content path");
   CHECK(string_is_equal(runloop_st->name.savestate, game_states),
         "playlist: state name \"%s\" is not the entry's \"%s\"",
         runloop_st->name.savestate, game_states);
   /* An entry with nothing on disk preselects Auto, and resolving
    * its per-content-directory folder creates nothing. */
   configuration_set_bool(settings, settings->bools.sort_savestates_by_content_enable, true);
   menu_st->driver_data->rpl_entry_selection_ptr = 1;
   accept_open_screen(DISPLAYLIST_STATE_SLOT_RUN, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR,
         MENU_ENUM_LABEL_STATE_SLOT_RUN, "Load State");
   CHECK(menu_st->selection_ptr == 0,
         "playlist: an entry without states did not preselect Auto (%u)",
         (unsigned)menu_st->selection_ptr);
   /* states in <savestate dir>/<content's folder name>/ */
   fill_pathname_join(sorted_dir, harness_dir, path_basename(harness_dir),
         sizeof(sorted_dir));
   CHECK(!path_is_directory(sorted_dir),
         "playlist: the Load State list created \"%s\"", sorted_dir);
   CHECK(string_starts_with(runloop_st->name.savestate, sorted_dir),
         "playlist: state name \"%s\" is not in the per-content folder",
         runloop_st->name.savestate);
   configuration_set_bool(settings, settings->bools.sort_savestates_by_content_enable, false);
   menu_st->driver_data->rpl_entry_selection_ptr = 0;
   log->state_slot = 4;
   runtime_log_save(log);
   accept_open_screen(DISPLAYLIST_STATE_SLOT_RUN, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR,
         MENU_ENUM_LABEL_STATE_SLOT_RUN, "Load State");
   CHECK(menu_st->selection_ptr == 5, "playlist: valid remembered slot 4 was not selected");
   log->state_slot = 9;
   runtime_log_save(log);
   configuration_set_bool(settings, settings->bools.savestate_auto_index, false);
   accept_open_screen(DISPLAYLIST_STATE_SLOT_RUN, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR,
         MENU_ENUM_LABEL_STATE_SLOT_RUN, "Load State");
   CHECK(menu_st->selection_ptr == 10, "playlist: manual slot selection changed");
   log->state_slot = 4;
   runtime_log_save(log);
   configuration_set_bool(settings, settings->bools.savestate_auto_index, true);
   accept_open_screen(DISPLAYLIST_STATE_SLOT_RUN, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR,
         MENU_ENUM_LABEL_STATE_SLOT_RUN, "Load State");
   CHECK(menu_st->selection_ptr == 5 && accept_press_ok("4") && settle(),
         "playlist: the preselected slot did not start its content");
   CHECK(core_export("harness_core_state_loaded") == 0x44,
         "playlist: the core did not consume the selected entry's state");
   free(log);
}

static void (*review_unload_game)(void);
static unsigned review_unloads;
static bool review_unloaded_pending;

static void review_observe_unload(void)
{
   review_unloads++;
   review_unloaded_pending = state_task_in_flight();
   review_unload_game();
}

static void lane_blocking_state_close(bool main_deinit)
{
   char game[600], state[PATH_MAX_LENGTH];
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   CHECK(review_start_content(game, sizeof(game)), "blocking close: content did not load");
   CHECK(state_save_marked(0x11), "blocking close: initial save failed");
   runloop_get_current_savestate_path(state, sizeof(state));
   core_mark_state(0x22);
   CHECK(content_save_state(state, true), "blocking close: overwrite refused");
   CHECK(content_load_state_in_progress(NULL) && !content_save_state_in_progress(NULL),
         "blocking close: backup-before-write state not reached");
   fprintf(stderr, "[observe] overwrite backup pending before real teardown\n");
   review_unload_game = runloop_st->current_core.retro_unload_game;
   runloop_st->current_core.retro_unload_game = review_observe_unload;
   if (main_deinit)
      CHECK(retroarch_ctl(RARCH_CTL_MAIN_DEINIT, NULL), "blocking close: main deinit failed");
   else
      CHECK(command_event(CMD_EVENT_CORE_DEINIT, NULL), "blocking close: core deinit failed");
   CHECK(review_unloads == 1 && !review_unloaded_pending && !state_task_in_flight(),
         "blocking close: real retroarch.c teardown unloaded the core before its replacement completed");
   fprintf(stderr, "[observe] unloads=%u, pending at unload=%u, pending after teardown=%u\n",
         review_unloads, (unsigned)review_unloaded_pending, (unsigned)state_task_in_flight());
   /* Cleanup after the observation cannot turn a premature unload into a pass. */
   content_wait_for_load_state_task();
   content_wait_for_save_state_task();
   /* Core-only deinit normally precedes another core init. This process
    * exits instead, so main_exit must not unload the same core again. */
   if (!main_deinit)
      runloop_is_inited_clear();
}
#endif

int main(int argc, char *argv[])
{
   char cfg_path[512];
   char dir[400];
   /* NULL past the last argument, as a real main()'s argv is: the
    * option parser reads up to that. */
   char *rarch_argv[10] = {0};
   char state_path[512];
   int rarch_argc = 0;
   FILE *cfg;
   (void)argc;

   {
      const char *tmp = getenv("TMPDIR");
      if (!tmp || !*tmp)
         tmp = getenv("TEMP");
      if (!tmp || !*tmp)
         tmp = "/tmp";
      snprintf(dir, sizeof(dir), "%s/content_load_harness_%ld",
            tmp, (long)getpid());
   }
   if (!path_mkdir(dir))
      return 1;
   strlcpy(harness_dir, dir, sizeof(harness_dir));

   snprintf(cfg_path, sizeof(cfg_path), "%s/harness.cfg", dir);
   if ((cfg = fopen(cfg_path, "wb")))
   {
      fprintf(cfg, "video_driver = \"%s\"\n",
            getenv("HARNESS_REVIEW_VIDEO") ? getenv("HARNESS_REVIEW_VIDEO") : "null");
      fprintf(cfg, "audio_driver = \"null\"\n");
      fprintf(cfg, "input_driver = \"null\"\n");
      fprintf(cfg, "input_joypad_driver = \"null\"\n");
      fprintf(cfg, "menu_driver = \"rgui\"\n");
      fprintf(cfg, "video_threaded = \"false\"\n");
      fprintf(cfg, "video_vsync = \"false\"\n");
      fprintf(cfg, "menu_pause_libretro = \"true\"\n");
      fprintf(cfg, "config_save_on_exit = \"false\"\n");
      if (getenv("HARNESS_STATE_REVIEW"))
      {
         fprintf(cfg, "pause_nonactive = \"false\"\n");
         fprintf(cfg, "core_options_path = \"%s/core-options.cfg\"\n", dir);
         fprintf(cfg, "rgui_config_directory = \"%s/config\"\n", dir);
         fprintf(cfg, "savefile_directory = \"%s\"\n", dir);
      }
      fprintf(cfg, "savestate_auto_save = \"false\"\n");
      fprintf(cfg, "menu_show_load_content_animation = \"false\"\n");
      fprintf(cfg, "threaded_data_runloop_enable = \"%s\"\n",
            getenv("HARNESS_REVIEW_THREADED") ? "true" : "false");
      /* The null MIDI driver's one output: the MIDI lane's device */
      fprintf(cfg, "midi_driver = \"null\"\n");
      fprintf(cfg, "midi_output = \"Null\"\n");
      /* The records of the cores asked live next to the info cache */
      fprintf(cfg, "libretro_info_path = \"%s\"\n", dir);
      /* Where a contentless core's states go, named after the core:
       * the close-waits-for-save lane needs a save that can be
       * written, on every load */
      fprintf(cfg, "savestate_directory = \"%s\"\n", dir);
      fprintf(cfg, "playlist_directory = \"%s/playlists\"\n", dir);
      fclose(cfg);
   }
   {
      char playlist[600];
      FILE *lpl;
      snprintf(playlist, sizeof(playlist), "%s/playlists", dir);
      path_mkdir(playlist);
      snprintf(playlist, sizeof(playlist), "%s/playlists/harness.lpl", dir);
      if ((lpl = fopen(playlist, "wb")))
      {
         fprintf(lpl, "{\"version\": \"1.5\", \"items\": []}\n");
         fclose(lpl);
      }
   }

   if (getenv("HARNESS_VERBOSE"))
      verbosity_enable();
   midi_install_counting_driver();
   /* The boot core asks for MIDI in its load: lane_midi_boot */
   putenv((char*)"HARNESS_CORE_MIDI=1");

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   runloop_msg_queue_init();   /* as rarch_main() does */

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;
   /* The harness core, built next to this binary by build.sh. Either
    * separator: Windows argv[0] carries backslashes. */
   {
      const char *slash = strrchr(argv[0], '/');
#ifdef _WIN32
      const char *bslash = strrchr(argv[0], '\\');
      if (bslash && (!slash || bslash > slash))
         slash = bslash;
#endif
      {
         int dirlen = slash ? (int)(slash - argv[0]) : 1;
         snprintf(core_path, sizeof(core_path),
#ifdef _WIN32
               "%.*s/harness_core.dll",
#else
               "%.*s/harness_core.so",
#endif
               dirlen, slash ? argv[0] : ".");
      }
   }
   rarch_argv[rarch_argc++] = (char*)"-L";
   rarch_argv[rarch_argc++] = core_path;
   snprintf(state_path, sizeof(state_path), "%s/harness.state", dir);
   if (getenv("HARNESS_VERBOSE"))
      rarch_argv[rarch_argc++] = (char*)"-v";

   retroarch_user_dirs_hold();
   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }
   {
      unsigned i;
      for (i = 0; i < 5; i++)
         runloop_iterate();
   }
   CHECK(runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY,
         "harness core did not start (dummy core running)");

#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
   if (getenv("HARNESS_STATE_REVIEW"))
   {
      const char *which = getenv("HARNESS_STATE_REVIEW");
      retroarch_user_dirs_release();
      review_core_info();
      CHECK(task_queue_is_threaded() == (getenv("HARNESS_REVIEW_THREADED") != NULL),
            "the requested task backend was not activated");
      if (!strcmp(which, "suspend") || !strcmp(which, "suspend-aggregate"))
         lane_suspend_slot(!strcmp(which, "suspend-aggregate"));
      else if (!strcmp(which, "playlist"))
         lane_playlist_preselection();
       else if (!strcmp(which, "close-core") || !strcmp(which, "close-main"))
          lane_blocking_state_close(!strcmp(which, "close-main"));
       else if (!strcmp(which, "session-load"))
          lane_session_load();
       else if (!strcmp(which, "content-reply"))
          lane_content_reply(dir);
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      else if (!strcmp(which, "session-core-file"))
         lane_session_core_file();
#ifdef HAVE_CONFIGFILE
      else if (!strcmp(which, "session-config"))
         lane_session_config();
#endif
      else if (!strcmp(which, "session-menu"))
      {
         lane_session_setup_staging();
         lane_session_menu_flow();
      }
      else if (!strcmp(which, "session-quit")
            || !strcmp(which, "session-budget")
            || !strcmp(which, "session-close-valid")
            || !strcmp(which, "session-close-invalid"))
         lane_session_validation_review(which);
#endif
      else
         CHECK(false, "unknown state review case %s", which);
      main_exit(NULL);
      if (!failures)
         fprintf(stderr, "[pass] actual frontend state review: %s\n", which);
      return failures ? 1 : 0;
   }
#endif
   lane_user_dirs_held(dir);
   lane_midi_boot();
   lane_staged();
   lane_core_opened_once();
   lane_audio_kept();
#ifdef HAVE_AUDIOMIXER
   lane_menu_sound_close();
#endif
   lane_midi_requested();
#if defined(HAVE_DYNAMIC)
   lane_probe_cached();
   lane_session_load();
#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_MENU)
   lane_session_setup_staging();
   lane_session_menu_flow();
#endif
#endif
   lane_one_at_a_time();
   lane_cloud_backups_left(dir);
#if defined(HAVE_DYNAMIC) && defined(HAVE_THREADS)
   lane_core_preloaded();
#endif
#ifdef HAVE_REWIND
   lane_rewind_after_load();
#endif
   lane_reinit_deferred();
   lane_fallback();
   lane_fallback_threaded();
#if defined(HAVE_RUNAHEAD) && defined(HAVE_DYNAMIC) && defined(HAVE_THREADS)
   lane_secondary_threaded();
   lane_secondary_keeps_callbacks();
#endif
   lane_not_a_core();
   lane_hw_request();
   lane_queue_survives();
   lane_close_content();
   lane_close_after_core_shutdown();
#ifdef HAVE_CONFIGFILE
   lane_config_replace_menu_input();
#endif
   lane_close_unlabelled_stack();
   lane_dummy_selected_core();
   lane_focus_follows_frames();
   lane_close_waits_for_save();
#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
   lane_close_waits_main_menu();
#endif
#ifdef HAVE_NETWORKING
   lane_host_setup_deferred();
#endif
   lane_acceptance(dir);
#ifdef HAVE_BSV_MOVIE
   lane_replay_reply(dir);
   lane_replay_start_fails(dir);
#endif
   lane_state_slot_reply();
#ifdef HAVE_DYNAMIC
   lane_state_load_latency();
#endif
#if defined(HAVE_DYNAMIC) && defined(HAVE_SCREENSHOTS)
   lane_screenshots_held(dir);
#endif
#ifdef HAVE_DYNAMIC
   lane_state_hold_full();
#endif
#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
   lane_playlist_state_slot();
   lane_core_title_held();
#endif
   lane_content_reply(dir);
#if defined(HAVE_SCREENSHOTS) && defined(HAVE_RPNG)
   lane_screenshot_steps(dir);
   lane_screenshot_long_names(dir);
#ifdef HAVE_DYNAMIC
   lane_thumbnail_not_written();
   lane_thumbnail_dropped();
#endif
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   lane_screenshot_history(dir);
#endif
#endif
#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
   /* Last: a content load leaves its save state name behind for the
    * contentless loads after it */
   lane_prefetch_follows_new_core();
#ifdef HAVE_COMPRESSION
   lane_block_extract_archive();
#endif
   lane_contentless_names();
#endif
   /* Last of all: the session ends with it. */
   lane_quit_waits_for_save();

   main_exit(NULL);

   remove(cfg_path);
   remove(state_path);
   {
      char leftover[600];
      snprintf(leftover, sizeof(leftover), "%s/core_probe.cache", dir);
      remove(leftover);
      snprintf(leftover, sizeof(leftover), "%s/core_info.cache", dir);
      remove(leftover);
      snprintf(leftover, sizeof(leftover), "%s.png", state_path);
      remove(leftover);
      /* the contentless core's states, flat or in its own folder */
      snprintf(leftover, sizeof(leftover),
            "%s/content_load_harness.state", dir);
      remove(leftover);
      snprintf(leftover, sizeof(leftover),
            "%s/content_load_harness.state.png", dir);
      remove(leftover);
      snprintf(leftover, sizeof(leftover),
            "%s/content_load_harness/content_load_harness.state", dir);
      remove(leftover);
      snprintf(leftover, sizeof(leftover),
            "%s/content_load_harness/content_load_harness.state.png", dir);
      remove(leftover);
      {
         static const char *const lpls[] = {
            "content_favorites.lpl", "content_history.lpl",
            "content_music_history.lpl", "content_image_history.lpl",
            "content_video_history.lpl"
         };
         unsigned i;
         for (i = 0; i < sizeof(lpls) / sizeof(lpls[0]); i++)
         {
            snprintf(leftover, sizeof(leftover), "%s/playlists/builtin/%s",
                  dir, lpls[i]);
            remove(leftover);
         }
         snprintf(leftover, sizeof(leftover), "%s/playlists/builtin", dir);
         rmdir(leftover);
         snprintf(leftover, sizeof(leftover), "%s/playlists/harness.lpl", dir);
         remove(leftover);
         snprintf(leftover, sizeof(leftover), "%s/playlists", dir);
         rmdir(leftover);
      }
      /* the per-core save folder a content load makes */
      {
         unsigned k;
         for (k = 2; k <= 4; k++)
         {
            snprintf(leftover, sizeof(leftover),
                  "%s/content_load_harness/player%u", dir, k);
            rmdir(leftover);
            snprintf(leftover, sizeof(leftover), "%s/player%u", dir, k);
            rmdir(leftover);
         }
      }
      snprintf(leftover, sizeof(leftover), "%s/content_load_harness", dir);
      rmdir(leftover);
   }
   rmdir(dir);

   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   fprintf(stderr, "all lanes passed\n");
   return 0;
}
