/* Autoconfig connects and disconnects reported from another thread.
 *
 * Drives the shipping tasks/task_autodetect.c on the shipping task
 * queue, with the rest of RetroArch stubbed below.  A driver's own
 * thread (libusb's hotplug thread, the Wii's HID poll thread, the
 * video thread starting the input driver) reports pads.  Each report
 * is handed to the main thread and made there, in the order it was
 * reported, so the queue is searched where its answer is exact: the
 * same pad reported twice queues one connect.  task_queue_find() and
 * task_queue_push() are wrapped to see which thread calls them.  Run
 * on the unthreaded queue, then on the threaded one.
 *
 * Remaps sorted by gamepad are loaded again once the pad is known, after
 * the core was told its device types: it is told again if they changed.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <compat/strl.h>
#include <features/features_cpu.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <queues/task_queue.h>
#include <retro_dirent.h>
#include <streams/file_stream.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>

#include "command.h"
#include "configuration.h"
#include "input/input_driver.h"
#include "input/input_remapping.h"
#include "msg_hash.h"
#include "runloop.h"
#include "tasks/tasks_internal.h"
#include "verbosity.h"

#if defined(__linux__) && !defined(ANDROID)
bool linuxraw_joypad_is_xpad(unsigned port) { return false; }
#ifdef HAVE_UDEV
bool udev_joypad_is_xpad(unsigned port) { return false; }
#endif
#endif

#define LIMIT_US 2000000

static unsigned failures;

static void check(bool cond, const char *what)
{
   if (cond)
      printf("  [pass] %s\n", what);
   else
   {
      printf("  [FAIL] %s\n", what);
      failures++;
   }
   fflush(stdout);
}

/* --- the rest of RetroArch, stubbed ----------------------------------- */

/* Written by the autoconfig callbacks, on the main thread. */
static char port_names[MAX_INPUT_DEVICES][128];

const struct input_builtin_autoconf input_builtin_autoconfs[] = {{NULL, NULL, 0, 0, 0, INPUT_LAYOUT_NONE}};

uint32_t djb2_calculate(const char *str)
{
   uint32_t hash = 5381;

   for (; *str; str++)
      hash = ((hash << 5) + hash) + (unsigned char)*str;
   return hash;
}

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
void RARCH_DBG(const char *fmt, ...) { (void)fmt; }

static unsigned controller_inits;

bool command_event(enum event_command action, void *data)
{
   if (action == CMD_EVENT_CONTROLLER_INIT)
      controller_inits++;
   return false;
}
/* All zero: autoconfig off, so a connect scans no directory, and no
 * notification or pause. */
settings_t *config_get_ptr(void)
{
   static settings_t settings;
   return &settings;
}
runloop_state_t *runloop_state_get_ptr(void)
{
   static runloop_state_t state;
   return &state;
}
const char *msg_hash_to_str(enum msg_hash_enums msg) { return ""; }

/* A core is loaded.  The remap file sets the first port's device type
 * and the port the first user is mapped to. */
static bool     remap_found;
static unsigned remap_device;
static unsigned remap_port;

bool retroarch_ctl(enum rarch_ctl_state state, void *data) { return false; }
bool config_load_remap(const char *directory_input_remapping, void *data)
{
   settings_t *settings = config_get_ptr();

   if (!remap_found)
      return false;
   settings->uints.input_libretro_device[0] = remap_device;
   settings->uints.input_remap_ports[0]     = remap_port;
   return true;
}

void config_file_free(config_file_t *conf) { }
config_file_t *config_file_new(const char *path) { return NULL; }
config_file_t *config_file_new_alloc(void) { return NULL; }
config_file_t *config_file_new_from_string(char *text, const char *path) { return NULL; }
config_file_t *config_file_new_take_string(char *from_string, size_t s_len,
      const char *path)
{
   free(from_string);
   return NULL;
}
bool config_file_write(config_file_t *conf, const char *path, bool val)
{
   return false;
}
struct config_entry_list *config_get_entry(const config_file_t *conf,
      const char *key)
{
   return NULL;
}
struct config_entry_list *config_get_entry_len(const config_file_t *conf,
      const char *key, size_t key_len)
{
   return NULL;
}
bool config_get_float(config_file_t *conf, const char *entry, float *in)
{
   return false;
}
bool config_get_int(config_file_t *conf, const char *entry, int *in)
{
   return false;
}
void config_set_string(config_file_t *conf, const char *entry,
      const char *val) { }
