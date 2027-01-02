/* Include the shipping loop to exercise its private deferred dispatcher. */
#define runloop_msg_queue_push auto_state_msg_queue_push
#include "../../../runloop.c"
#undef runloop_msg_queue_push
#include <assert.h>
#include <limits.h>
#include "../../../runtime_file.h"

static settings_t test_settings;
static video_driver_state_t test_video;
static unsigned runs, size_checks, loads, settings_checks, path_checks;
static unsigned initialize_after;
static bool rolling;
static bool runtime_present;
static unsigned runtime_slot;
static runtime_log_t saved_runtime;
static unsigned runtime_saves, runtime_adds, runtime_dates;
static bool runtime_open_fail, runtime_write_fail;
static unsigned file_count;
static char files[32][256];
static retro_task_callback_t save_done;
static void *save_userdata;
static char saved_path[256];
static char loaded_path[256];
static bool accept_save = true;
static bool accept_ram_save = true;
static const char *delete_failure;
static const char *pending_path;
static unsigned rolling_failures;

#define CHECK_ROLLING(condition) do { \
   if (!(condition)) { \
      fprintf(stderr, "rolling line %d: %s\n", __LINE__, #condition); \
      rolling_failures++; \
   } \
} while (0)

static bool has_file(const char *path)
{
   unsigned i;
   for (i = 0; i < file_count; i++)
      if (!strcmp(files[i], path))
         return true;
   return false;
}

static void add_file(const char *path)
{
   assert(file_count < 32);
   if (!has_file(path))
      strlcpy(files[file_count++], path, sizeof(files[0]));
}
#ifdef HAVE_NETWORKING
static bool allow_frame = true;
bool netplay_driver_ctl(enum rarch_netplay_ctl_state state, void *data)
{
   (void)data;
   return state == RARCH_NETPLAY_CTL_PRE_FRAME ? allow_frame : false;
}
#endif
#ifdef HAVE_CHEEVOS
static bool hardcore;
bool rcheevos_hardcore_active(void) { return hardcore; }
void rcheevos_pause_hardcore(void) { hardcore = false; }
#endif

settings_t *config_get_ptr(void)
{
   settings_checks++;
   return &test_settings;
}

video_driver_state_t *video_state_get_ptr(void) { return &test_video; }
void input_driver_poll(void) {}
void input_driver_poll_between_frames(void (*poll)(void)) { poll(); }
void video_driver_cached_frame(void) {}
void audio_driver_frame_end(void) {}
void recording_start_frame(void) {}
void audio_driver_publish_runloop(void) {}
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_DBG(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
bool verbosity_is_enabled(void) { return false; }
bool core_info_current_supports_savestate(void) { return true; }

static void mock_run(void) { runs++; }
static size_t mock_size(void)
{
   size_checks++;
   return runs >= initialize_after ? 16 : 0;
}

bool content_load_state(const char *path, bool load_to_backup, bool autoload)
{
   if (rolling)
   {
      strlcpy(loaded_path, path, sizeof(loaded_path));
      return has_file(path);
   }
   assert(strcmp(path, "test.auto") == 0);
   assert(!load_to_backup && autoload);
   loads++;
   return true;
}

bool path_is_valid(const char *path)
{
   if (rolling)
      return !strcmp(path, "test.lrtl") ? runtime_present : has_file(path);
   assert(strcmp(path, "test.auto") == 0);
   path_checks++;
   return true;
}

/* The share the auto state is on gives no answer */
static bool silent_share;
static const char *silent_path;
static unsigned presence_calls;
static unsigned ram_calls;
bool path_is_quiet(const char *path)
{
   (void)path;
   return false;
}
bool path_is_unanswered(const char *path)
{
   (void)path;
   return false;
}
int path_presence(const char *path)
{
   presence_calls++;
   return silent_share || (silent_path && !strcmp(silent_path, path))
         ? -1 : path_is_valid(path);
}

/* The state scan reads the same fixture entry by entry. */
struct RDIR { unsigned next; };
static struct RDIR dirent_cursor;
/* A listing that breaks off: this many entries at its end are missed */
static unsigned missed_entries;
struct RDIR *retro_opendir_include_hidden(const char *path, bool hidden)
{
   (void)path;
   (void)hidden;
   dirent_cursor.next = 0;
   return silent_share ? NULL : &dirent_cursor;
}
bool retro_dirent_error(struct RDIR *rdir) { (void)rdir; return false; }
int retro_readdir(struct RDIR *rdir)
{
   return rdir->next++ < file_count - missed_entries;
}
const char *retro_dirent_get_name(struct RDIR *rdir)
{
   return path_basename(files[rdir->next - 1]);
}
bool retro_dirent_is_dir(struct RDIR *rdir, const char *unused)
{
   (void)rdir;
   (void)unused;
   return false;
}
void retro_closedir(struct RDIR *rdir) { (void)rdir; }


int filestream_delete(const char *path)
{
   unsigned i;
   if (delete_failure && !strcmp(delete_failure, path))
      return -1;
   for (i = 0; i < file_count; i++)
      if (!strcmp(files[i], path))
      {
         memmove(files[i], files[i + 1],
               (file_count - i - 1) * sizeof(files[0]));
         file_count--;
         return 0;
      }
   return -1;
}

bool content_save_state_notify(const char *path, bool disk,
      retro_task_callback_t cb, void *userdata)
{
   assert(disk && !save_done);
   if (!accept_save)
      return false;
   strlcpy(saved_path, path, sizeof(saved_path));
   save_done = cb;
   save_userdata = userdata;
   return true;
}

bool content_save_state(const char *path, bool disk)
{
   return content_save_state_notify(path, disk, NULL, NULL);
}
bool content_save_state_to_ram(void)
{
   ram_calls++;
   return accept_ram_save;
}
static const char *kept_state;
bool content_state_is_kept(const char *path, bool *aside)
{
   *aside = false;
   return kept_state && !strcmp(path, kept_state);
}
void content_send_kept_states(const char *name) { (void)name; }
bool content_state_file_in_use(const char *path)
{
   return pending_path && !strcmp(pending_path, path);
}
bool content_load_state_from_ram(void) { return true; }
bool content_undo_load_state(void) { return false; }
bool content_undo_save_state(void) { return false; }
bool content_undo_load_buf_is_empty(void) { return true; }
bool content_undo_save_buf_is_empty(void) { return true; }
bool content_undo_save_disabled(void) { return false; }

retro_time_t cpu_features_get_time_usec(void) { return 1000000; }
const char *path_get(enum rarch_path_type type)
{
   return type == RARCH_PATH_CONTENT ? "test.gba" : "testcore.so";
}
runtime_log_t *runtime_log_init(const char *content, const char *core,
      const char *runtime, const char *playlist, bool per_core)
{
   runtime_log_t *log = (runtime_log_t*)calloc(1, sizeof(*log));
   (void)content;
   (void)core;
   (void)runtime;
   (void)playlist;
   (void)per_core;
   assert(log);
   if (runtime_open_fail)
   {
      free(log);
      return NULL;
   }
   *log = saved_runtime;
   log->state_slot = runtime_slot;
   strcpy(log->path, "test.lrtl");
   return log;
}

void runtime_log_save(runtime_log_t *log)
{
   runtime_saves++;
   if (!runtime_write_fail)
   {
      saved_runtime = *log;
      runtime_slot = log->state_slot;
      runtime_present = true;
   }
}

void runtime_log_add_runtime_usec(runtime_log_t *log, retro_time_t usec)
{ (void)log; (void)usec; runtime_adds++; }
void runtime_log_set_last_played_now(runtime_log_t *log)
{ (void)log; runtime_dates++; }

void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned priority, unsigned duration, bool flush,
      char *title, enum message_queue_icon icon,
      enum message_queue_category category)
{
   (void)msg; (void)len; (void)priority; (void)duration;
   (void)flush; (void)title; (void)icon; (void)category;
}

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   (void)msg;
   return "test";
}

/* A session of three, and a save dir configured elsewhere */
#define T "console_save_paths_tmp"
/* core_session.h reads the count itself */
#define session_pending core_session_count
static const char *session_roms[] = {
   T "/roms/FireRed.gba", T "/roms/pack.zip#LeafGreen.gba", T "/other/b.gba"
};
static char configured_save_dir[] = T "/other";
static char other_dir[1];
static unsigned console_failures;

#define CHECK_CONSOLE(condition, msg) do { \
   if (!(condition)) { \
      fprintf(stderr, "console paths line %d: %s\n", __LINE__, msg); \
      console_failures++; \
   } \
} while (0)

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC)
unsigned core_session_count;
#endif
const char *core_session_rom(unsigned console)
{
   return console < session_pending ? session_roms[console] : NULL;
}
/* no console comes up here */
bool core_session_up(void) { return false; }
bool core_session_poll(void) { return false; }
void core_session_run(void) {}
/* a build without HAVE_LINK: the marks no lane reads, no link */
void core_session_console_enter(unsigned console) { (void)console; }
void core_session_console_leave(unsigned console) { (void)console; }
void core_session_console_moved(unsigned console) { (void)console; }
void core_session_console_gone(unsigned console) { (void)console; }
bool core_session_link_interface(unsigned console, void *data)
{
   (void)console;
   (void)data;
   return false;
}
void video_driver_session_present(void) {}

char *dir_get_ptr(enum rarch_dir_type type)
{
   return type == RARCH_DIR_SAVEFILE ? configured_save_dir : other_dir;
}
void dir_set(enum rarch_dir_type type, const char *path)
{
   (void)type;
   (void)path;
}

/* file_path_io.c's, which would bring a second path_is_valid */
bool path_is_directory(const char *path)
{
   return (retro_vfs_stat_impl(path, NULL) & RETRO_VFS_STAT_IS_DIRECTORY) != 0;
}