RFILE *filestream_open(const char *path, unsigned mode, unsigned hints) { return NULL; }
int64_t filestream_get_size(RFILE *file) { return -1; }
int64_t filestream_read(RFILE *file, void *data, int64_t len) { return -1; }
int filestream_close(RFILE *file) { return 0; }
int64_t filestream_read_file(const char *path, void **buf, int64_t *len)
{
   return 0;
}

size_t fill_pathname_join(char *s, const char *dir, const char *path,
      size_t len)
{
   if (len)
      *s = '\0';
   return 0;
}
const char *path_basename_nocompression(const char *path) { return path; }
const char *path_get_extension(const char *path) { return ""; }
bool path_is_directory(const char *path) { return false; }
struct RDIR *retro_opendir(const char *name) { return NULL; }
int retro_readdir(struct RDIR *rdir) { return 0; }
const char *retro_dirent_get_name(struct RDIR *rdir) { return NULL; }
int retro_dirent_stat(struct RDIR *rdir, int64_t *size, int64_t *mtime)
{
   return -1;
}
void retro_closedir(struct RDIR *rdir) { }

void input_config_set_device_name(unsigned port, const char *name)
{
   strlcpy(port_names[port], name, sizeof(port_names[port]));
}
void input_config_clear_device_name(unsigned port)
{
   port_names[port][0] = '\0';
}
const char *input_config_get_device_name(unsigned port)
{
   return port_names[port];
}
retro_atomic_int_t input_binds_generation;
void input_binds_kept_invalidate(void) { }
void input_config_clear_device_config_name(unsigned port) { }
void input_config_clear_device_display_name(unsigned port) { }
void input_config_clear_device_joypad_driver(unsigned port) { }
void input_config_follow_shared_ports(const uint8_t *leader) { }
bool input_config_get_device_autoconfigured(unsigned port) { return false; }
const char *input_config_get_device_display_name(unsigned port) { return ""; }
const char *input_config_get_device_joypad_driver(unsigned port) { return ""; }
const char *input_config_get_device_phys(unsigned port) { return ""; }
uint16_t input_config_get_device_pid(unsigned port) { return 0; }
uint16_t input_config_get_device_vid(unsigned port) { return 0; }
bool input_config_parse_vid_pid(const char *s, unsigned long *vid,
      unsigned long *pid, const char **name) { return false; }
void input_config_plays_as_max_users_changed(uint8_t *again) { }
bool input_config_plays_as_place(unsigned slot,
      bool connect) { return false; }
void input_config_plays_as_release(unsigned slot) { }
void input_config_plays_as_reread(const uint8_t *before,
      uint8_t *again) { }
void input_config_reset_autoconfig_binds(unsigned port) { }
bool input_config_sanitize_joypad_indices(void) { return false; }
void input_config_set_autoconfig_binds(unsigned port, void *data) { }
void input_config_set_device_autoconfigured(unsigned port,
      bool autoconfigured) { }
void input_config_set_device_config_name(unsigned port, const char *name) { }
void input_config_set_device_deadzones(unsigned port, float stick,
      float trigger) { }
void input_config_set_device_display_name(unsigned port, const char *name) { }
void input_config_set_device_joypad_driver(unsigned port,
      const char *driver) { }
void input_config_set_device_phys(unsigned port, const char *phys) { }
void input_config_set_device_ident(unsigned port, uint32_t ident,
      const char *tag) { }
uint32_t input_config_get_device_ident(unsigned port) { return 0; }
const char *input_config_get_device_ident_tag(unsigned port) { return ""; }
void input_config_set_device_pid(unsigned port, uint16_t pid) { }
void input_config_set_device_vid(unsigned port, uint16_t vid) { }
unsigned input_config_shared_ports(uint8_t *leader) { return 0; }
void input_driver_deadzones_refresh(void) { }
bool input_driver_ports_runtime(void) { return false; }
void input_driver_ports_runtime_moved(void) { }
void input_driver_registry_connect(unsigned slot, const char *provider,
      const char *name, const char *phys, uint16_t vid, uint16_t pid) { }
void input_driver_registry_disconnect(unsigned slot) { }

/* --- which thread finds and pushes ------------------------------------ */

static retro_atomic_int_t finds_off_main;
static retro_atomic_int_t pushes_off_main;
static unsigned           pushes_on_main;

bool __real_task_queue_find(task_finder_data_t *find_data);
bool __real_task_queue_push(retro_task_t *task);

bool __wrap_task_queue_find(task_finder_data_t *find_data)
{
   if (!task_is_on_main_thread())
      retro_atomic_fetch_add_int(&finds_off_main, 1);
   return __real_task_queue_find(find_data);
}

bool __wrap_task_queue_push(retro_task_t *task)
{
   if (task_is_on_main_thread())
      pushes_on_main++;
   else
      retro_atomic_fetch_add_int(&pushes_off_main, 1);
   return __real_task_queue_push(task);
}

/* --- reports from a driver's thread ----------------------------------- */

typedef struct
{
   const char *name;
   unsigned    port;
   unsigned    vid;
   bool        connect;
} report_t;

static retro_atomic_int_t reports_taken;

/* Makes each report in the list, up to one without a name. */
static void report_all(void *data)
{
   const report_t *report = (const report_t*)data;
   int             taken  = 1;

   for (; report->name; report++)
   {
      bool ok = report->connect
         ? input_autoconfigure_connect(report->name, NULL, NULL, "hid",
               report->port, report->vid, 1)
         : input_autoconfigure_disconnect(report->port, report->name);
      if (!ok)
         taken = 0;
   }
   retro_atomic_store_release_int(&reports_taken, taken);
}

/* Whether every report returned true. */
static bool report_from_thread(const report_t *reports)
{
   sthread_t *th;

   retro_atomic_store_release_int(&reports_taken, -1);
   if (!(th = sthread_create(report_all, (void*)reports)))
      return false;
   sthread_join(th);
   return retro_atomic_load_acquire_int(&reports_taken) == 1;
}

/* Checks the queue until no connect or disconnect is pending. */
static bool settle(void)
{
   retro_time_t until = cpu_features_get_time_usec() + LIMIT_US;

   while (input_autoconfigure_pending())
   {
      if (cpu_features_get_time_usec() > until)
         return false;
      task_queue_check();
      retro_sleep(1);
   }
   task_queue_check();
   return true;
}

static void pushes_reset(void)
{
   pushes_on_main = 0;
   retro_atomic_store_release_int(&pushes_off_main, 0);
}