bool path_mkdir(const char *dir)
{
   char parent[PATH_MAX_LENGTH];
   if (!*dir || path_is_directory(dir))
      return *dir != '\0';
   strlcpy(parent, dir, sizeof(parent));
   path_parent_dir(parent, strlen(parent));
   if (*parent && !path_mkdir(parent))
      return false;
   return retro_vfs_mkdir_impl(dir) == 0 || path_is_directory(dir);
}

/* file_path_io.c's too */
char *path_resolve_realpath_weak(char *s, size_t len)
{
   return (s && retro_vfs_resolve_path_impl(s, len) == 0) ? s : NULL;
}

static void reset(unsigned frames, bool quirk)
{
   rolling = false;
   memset(&runloop_state, 0, sizeof(runloop_state));
   memset(&test_settings, 0, sizeof(test_settings));
   memset(&test_video, 0, sizeof(test_video));
   test_settings.bools.savestate_auto_load = true;
   runloop_state.current_core.flags = RETRO_CORE_FLAG_GAME_LOADED;
   runloop_state.current_core.retro_run = mock_run;
   runloop_state.current_core.retro_serialize_size = mock_size;
   runloop_state.current_core.serialization_quirks_v = quirk
      ? RETRO_SERIALIZATION_QUIRK_MUST_INITIALIZE : 0;
   strcpy(runloop_state.name.savestate, "test");
   runs = size_checks = loads = settings_checks = path_checks = 0;
   initialize_after = frames;
}

static void rolling_reset(void)
{
   reset(0, false);
   rolling = true;
   file_count = 0;
   save_done = NULL;
   save_userdata = NULL;
   saved_path[0] = loaded_path[0] = '\0';
   accept_save = true;
   accept_ram_save = true;
   delete_failure = NULL;
   runtime_present = true;
   runtime_slot = 9;
   memset(&saved_runtime, 0, sizeof(saved_runtime));
   runtime_saves = runtime_adds = runtime_dates = 0;
   runtime_open_fail = runtime_write_fail = false;
   strcpy(runloop_state.name.savestate, "test.state");
   runloop_state.entry_state_slot = -1;
   test_settings.bools.savestate_auto_index = true;
   test_settings.bools.content_runtime_log = true;
   test_settings.uints.savestate_max_keep = 10;
}

static void add_slot(unsigned slot)
{
   char path[256];
   runloop_get_savestate_path(path, sizeof(path), (int)slot);
   add_file(path);
}

static void fill_ring(void)
{
   unsigned i;
   for (i = 0; i < 10; i++)
      add_slot(i);
}

static void finish_save(bool success)
{
   retro_task_callback_t cb = save_done;
   void *userdata = save_userdata;
   save_done = NULL;
   save_userdata = NULL;
   if (success)
      add_file(saved_path);
   if (cb)
      cb(NULL, saved_path, userdata, success ? NULL : "write failed");
}

static void test_suspend_slot(void)
{
   unsigned aggregate;
   for (aggregate = 0; aggregate < 2; aggregate++)
   {
      rolling_reset();
      test_settings.uints.savestate_max_keep = 3;
      test_settings.bools.content_runtime_log = aggregate == 0;
      test_settings.bools.content_runtime_log_aggregate = aggregate != 0;
      add_slot(0);
      add_slot(2);
      add_slot(3);
      runtime_slot = 2;
      saved_runtime.play_count = 12;
      saved_runtime.runtime.hours = 4;
      saved_runtime.last_played.year = 2026;
      runloop_state.core_runtime_usec = 2000000;
      strcpy(runloop_state.runtime_content_path, "test.gba");
      strcpy(runloop_state.runtime_core_path, "testcore.so");
      test_settings.ints.state_slot = 0;
      runtime_write_fail = true;
      runloop_runtime_log_save_state_slot(&runloop_state, &test_settings);
      CHECK_ROLLING(runtime_slot == 2 && runloop_state.core_runtime_usec == 2000000);
      runtime_write_fail = false;
      runloop_runtime_log_save_state_slot(&runloop_state, &test_settings);
      runloop_runtime_log_save_state_slot(&runloop_state, &test_settings);
      CHECK_ROLLING(runtime_slot == 0 && saved_runtime.play_count == 12);
      CHECK_ROLLING(saved_runtime.runtime.hours == 4 && saved_runtime.last_played.year == 2026);
      CHECK_ROLLING(runtime_adds == 0 && runtime_dates == 0);
      CHECK_ROLLING(runloop_state.core_runtime_usec == 2000000);
      CHECK_ROLLING(!strcmp(runloop_state.runtime_content_path, "test.gba"));
      test_settings.ints.state_slot = -1;
      command_event_set_savestate_auto_index(&test_settings);
      CHECK_ROLLING(test_settings.ints.state_slot == 0);
      runloop_runtime_log_init(&runloop_state);
      CHECK_ROLLING(test_settings.ints.state_slot == 0);
      CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
      CHECK_ROLLING(!strcmp(loaded_path, "test.state"));
      /* A deliberate older selection is still remembered. */
      test_settings.ints.state_slot = 2;
      runloop_runtime_log_save_state_slot(&runloop_state, &test_settings);
      test_settings.ints.state_slot = 0;
      runloop_runtime_log_init(&runloop_state);
      CHECK_ROLLING(test_settings.ints.state_slot == 2);
   }
   rolling_reset();
   test_settings.bools.content_runtime_log = false;
   runloop_runtime_log_save_state_slot(&runloop_state, &test_settings);
   CHECK_ROLLING(runtime_saves == 0);
   test_settings.bools.content_runtime_log = true;
   runtime_open_fail = true;
   runloop_runtime_log_save_state_slot(&runloop_state, &test_settings);
   CHECK_ROLLING(runtime_saves == 0);
   runtime_open_fail = false;
}

/* States on a share that was away, or broke off, when its folder was
 * listed: the auto index takes none of their slots, or says that it does
 * not know. */
static void test_auto_index_on_share(void)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      rolling_reset();
      strcpy(runloop_state.name.savestate, "smb://host/share/test.state");
      test_settings.uints.savestate_max_keep = i ? 3 : 0;
      add_slot(0);
      add_slot(1);

      silent_share = true;
      command_event_set_savestate_auto_index(&test_settings);
      CHECK_ROLLING(test_settings.ints.state_slot == 0);
      CHECK_ROLLING(command_event_advance_savestate_auto_index(&test_settings));
      CHECK_ROLLING(test_settings.ints.state_slot == 1
            && runloop_state.state_slot_unsure);
      test_settings.ints.state_slot    = 0;
      runloop_state.state_slot_unsure  = false;
      silent_share = false;
      CHECK_ROLLING(command_event_advance_savestate_auto_index(&test_settings));
      CHECK_ROLLING(test_settings.ints.state_slot == 2);

      missed_entries = 1;
      command_event_set_savestate_auto_index(&test_settings);
      CHECK_ROLLING(test_settings.ints.state_slot == 0);
      CHECK_ROLLING(!command_event_advance_savestate_auto_index(&test_settings));
      missed_entries = 0;
      CHECK_ROLLING(command_event_advance_savestate_auto_index(&test_settings));
      CHECK_ROLLING(test_settings.ints.state_slot == 2);
   }

   /* A save that did not get written, the disk being full: the slot
    * goes back to the last state there is, over two of them as well */
   for (i = 0; i < 2; i++)
   {
      retro_task_callback_t first;
      void *first_data;
      rolling_reset();
      test_settings.uints.savestate_max_keep = i ? 3 : 0;
      add_slot(0);
      add_slot(1);
      test_settings.ints.state_slot = 1;
      CHECK_ROLLING(command_event_save_state(CMD_EVENT_SAVE_STATE, &test_settings));
      CHECK_ROLLING(test_settings.ints.state_slot == 2);
      first       = save_done;
      first_data  = save_userdata;
      save_done   = NULL;
      first(NULL, saved_path, first_data, "full");
      CHECK_ROLLING(test_settings.ints.state_slot == 1);

      CHECK_ROLLING(command_event_save_state(CMD_EVENT_SAVE_STATE, &test_settings));
      first       = save_done;
      first_data  = save_userdata;
      save_done   = NULL;
      CHECK_ROLLING(command_event_save_state(CMD_EVENT_SAVE_STATE, &test_settings));
      CHECK_ROLLING(test_settings.ints.state_slot == 3);
      first(NULL, saved_path, first_data, "full");
      CHECK_ROLLING(test_settings.ints.state_slot == 3);
      first       = save_done;
      first_data  = save_userdata;
      save_done   = NULL;
      first(NULL, saved_path, first_data, "full");
      CHECK_ROLLING(test_settings.ints.state_slot == 1);
      CHECK_ROLLING(file_count == 2);
   }

   /* Every slot of the range taken, as it should be: the oldest goes */
   rolling_reset();
   strcpy(runloop_state.name.savestate, "smb://host/share/test.state");
   test_settings.uints.savestate_max_keep = 3;
   add_slot(0);
   add_slot(1);
   add_slot(2);
   add_slot(3);
   test_settings.ints.state_slot = 3;
   CHECK_ROLLING(command_event_advance_savestate_auto_index(&test_settings));
   CHECK_ROLLING(test_settings.ints.state_slot == 0);

   rolling_reset();
   strcpy(runloop_state.name.savestate, "smb://host/share/test.state");
   add_slot(1);
   add_slot(2);
   test_settings.ints.state_slot = 0;
   silent_path = "smb://host/share/test.state3";
   presence_calls = 0;
   CHECK_ROLLING(command_event_save_state(CMD_EVENT_SAVE_STATE, &test_settings));
   CHECK_ROLLING(presence_calls == 2 && save_done
         && runloop_state.state_slot_unsure);
   CHECK_ROLLING(test_settings.ints.state_slot == 3);
   silent_path = NULL;
   /* It is kept, and has the slot: the next one goes elsewhere */
   {
      retro_task_callback_t first = save_done;
      save_done  = NULL;
      kept_state = "smb://host/share/test.state3";
      first(NULL, saved_path, save_userdata, "kept");
      CHECK_ROLLING(test_settings.ints.state_slot == 3);
      test_settings.ints.state_slot = 0;
      CHECK_ROLLING(command_event_advance_savestate_auto_index(&test_settings));
      CHECK_ROLLING(test_settings.ints.state_slot == 4);
      kept_state = NULL;
   }

   rolling_reset();
   strcpy(runloop_state.name.savestate, "smb://host/share/test.state");
   test_settings.ints.state_slot = 0;
   silent_share = true;
   presence_calls = 0;
   ram_calls = 0;
   CHECK_ROLLING(command_event_save_state(CMD_EVENT_SAVE_STATE_TO_RAM,
         &test_settings));
   CHECK_ROLLING(presence_calls == 0 && ram_calls == 1);
   CHECK_ROLLING(test_settings.ints.state_slot == 0);
   silent_share = false;
   CHECK_ROLLING(command_event_save_state(CMD_EVENT_SAVE_STATE_TO_RAM,
         &test_settings));
   CHECK_ROLLING(presence_calls == 0 && ram_calls == 2);
   CHECK_ROLLING(test_settings.ints.state_slot == 0);
}