static void lanes(bool threaded)
{
   static const report_t pad_a[]   = {
      { "pad A", 0, 1, true }, { NULL, 0, 0, false } };
   static const report_t twice[]   = {
      { "pad A", 1, 1, true }, { "pad A", 1, 1, true },
      { NULL, 0, 0, false } };
   static const report_t swapped[] = {
      { "pad A", 2, 1, true }, { "pad A", 2, 1, false },
      { "pad B", 2, 2, true }, { NULL, 0, 0, false } };
   static const report_t gone[]    = {
      { "pad D", 4, 4, true }, { "pad D", 4, 4, false },
      { NULL, 0, 0, false } };
   static const report_t dropped[] = {
      { "pad E", 5, 5, true }, { NULL, 0, 0, false } };
   static char long_a[130], long_b[130];
   static const report_t long_names[] = {
      { long_a, 1, 1, true }, { long_b, 1, 1, true },
      { long_b, 1, 1, true }, { NULL, 0, 0, false } };
   bool reported;

   printf("reports from another thread, %s queue\n",
         threaded ? "threaded" : "unthreaded");
   memset(port_names, 0, sizeof(port_names));
   retro_atomic_store_release_int(&finds_off_main, 0);
   task_queue_init(threaded, NULL);

   check(report_from_thread(pad_a),
         "a connect from another thread returns true at once");
   check(input_autoconfigure_pending(),
         "it is pending until the main thread has made it");
   check(settle() && !strcmp(port_names[0], "pad A"),
         "the main thread makes it");

   pushes_reset();
   check(report_from_thread(twice) && settle()
         && !strcmp(port_names[1], "pad A"),
         "the same pad reported twice is connected");
   check(     retro_atomic_load_acquire_int(&pushes_off_main) == 2
         && pushes_on_main == 1,
         "and queues one connect, on the main thread");

   memset(long_a, 'x', sizeof(long_a) - 1);
   memcpy(long_b, long_a, sizeof(long_a));
   long_b[127] = 'y';
   pushes_reset();
   reported = report_from_thread(long_names);
   memset(long_a, 0, sizeof(long_a));
   memset(long_b, 0, sizeof(long_b));
   check(reported && settle() && pushes_on_main == 2
         && strlen(port_names[1]) == 127 && strspn(port_names[1], "x") == 127,
         "full names distinguish connects and suppress a repeat after truncation");

   check(report_from_thread(swapped) && settle()
         && !strcmp(port_names[2], "pad B"),
         "a connect, a disconnect and a connect on one port end with the last");
   check(report_from_thread(gone) && settle() && !*port_names[4],
         "a connect then a disconnect on one port leave it empty");

   reported = report_from_thread(dropped);
   task_queue_reset();
   check(reported && settle() && !*port_names[5],
         "a request cancelled before the main thread makes it is dropped");

   pushes_reset();
   check(input_autoconfigure_connect("pad C", NULL, NULL, "hid", 3, 3, 1)
         && pushes_on_main == 1
         && !retro_atomic_load_acquire_int(&pushes_off_main),
         "a connect on the main thread is queued at once, as before");
   check(settle() && !strcmp(port_names[3], "pad C"), "and is made");

   check(!retro_atomic_load_acquire_int(&finds_off_main),
         "no find runs off the main thread");
   task_queue_deinit();
}

/* How often the core is told its device types when a pad connects. */
static unsigned inits_on_connect(const char *name)
{
   controller_inits = 0;
   if (     !input_autoconfigure_connect(name, NULL, NULL, "hid", 0, 1, 1)
         || !settle())
      return ~0U;
   return controller_inits;
}

static void sorted_remaps(void)
{
   settings_t *settings = config_get_ptr();

   printf("remaps sorted by gamepad\n");
   task_queue_init(false, NULL);
   settings->bools.auto_remaps_enable                    = true;
   settings->bools.input_remap_sort_by_controller_enable = true;

   remap_found  = false;
   check(inits_on_connect("pad A") == 0,
         "without a remap for the pad the core is not told again");
   remap_found  = true;
   remap_device = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 1);
   check(inits_on_connect("pad B") == 1,
         "a remap that changes the device type is handed to the core");
   check(inits_on_connect("pad C") == 0,
         "a remap that changes nothing is not");
   remap_port   = 1;
   check(inits_on_connect("pad D") == 1,
         "a remap that changes the port mapping is handed to the core");

   settings->bools.input_remap_sort_by_controller_enable = false;
   remap_port   = 0;
   check(inits_on_connect("pad E") == 0,
         "no remap is loaded when they are not sorted by gamepad");
   task_queue_deinit();
}

int main(void)
{
   lanes(false);
   lanes(true);
   sorted_remaps();

   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("autoconfig reports from other threads are made on the main thread,\n"
         "and the core is told of a remap found for the pad\n");
   return 0;
}