static void test_rolling_states(void)
{
   unsigned i;
   test_auto_index_on_share();
   rolling_reset();
   for (i = 0; i <= 10; i++)
      if (i != 9)
         add_slot(i);
   command_event_set_savestate_auto_index(&test_settings);
   runloop_runtime_log_init(&runloop_state);
   CHECK_ROLLING(test_settings.ints.state_slot == 8);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
   CHECK_ROLLING(!strcmp(loaded_path, "test.state8"));

   runtime_slot = 3;
   runloop_runtime_log_init(&runloop_state);
   CHECK_ROLLING(test_settings.ints.state_slot == 3);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
   CHECK_ROLLING(!strcmp(loaded_path, "test.state3"));
   runtime_slot = 0;
   runloop_runtime_log_init(&runloop_state);
   CHECK_ROLLING(test_settings.ints.state_slot == 0);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
   CHECK_ROLLING(!strcmp(loaded_path, "test.state"));

   runloop_state.entry_state_slot = 8;
   test_settings.ints.state_slot = 8;
   runtime_slot = 3;
   runloop_runtime_log_init(&runloop_state);
   CHECK_ROLLING(test_settings.ints.state_slot == 8);
   runloop_state.entry_state_slot = -1;
   test_settings.bools.savestate_auto_index = false;
   runtime_slot = 9;
   runloop_runtime_log_init(&runloop_state);
   CHECK_ROLLING(test_settings.ints.state_slot == 9);

   rolling_reset();
   for (i = 1; i <= 9; i++)
      add_slot(i);
   command_event_set_savestate_auto_index(&test_settings);
   CHECK_ROLLING(test_settings.ints.state_slot == 9);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
   CHECK_ROLLING(!strcmp(loaded_path, "test.state9"));

   rolling_reset();
   add_slot(3);
   add_slot(6);
   add_file("test.stateExtra.state8");
   add_file("test.statejunk7");
   add_file("test.state2147483648");
   add_file("test.state01");
   add_file("test.state0");
   add_file("test.state.tmp");
   add_file("test.state.auto");
   command_event_set_savestate_auto_index(&test_settings);
   CHECK_ROLLING(test_settings.ints.state_slot == 6);

   rolling_reset();
   test_settings.uints.savestate_max_keep = 0;
   add_slot(3);
   add_slot(12);
   command_event_set_savestate_auto_index(&test_settings);
   CHECK_ROLLING(test_settings.ints.state_slot == 12);
   runtime_slot = 9;
   runloop_runtime_log_init(&runloop_state);
   CHECK_ROLLING(test_settings.ints.state_slot == 12);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
   CHECK_ROLLING(!strcmp(loaded_path, "test.state12"));
   test_settings.ints.state_slot = INT_MAX;
   CHECK_ROLLING(command_event_get_next_savestate_auto_index(&test_settings) == 0);
   test_settings.ints.state_slot = -1;
   CHECK_ROLLING(command_event_get_next_savestate_auto_index(&test_settings) == 0);

   rolling_reset();
   memset(runloop_state.name.savestate, 'g', 150);
   strcpy(runloop_state.name.savestate + 150, ".state");
   add_slot(3);
   command_event_set_savestate_auto_index(&test_settings);
   CHECK_ROLLING(test_settings.ints.state_slot == 3);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
   CHECK_ROLLING(has_file(loaded_path));

   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   CHECK_ROLLING(has_file("test.state") && file_count == 10);
   test_settings.ints.state_slot = 4;
   finish_save(true);
   CHECK_ROLLING(!has_file("test.state") && has_file("test.state10"));
   CHECK_ROLLING(file_count == 10 && test_settings.ints.state_slot == 4);

   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(false);
   CHECK_ROLLING(has_file("test.state") && file_count == 10);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(true);
   CHECK_ROLLING(!has_file("test.state") && has_file("test.state10"));
   CHECK_ROLLING(file_count == 10);

   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 9;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(true);
   CHECK_ROLLING(has_file("test.state") && file_count == 10);
   command_event_set_savestate_auto_index(&test_settings);
   CHECK_ROLLING(test_settings.ints.state_slot == 9);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE_TO_RAM));
   CHECK_ROLLING(has_file("test.state") && file_count == 10);
   accept_ram_save = false;
   CHECK_ROLLING(!command_event_main_state(CMD_EVENT_SAVE_STATE_TO_RAM));
   CHECK_ROLLING(test_settings.ints.state_slot == 9);
   CHECK_ROLLING(has_file("test.state") && file_count == 10);
   accept_ram_save = true;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE_TO_RAM));
   CHECK_ROLLING(test_settings.ints.state_slot == 9 && file_count == 10);
   accept_save = false;
   CHECK_ROLLING(!command_event_main_state(CMD_EVENT_SAVE_STATE));
   CHECK_ROLLING(has_file("test.state") && file_count == 10);
   rolling_reset();
   fill_ring();
   add_file("test.state.png");
   delete_failure = "test.state";
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(true);
   CHECK_ROLLING(has_file("test.state") && has_file("test.state.png"));
   CHECK_ROLLING(has_file("test.state10"));
   delete_failure = NULL;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(true);
   CHECK_ROLLING(!has_file("test.state") && !has_file("test.state.png"));
   CHECK_ROLLING(file_count == 10);
   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   pending_path = "test.state";
   finish_save(true);
   CHECK_ROLLING(has_file("test.state") && file_count == 11);
   test_settings.ints.state_slot = 0;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
   pending_path = NULL;
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(true);
   CHECK_ROLLING(!has_file("test.state") && file_count == 10);
   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   strcpy(runloop_state.name.savestate, "other.state");
   test_settings.uints.savestate_max_keep = 100;
   test_settings.ints.state_slot = 2;
   add_slot(0);
   add_slot(1);
   finish_save(true);
   CHECK_ROLLING(!has_file("test.state") && has_file("test.state10"));
   CHECK_ROLLING(has_file("other.state") && has_file("other.state1"));
   CHECK_ROLLING(test_settings.ints.state_slot == 2);
   CHECK_ROLLING(test_settings.uints.savestate_max_keep == 100);
   test_settings.uints.savestate_max_keep = 2;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(true);
   CHECK_ROLLING(!has_file("other.state") && has_file("other.state2"));
   CHECK_ROLLING(has_file("test.state10"));
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
   CHECK_ROLLING(!strcmp(loaded_path, "other.state2"));
   rolling = false;
}

static void console_paths_clean(void)
{
   static const char *const dirs[] = {
      T "/saves/player2", T "/saves/player3",
      T "/saves/roms/Harness/player2", T "/saves/roms/Harness",
      T "/saves/roms", T "/saves", T "/roms/player2", T "/roms/player3",
      T "/roms", T "/other/player2", T "/other/player3", T "/other", T
   };
   unsigned i;
   for (i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
      retro_vfs_file_remove_impl(dirs[i]);
}

static void test_console_save_paths(void)
{
   static char abs_saves[PATH_MAX_LENGTH];
   static runloop_console_save_t out_storage;
   static content_file_info_t extracted_entry;
   static struct retro_game_info extracted_info;
   static content_file_list_t extracted;
   runloop_console_save_t *out = &out_storage;
   unsigned k;

   console_paths_clean();
   reset(0, false);
   runloop_state.system.info.library_name = "Harness";
   session_pending = 3;

   CHECK_CONSOLE(runloop_path_console_save(1, T "/roms/LeafGreen.gba",
            T "/saves", false, false, out)
         && !strcmp(out->savefile, T "/saves/LeafGreen.srm")
         && !strcmp(out->savefile_dir, T "/saves/player2")
         && path_is_directory(T "/saves/player2")
         && !strcmp(out->save_root, T "/saves"),
         "console paths: a single game's names");
   strcpy(runloop_state.name.savefile, T "/saves/FireRed.srm");
   CHECK_CONSOLE(runloop_path_console_save(2, T "/roms/firered.gba",
            T "/saves", false, false, out)
         && !strcmp(out->savefile, T "/saves/firered (P3).srm"),
         "console paths: a clash got no suffix");
   /* dir_get_ptr(RARCH_DIR_SAVEFILE) is T "/other" throughout */
   CHECK_CONSOLE(!strncmp(out->savefile, T "/saves/", strlen(T "/saves/")),
         "console paths: the configured save dir was read");
   CHECK_CONSOLE(runloop_path_console_save(1, T "/roms/LeafGreen.gba",
            T "/saves", true, true, out)
         && !strcmp(out->savefile, T "/saves/roms/Harness/LeafGreen.srm"),
         "console paths: sorting");
   /* One file given relative and absolute, or through "./" */
   strcpy(abs_saves, T "/saves");
   CHECK_CONSOLE(path_resolve_realpath_weak(abs_saves, sizeof(abs_saves))
         && path_is_absolute(abs_saves),
         "console paths: the save folder has no absolute form");
   strcpy(runloop_state.name.savefile, T "/saves/Emerald.srm");
   CHECK_CONSOLE(runloop_path_console_save(1, T "/roms/Emerald.gba",
            abs_saves, false, false, out)
         && string_is_equal(path_basename(out->savefile), "Emerald (P2).srm"),
         "console paths: one ROM given relative and absolute got no suffix");
   strcpy(runloop_state.name.savefile, "./" T "/saves/Emerald.srm");
   CHECK_CONSOLE(runloop_path_console_save(1, T "/roms/Emerald.gba",
            T "/saves", false, false, out)
         && !strcmp(out->savefile, T "/saves/Emerald (P2).srm"),
         "console paths: one ROM given with and without ./ got no suffix");

   /* Console 1's member as the load extracted it */
   extracted_entry.full_path    = (char*)T "/tmp/extract/LeafGreen.gba";
   extracted_info.path          = T "/tmp/extract/LeafGreen.gba";
   extracted.entries            = &extracted_entry;
   extracted.game_info          = &extracted_info;
   extracted.size               = 1;
   runloop_state.consoles[1].content = &extracted;
   strcpy(runloop_state.runtime_content_path_basename, T "/roms/FireRed");
   test_settings.bools.savefiles_in_content_dir = true;
   runloop_path_set_redirect(&test_settings, T "/other", T "/states");
   CHECK_CONSOLE(   runloop_state.consoles[1].savefile
         && runloop_state.consoles[2].savefile
         && !strcmp(runloop_state.consoles[1].savefile, T "/roms/LeafGreen.srm")
         && !strcmp(runloop_state.consoles[2].savefile, T "/other/b.srm"),
         "console paths: not beside each console's own ROM, the archive's folder for a member");

   for (k = 1; k < 3; k++)
   {
      free(runloop_state.consoles[k].savefile);
      free(runloop_state.consoles[k].savefile_dir);
   }
   reset(0, false);
   session_pending = 0;
   console_paths_clean();
}

/* The game waits for its drive: what runloop_content_drive() starts, with
 * the queue run by hand */
static retro_task_t *drive_task;
static int  drive_tasks;
static bool drive_on_main;
static bool drive_netplay;

retro_task_t *task_init(void)
{
   return (retro_task_t*)calloc(1, sizeof(retro_task_t));
}

bool task_queue_push(retro_task_t *task)
{
   drive_task = task;
   drive_tasks++;
   return true;
}

void task_set_flags(retro_task_t *task, uint8_t flags, bool set)
{
   if (set)
      task->flags |= flags;
   else
      task->flags &= ~flags;
}

uint8_t task_get_flags(retro_task_t *task) { return task->flags; }
bool task_is_on_main_thread(void)          { return drive_on_main; }
void task_queue_park(retro_task_t *task, retro_time_t usec) { task->park = usec; }

bool command_event(enum event_command action, void *data)
{
   (void)data;
   if (action == CMD_EVENT_PAUSE && !drive_netplay)
      runloop_state.flags |=  RUNLOOP_FLAG_PAUSED;
   else if (action == CMD_EVENT_UNPAUSE)
      runloop_state.flags &= ~RUNLOOP_FLAG_PAUSED;
   return true;
}

/* One pass; whether the task is finished by it */
static bool drive_pass(void)
{
   retro_task_t *task = drive_task;
   task->handler(task);
   if (!(task->flags & RETRO_TASK_FLG_FINISHED))
      return false;
   drive_task = NULL;
   task->callback(task, NULL, NULL, NULL);
   task->cleanup(task);
   free(task);
   return true;
}

static void drive_gone(void)
{
   drive_tasks         = 0;
   runloop_state.flags = 0;
   retro_atomic_store_release_int(&drive_wait, DRIVE_WAIT_ASKED);
   assert(drive_wait_push("test.auto", drive_wait_ask, drive_wait_pause));
}

static void test_drive_wait(void)
{
   int i;
   bool was     = rolling;
   rolling      = false;
   /* paused, and looked for until it is back */
   silent_share = true;
   drive_gone();
   assert(drive_pass() && (runloop_state.flags & RUNLOOP_FLAG_PAUSED));
   assert(drive_task && !drive_pass() && !drive_pass());
   assert(drive_task->park == DRIVE_WAIT_USEC);
   silent_share = false;
   assert(drive_pass() && !(runloop_state.flags & RUNLOOP_FLAG_PAUSED));

   /* with no thread, now and then */
   drive_on_main = true;
   drive_gone();
   assert(drive_pass());
   for (i = 1; i < 31 && !drive_pass(); i++);
   assert(i > 1 && i < 31 && !(runloop_state.flags & RUNLOOP_FLAG_PAUSED));
   drive_on_main = false;

   /* resumed by the player, or closed: given up, and nothing is resumed */
   silent_share = true;
   drive_gone();
   assert(drive_pass() && !drive_pass());
   retro_atomic_store_release_int(&drive_wait, DRIVE_WAIT_NONE);
   assert(drive_pass() && (runloop_state.flags & RUNLOOP_FLAG_PAUSED));
   assert(!drive_task);

   /* paused by the player: theirs to resume */
   drive_gone();
   runloop_state.flags = RUNLOOP_FLAG_PAUSED;
   assert(drive_pass() && !drive_task && drive_tasks == 1);
   assert(retro_atomic_load_acquire_int(&drive_wait) == DRIVE_WAIT_NONE);

   /* netplay is not held */
   drive_netplay = true;
   drive_gone();
   assert(drive_pass() && !drive_task && !(runloop_state.flags & RUNLOOP_FLAG_PAUSED));
   drive_netplay       = false;
   silent_share        = false;
   rolling             = was;
   runloop_state.flags = 0;
}

int main(void)
{
   unsigned i;
   test_suspend_slot();
   reset(3, true);
   assert(command_event_load_auto_state());
   runloop_load_deferred_auto_state();
   assert(loads == 0 && size_checks == 0);
   for (i = 0; i < 3; i++)
   {
      core_run();
      runloop_load_deferred_auto_state();
      assert(loads == (i == 2 ? 1U : 0U));
      assert(runloop_state.auto_state_load_pending == (i != 2));
      assert(path_checks == (i == 2 ? 2U : 1U));
   }
   assert(size_checks == 3);
   settings_checks = 0;
   for (i = 0; i < 10; i++)
   {
      core_run();
      runloop_load_deferred_auto_state();
   }
   assert(loads == 1 && size_checks == 3 && settings_checks == 0);
   assert(!command_event_load_auto_state());
   assert(loads == 1 && path_checks == 2);

   reset(1, true);
   assert(command_event_load_auto_state());
   runloop_state.current_core.retro_run = NULL;
   core_run();
   runloop_load_deferred_auto_state();
   assert(loads == 0 && size_checks == 0);

   reset(3, true);
   assert(command_event_load_auto_state());
   test_settings.bools.savestate_auto_load = false;
   runloop_load_deferred_auto_state();
   assert(!runloop_state.auto_state_load_pending && loads == 0);

   reset(3, true);
   assert(command_event_load_auto_state());
   runloop_state.content_closing = true;
   core_run();
   runloop_load_deferred_auto_state();
   assert(runs == 0 && loads == 0 && !runloop_state.auto_state_load_pending);

   reset(3, true);
   assert(command_event_load_auto_state());
   runloop_state.current_core.flags = 0;
   runloop_load_deferred_auto_state();
   assert(loads == 0 && !runloop_state.auto_state_load_pending);

   reset(3, true);
   assert(command_event_load_auto_state());
   core_run();
   runloop_reset_auto_state_load(&runloop_state);
   assert(!runloop_state.auto_state_load_pending);
   assert(!runloop_state.auto_state_load_attempted);
   assert(!runloop_state.auto_state_load_ready);
   assert(!runloop_state.auto_state_load_core_ran);
   assert(command_event_load_auto_state());
   runloop_load_deferred_auto_state();
   assert(loads == 0 && size_checks == 0);

   /* Ordinary cores may support loading without reporting a state size. */
   reset(100, false);
   assert(command_event_load_auto_state());
   assert(loads == 1 && size_checks == 0);

   /* A share that gives no answer: no load, and no state over it. */
   reset(1, true);
   silent_share = true;
   assert(!command_event_load_auto_state());
   assert(loads == 0 && !runloop_state.auto_state_load_pending);
   assert(runloop_state.auto_state_unread);
   silent_share = false;
   assert(command_event_load_auto_state());
   assert(!runloop_state.auto_state_unread);
   runloop_state.auto_state_unread = true;
   runloop_reset_auto_state_load(&runloop_state);
   assert(!runloop_state.auto_state_unread);

#ifdef HAVE_NETWORKING
   reset(1, true);
   assert(command_event_load_auto_state());
   allow_frame = false;
   core_run();
   runloop_load_deferred_auto_state();
   assert(runs == 0 && loads == 0 && size_checks == 0);
   assert(runloop_state.auto_state_load_pending);
   allow_frame = true;
   core_run();
   runloop_load_deferred_auto_state();
   assert(loads == 1);
#endif
#ifdef HAVE_CHEEVOS
   reset(1, true);
   hardcore = true;
   assert(!command_event_load_auto_state());
   assert(!runloop_state.auto_state_load_pending && loads == 0);
   hardcore = false;
#endif
   test_rolling_states();
   test_console_save_paths();
   test_drive_wait();
   if (console_failures)
   {
      puts("console-path failures");
      return 1;
   }
   puts(rolling_failures ? "rolling-state failures" : "auto-state and rolling-state tests passed");
   return rolling_failures ? 1 : 0;
}
