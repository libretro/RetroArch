/* Include the shipping loop to exercise its private deferred dispatcher. */
#include "../../../runloop.c"
#include <assert.h>
#include <limits.h>
#include "../../../runtime_file.h"
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>

/* A listing's read fails after this many entries; -1 for none.
 * retro_dirent.c is compiled in here to read through these. */
static int  fail_read_after = -1;
static bool read_failed;
static bool test_readdir(libretro_vfs_implementation_dir *rdir)
{
   if (fail_read_after == 0)
   {
      read_failed = true;
      return false;
   }
   if (fail_read_after > 0)
      fail_read_after--;
   return retro_vfs_readdir_impl(rdir);
}
static bool test_dirent_error(libretro_vfs_implementation_dir *rdir)
{
   return read_failed || retro_vfs_dirent_error_impl(rdir);
}
/* Folders listed */
static unsigned listings;
static libretro_vfs_implementation_dir *test_opendir(const char *dir,
      bool include_hidden)
{
   listings++;
   return retro_vfs_opendir_impl(dir, include_hidden);
}
#define retro_vfs_opendir_impl      test_opendir
#define retro_vfs_readdir_impl      test_readdir
#define retro_vfs_dirent_error_impl test_dirent_error
#include "../../../libretro-common/file/retro_dirent.c"
#undef retro_vfs_opendir_impl
#undef retro_vfs_readdir_impl
#undef retro_vfs_dirent_error_impl

static settings_t test_settings;
static video_driver_state_t test_video;
static unsigned runs, size_checks, loads, settings_checks, path_checks;
static unsigned initialize_after;
static unsigned notices;
static char last_notice[128];
static bool rolling;
static bool runtime_present;
static unsigned runtime_slot;
static runtime_log_t saved_runtime;
static unsigned runtime_saves, runtime_adds, runtime_dates;
static bool runtime_open_fail, runtime_write_fail;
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
#ifdef HAVE_NETWORKING
static bool allow_frame = true;
static bool netplay_on, netplay_host;
static unsigned netplay_state_loads;
bool netplay_driver_ctl(enum rarch_netplay_ctl_state state, void *data)
{
   (void)data;
   if (state == RARCH_NETPLAY_CTL_IS_ENABLED)
      return netplay_on;
   if (state == RARCH_NETPLAY_CTL_IS_SERVER)
      return netplay_on && netplay_host;
   if (state == RARCH_NETPLAY_CTL_LOAD_SAVESTATE)
      netplay_state_loads++;
   return state == RARCH_NETPLAY_CTL_PRE_FRAME ? allow_frame : false;
}
#endif
#ifdef HAVE_CHEEVOS
static bool hardcore;
bool rcheevos_hardcore_active(void) { return hardcore; }
/* Load State on the Auto slot */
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
size_t msg_queue_size(msg_queue_t *queue) { (void)queue; return 0; }
void msg_queue_clear(msg_queue_t *queue) { (void)queue; }
/* each runloop_msg_queue_push() */
void ui_companion_driver_msg_queue_push(const char *msg, unsigned priority,
      unsigned duration, bool flush)
{ (void)priority; (void)duration; (void)flush; notices++;
  strlcpy(last_notice, msg, sizeof(last_notice)); }
bool verbosity_is_enabled(void) { return false; }
/* core_run() loads held saves (runloop_content_saves_ready) */
bool event_load_save_files(bool is_sram_load_disabled)
{ (void)is_sram_load_disabled; return true; }
bool command_event(enum event_command cmd, void *data)
{ (void)cmd; (void)data; return true; }

/* save.c's: an item registered inside a frame waits for the next
 * frame start's fill */
static bool fill_pending;
static unsigned fills, loads_unfilled;
bool event_save_items_fill_pending(void) { return fill_pending; }
/* The frame start's fill wrote into the core */
static bool fill_wrote;
bool event_save_items_fill(bool is_sram_load_disabled)
{ (void)is_sram_load_disabled; return fill_wrote; }

/* The runs inside which the core registers a save item */
static unsigned register_first, register_last;
static void mock_run(void)
{
   runs++;
   if (register_first && runs >= register_first && runs <= register_last)
      fill_pending = true;
}
static size_t mock_size(void)
{
   size_checks++;
   return runs >= initialize_after ? 16 : 0;
}

static retro_task_callback_t load_done;
static bool load_refused;
/* Load State on the Auto slot, rather than the auto-load */
static bool manual_load;
/* An entry slot's state, loaded instead of the .auto */
static const char *entry_path;
bool content_load_state_notify(const char *path, bool load_to_backup,
      bool autoload, retro_task_callback_t cb, void *user_data)
{
   if (rolling)
   {
      strlcpy(loaded_path, path_basename(path), sizeof(loaded_path));
      return filestream_exists(path);
   }
   assert(strcmp(path, "test.auto") == 0
         || (entry_path && strcmp(path, entry_path) == 0));
   assert(!load_to_backup && autoload == !manual_load);
   (void)user_data;
   load_done = cb;
   if (fill_pending)
      loads_unfilled++;
   loads++;
   return !load_refused;
}
bool content_load_state(const char *path, bool load_to_backup, bool autoload)
{
   return content_load_state_notify(path, load_to_backup, autoload,
         NULL, NULL);
}

/* The close's auto save */
static unsigned auto_saves;
bool content_auto_save_state(const char *path)
{
   assert(strcmp(path, "test.auto") == 0);
   auto_saves++;
   return true;
}
const char *path_get(enum rarch_path_type type)
{
   if (rolling)
      return type == RARCH_PATH_CONTENT ? "test.gba" : "testcore.so";
   return "test";
}

bool path_is_valid(const char *path)
{
   if (rolling && !strcmp(path, "test.lrtl"))
      return runtime_present;
   if (strcmp(path, "test.auto"))
      return filestream_exists(path);
   path_checks++;
   return true;
}

/* file_path_io.c's, which would bring its own path_is_valid() */
int64_t path_get_size(const char *path)
{
   int64_t size = 0;
   return retro_vfs_stat_64_impl(path, &size) ? size : -1;
}
/* 0: the file's; 1: none, as smb, nfs and SAF can report; 2: 0, as a
 * stat that leaves st_mtime unset does */
static int mtime_mode;
bool path_get_mtime(const char *path, int64_t *mtime)
{
   if (mtime_mode == 1)
      return false;
   if (mtime_mode == 2)
   {
      *mtime = 0;
      return true;
   }
   return retro_vfs_get_mtime_impl(path, mtime) == 0;
}

/* The frontend's save writes, bumped where task_save.c bumps them */
static unsigned writes, in_flight;
unsigned content_save_writes(void) { return writes; }
/* Cloud sync's state downloads */
static unsigned fetches;
unsigned content_state_fetches(void) { return fetches; }
bool content_save_state_in_progress(void *data)
{
   (void)data;
   return in_flight != 0;
}

/* Slot saves: the save task is the test's */
static retro_task_callback_t save_done;
static void *save_user;
static char saved_path[PATH_MAX_LENGTH];
static unsigned saves;
bool content_save_state(const char *path, bool save_to_disk)
{
   (void)save_to_disk;
   if (!accept_save)
      return false;
   strlcpy(saved_path, path, sizeof(saved_path));
   saves++;
   return true;
}
bool content_save_state_notify(const char *path, bool save_to_disk,
      retro_task_callback_t cb, void *user_data)
{
   assert(save_to_disk && !save_done);
   if (!content_save_state(path, save_to_disk))
      return false;
   save_done = cb;
   save_user = user_data;
   in_flight++;
   return true;
}

/* The 3DS RAM state: written to its file at close */
static bool ram_pending;
/* written beside it, as the in-flight save's worker renames its file */
static const char *ram_meanwhile;
bool content_save_state_to_ram(void)
{
   if (!accept_ram_save)
      return false;
   ram_pending = true;
   return true;
}
bool content_ram_state_to_file(const char *path, bool sync)
{
   const char *name = path_basename(path);
   (void)sync;
   if (!ram_pending)
      return false;
   ram_pending = false;
   if (ram_meanwhile)
      assert(filestream_write_file(ram_meanwhile, path_basename(ram_meanwhile),
            (int64_t)strlen(path_basename(ram_meanwhile))));
   if (!filestream_write_file(path, name, (int64_t)strlen(name)))
      return false;
   writes++;
   return true;
}
bool core_info_current_supports_savestate(void) { return true; }

/* Deletes go through here, so a lane can fail one */
static int RETRO_CALLCONV test_remove(const char *path)
{
   if (delete_failure && !strcmp(path_basename(path), delete_failure))
      return -1;
   return retro_vfs_file_remove_impl(path);
}
bool content_state_file_in_use(const char *path)
{
   return pending_path && !strcmp(pending_path, path_basename(path));
}
bool content_load_state_from_ram(void) { return true; }
bool content_undo_load_state(void) { return false; }
bool content_undo_save_state(void) { return false; }
bool content_undo_load_buf_is_empty(void) { return true; }
bool content_undo_save_buf_is_empty(void) { return true; }
bool content_undo_save_disabled(void) { return false; }

retro_time_t cpu_features_get_time_usec(void) { return 1000000; }
uint64_t cpu_features_get(void) { return 0; }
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

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   if (msg == MSG_REPLAY_SLOT_TAKEN)
      return "taken %d %d";
   if (msg == MSG_REPLAY_SLOT_TAKEN_AUTO)
      return "taken auto %d";
   return "test";
}

/* The rest of a content load (event_init_content) */
static unsigned sweeps;
void content_auto_state_sweep(const char *path)
{
   assert(rolling || strcmp(path, "test.auto") == 0);
   sweeps++;
}
/* No temps here to sweep */
int64_t event_save_session_start(void) { return 0; }
void content_sweep_state_temps(const char *state_path, int64_t before)
{
   (void)state_path;
   (void)before;
}
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
uint8_t content_get_flags(void) { return 0; }
bool content_init(void) { return true; }
void content_set_subsystem_info(void) {}
/* The folders a lane sets; "" for none */
static char test_dir_savefile[64];
static char test_dir_savestate[64];
char *dir_get_ptr(enum rarch_dir_type type)
{
   static char none[1];
   if (     type == RARCH_DIR_SAVESTATE
         || type == RARCH_DIR_SAVESTATE_CONFIGURED)
      return test_dir_savestate;
   if (type == RARCH_DIR_SAVEFILE)
      return test_dir_savefile;
   return none;
}
bool fill_pathname_application_data(char *s, size_t len)
{ (void)s; (void)len; return false; }
size_t fill_pathname_application_special(char *s, size_t len,
      enum application_special_type type)
{ (void)len; (void)type; *s = '\0'; return 0; }
const struct retro_subsystem_info *libretro_find_subsystem_info(
      const struct retro_subsystem_info *info, unsigned num_info,
      const char *ident)
{ (void)info; (void)num_info; (void)ident; return NULL; }
void path_deinit_savefile(void) {}
void path_init_savefile_new(void) {}
void path_init_savefile_rtc(const char *savefile_path)
{ (void)savefile_path; }
bool path_is_empty(enum rarch_path_type type) { (void)type; return true; }
bool retroarch_override_setting_is_set(enum rarch_override_setting enum_idx,
      void *data)
{ (void)enum_idx; (void)data; return false; }
void *savefile_ptr_get(void) { return NULL; }
void save_backups_set_roots(const char *savefile_dir,
      const char *savestate_dir, const char *content_dir,
      const char *system_dir, const char *config_dir,
      const char *app_data_dir, const char *core)
{ (void)savefile_dir; (void)savestate_dir; (void)content_dir;
  (void)system_dir; (void)config_dir; (void)app_data_dir; (void)core; }
bool save_backups_note_folders(const char *configured, const char *used,
      bool states, bool sync)
{ (void)configured; (void)used; (void)states; (void)sync; return true; }
void event_save_records_session(const struct save_records_session *s)
{ (void)s; }
bool core_info_get_current_core(core_info_t **core)
{ *core = NULL; return false; }
bool core_info_get_list(core_info_list_t **core)
{ *core = NULL; return false; }
bool core_info_core_file_id_is_equal(const char *core_path_a,
      const char *core_path_b)
{ (void)core_path_a; (void)core_path_b; return false; }
bool task_content_load_crc32(uint32_t *crc) { (void)crc; return false; }
uint32_t file_archive_get_file_crc32_and_size(const char *path,
      uint64_t *size)
{ (void)path; (void)size; return 0; }
struct file_archive_paths *file_archive_read_paths(const char *path,
      const char *valid_exts)
{ (void)path; (void)valid_exts; return NULL; }
struct content_lend *content_lend_take(void) { return NULL; }
size_t content_lend_size(const struct content_lend *lend)
{ (void)lend; return 0; }
void content_lend_return(struct content_lend *lend) { (void)lend; }
bool task_push_save_crc(struct content_lend *lend, unsigned gen)
{ (void)lend; (void)gen; return false; }
bool event_save_find_files(struct save_find_input *in)
{ (void)in; return false; }
void save_find_input_free(struct save_find_input *in)
{
   size_t i;
   if (!in)
      return;
   for (i = 0; i < in->num_dirs; i++)
   {
      free(in->dirs[i].dir);
      free(in->dirs[i].root);
   }
   for (i = 0; i < in->num_names; i++)
      free(in->names[i].stem);
   free(in->files);
   free(in->dirs);
   free(in->names);
   for (i = 0; i < in->num_info; i++)
      free(in->info[i]);
   free(in->info);
   free(in->save_root);
   free(in->state_root);
   free(in->subsystem_dir);
   for (i = 0; i < in->num_listings; i++)
      free(in->listings[i]);
   free(in->listings);
   free(in->listing_rows);
   free(in->history);
   free(in->content);
   free(in->core);
   free(in->info_dir);
   free(in->player_tag);
   free(in->system);
   for (i = 0; i < in->num_fallbacks; i++)
      free(in->fallbacks[i]);
   free(in->fallbacks);
   free(in->fallback_name);
   for (i = 0; i < in->num_gone; i++)
      free(in->gone[i]);
   free(in->gone);
   string_list_free(in->skip);
   content_lend_return(in->lend);
   free(in);
}
bool task_push_save_find(struct save_find_input *in)
{ save_find_input_free(in); return false; }
bool task_push_save_list(struct save_list_input *in)
{
   size_t i;
   if (!in)
      return false;
   for (i = 0; i < in->num_files; i++)
      free(in->files[i]);
   free(in->files);
   free(in);
   return false;
}
int save_backups_changes(void) { return 0; }
void save_find_clear(void) { }
bool save_find_use_reload(void) { return false; }
/* A content load held as the startup sync holds it (load_held()) */
static bool use_job_running;
bool save_find_use_running(void) { return use_job_running; }
unsigned save_find_player_tag(const char *stem, char *rest, size_t len)
{ strlcpy(rest, stem, len); return 0; }
bool save_find_disc_tag(const char *stem, size_t *at, size_t *end,
      unsigned *disc, unsigned *of)
{ (void)stem; (void)at; (void)end; (void)disc; (void)of; return false; }
bool save_find_name_add(struct save_find_input *in, const char *stem,
      bool base, bool offer_only)
{ (void)in; (void)stem; (void)base; (void)offer_only; return false; }
const struct save_find_platform *save_find_get_platform(void)
{ return NULL; }
void save_find_common_roots(const struct save_find_platform *p, bool states,
      const struct string_list *skip, struct string_list *out)
{ (void)p; (void)states; (void)skip; (void)out; }
struct defaults g_defaults;
struct string_list *save_backups_old_roots(bool states)
{ (void)states; return NULL; }
const struct save_folders_note *save_backups_fallback_notes(size_t *num)
{ *num = 0; return NULL; }
size_t playlist_size(playlist_t *playlist) { (void)playlist; return 0; }
void playlist_get_index(playlist_t *playlist, size_t idx,
      const struct playlist_entry **entry)
{ (void)playlist; (void)idx; *entry = NULL; }
bool core_info_find(const char *core_path, core_info_t **core_info)
{ (void)core_path; (void)core_info; return false; }
uint32_t retroarch_get_flags(void) { return 0; }
bool save_find_dir_init(const struct save_find_input *in,
      struct save_find_dir *d, const char *dir, const char *root,
      unsigned row, bool states)
{
   (void)in; (void)d; (void)dir; (void)root; (void)row; (void)states;
   return false;
}
bool save_find_history_entry(const struct playlist_entry *e,
      const char *content, const char *core)
{ (void)e; (void)content; (void)core; return false; }
void save_find_info_add(struct save_find_input *in, const char *info_dir,
      const char *core_path)
{ (void)in; (void)info_dir; (void)core_path; }
void save_find_listing_add(struct save_find_input *in, const char *dir,
      unsigned row)
{ (void)in; (void)dir; (void)row; }
size_t save_backups_dir(char *s, size_t len, const char *path)
{ (void)path; if (len) *s = '\0'; return 0; }

/* A session of three, and a save dir configured elsewhere */
#define T "console_save_paths_tmp"
/* core_session.h reads the count itself */
#define session_pending core_session_count
static const char *session_roms[] = {
   T "/roms/FireRed.gba", T "/roms/pack.zip#LeafGreen.gba", T "/other/b.gba"
};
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
static unsigned history_drops;
void runahead_drop_history(void) { history_drops++; }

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
   runloop_state.entry_state_slot = -1;
   runloop_state.runtime_log_slot = -1;
   load_done    = NULL;
   load_refused = false;
   manual_load  = false;
   auto_saves   = 0;
   fill_pending = false;
   fills = loads_unfilled = 0;
   register_first = register_last = 0;
}

/* The state task's end, as the queue would call it */
static void load_finished(const char *error)
{
   if (load_done)
      load_done(NULL, "test.auto", NULL, error);
}

static void test_auto_state_order(void)
{
   unsigned i;

   /* quit_before_autoload: no close save over a .auto not yet loaded */
   reset(5, true);
   runloop_content_saves_ready(&runloop_state);
   core_run();
   runloop_load_deferred_auto_state();
   assert(command_event_save_auto_state() == 0 && auto_saves == 0);
   for (i = 1; i < 5; i++)
   {
      core_run();
      runloop_load_deferred_auto_state();
   }
   assert(loads == 1);
   assert(command_event_save_auto_state() == 0 && auto_saves == 0);
   load_finished(NULL);
   assert(command_event_save_auto_state() > 0 && auto_saves == 1);

   /* interval_after_autoload: saves wait for the deferred load's end */
   reset(5, true);
   assert(command_event_load_auto_state());
   for (i = 0; i < 5; i++)
   {
      assert(!runloop_state.auto_state_save_ready);
      core_run();
      runloop_load_deferred_auto_state();
   }
   assert(loads == 1 && !runloop_state.auto_state_save_ready);
   load_finished(NULL);
   assert(runloop_state.auto_state_save_ready);
   assert(runloop_state.auto_state_owned);

   /* a failed load: saves go ahead, the .auto is not this session's */
   reset(1, false);
   runloop_content_saves_ready(&runloop_state);
   assert(loads == 1 && !runloop_state.auto_state_save_ready);
   load_finished("failed");
   assert(runloop_state.auto_state_save_ready);
   assert(!runloop_state.auto_state_owned);
   /* the close keeps that .auto in the backups */
   assert(runloop_state.auto_state_wanted);

   /* Load State > Auto with Auto Load State off: the same */
   reset(1, false);
   test_settings.bools.savestate_auto_load = false;
   runloop_state.auto_state_load_asked     = true;
   runloop_content_saves_ready(&runloop_state);
   assert(loads == 1 && !runloop_state.auto_state_save_ready);
   load_finished("failed");
   assert(runloop_state.auto_state_save_ready);
   assert(!runloop_state.auto_state_owned);
   assert(runloop_state.auto_state_wanted);

   /* skipped (Auto Load State off), or canceled while deferred */
   reset(1, false);
   test_settings.bools.savestate_auto_load = false;
   runloop_content_saves_ready(&runloop_state);
   assert(loads == 0 && runloop_state.auto_state_save_ready);
   assert(!runloop_state.auto_state_wanted);
   reset(3, true);
   runloop_content_saves_ready(&runloop_state);
   assert(!runloop_state.auto_state_save_ready);
   test_settings.bools.savestate_auto_load = false;
   runloop_load_deferred_auto_state();
   assert(runloop_state.auto_state_save_ready);
   assert(!runloop_state.auto_state_owned);
   /* not one asked for by Load State > Auto */
   reset(3, true);
   test_settings.bools.savestate_auto_load = false;
   runloop_state.auto_state_load_asked     = true;
   runloop_content_saves_ready(&runloop_state);
   for (i = 0; i < 3; i++)
   {
      core_run();
      runloop_load_deferred_auto_state();
   }
   assert(loads == 1 && !runloop_state.auto_state_save_ready);
   load_finished(NULL);
   assert(runloop_state.auto_state_save_ready);
   assert(runloop_state.auto_state_owned);

   /* a refused push: no load to wait for */
   reset(1, false);
   load_refused = true;
   runloop_content_saves_ready(&runloop_state);
   assert(loads == 1 && runloop_state.auto_state_save_ready);
   reset(1, true);
   runloop_content_saves_ready(&runloop_state);
   load_refused = true;
   core_run();
   runloop_load_deferred_auto_state();
   assert(loads == 1 && runloop_state.auto_state_save_ready);
   puts("auto-state order tests passed");
}

/* runloop_iterate()'s order: the frame start's item fill, the core's
 * frame, then the deferred auto-load */
static void item_frame(void)
{
   if (fill_pending)
   {
      fill_pending = false;
      fills++;
   }
   core_run();
   runloop_load_deferred_auto_state();
}

/* An item the core registers inside a frame is filled from its file at
 * the next frame start: the deferred auto-load waits while a fill is
 * pending, ten frames at most from the frame it could load in, so the
 * state goes over the filled item. */
static void test_auto_state_item_fill(void)
{
   unsigned i;

   /* with an item core */
   reset(1, true);
   register_first = register_last = 1;
   runloop_content_saves_ready(&runloop_state);
   item_frame();
   assert(loads == 0 && fill_pending);
   assert(runloop_state.auto_state_load_pending);
   assert(!runloop_state.auto_state_load_attempted);
   assert(!runloop_state.auto_state_save_ready);
   assert(command_event_save_auto_state() == 0 && auto_saves == 0);
   item_frame();
   assert(fills == 1 && loads == 1 && loads_unfilled == 0);
   assert(!runloop_state.auto_state_load_pending);
   assert(runloop_state.auto_state_load_attempted);
   assert(!runloop_state.auto_state_save_ready);
   load_finished(NULL);
   assert(runloop_state.auto_state_save_ready);
   assert(runloop_state.auto_state_owned);
   /* the next content waits again */
   runloop_reset_auto_state_load(&runloop_state);
   register_first = register_last = runs + 1;
   runloop_content_saves_ready(&runloop_state);
   item_frame();
   assert(loads == 1);
   item_frame();
   assert(fills == 2 && loads == 2 && loads_unfilled == 0);

   /* nothing pending: loaded after the first frame */
   reset(1, true);
   runloop_content_saves_ready(&runloop_state);
   item_frame();
   assert(fills == 0 && loads == 1);

   /* registering until serialization is ready: the wait is that frame's */
   reset(3, true);
   register_first = 1;
   register_last  = 3;
   runloop_content_saves_ready(&runloop_state);
   for (i = 0; i < 3; i++)
      item_frame();
   assert(loads == 0);
   item_frame();
   assert(fills == 3 && loads == 1 && loads_unfilled == 0);

   /* registering for three frames: loaded after the third fill */
   reset(1, true);
   register_first = 1;
   register_last  = 3;
   runloop_content_saves_ready(&runloop_state);
   for (i = 0; i < 3; i++)
      item_frame();
   assert(loads == 0 && runloop_state.auto_state_load_pending);
   item_frame();
   assert(fills == 3 && loads == 1 && loads_unfilled == 0);

   /* registering every frame: loaded ten frames after the one it could
    * load in, a fill still pending */
   reset(1, true);
   register_first = 1;
   register_last  = (unsigned)-1;
   runloop_content_saves_ready(&runloop_state);
   for (i = 0; i < 10; i++)
      item_frame();
   assert(loads == 0 && runloop_state.auto_state_load_pending);
   item_frame();
   assert(fills == 10 && loads == 1 && loads_unfilled == 1);
   for (i = 0; i < 3; i++)
      item_frame();
   assert(loads == 1);
   /* the next content waits again */
   runloop_reset_auto_state_load(&runloop_state);
   register_first = register_last = runs + 1;
   runloop_content_saves_ready(&runloop_state);
   item_frame();
   assert(loads == 1);
   item_frame();
   assert(loads == 2 && loads_unfilled == 1);

   /* serialization ready from the third frame: the ten count from there */
   reset(3, true);
   register_first = 1;
   register_last  = (unsigned)-1;
   runloop_content_saves_ready(&runloop_state);
   for (i = 0; i < 12; i++)
      item_frame();
   assert(loads == 0);
   item_frame();
   assert(loads == 1 && loads_unfilled == 1);

#ifdef HAVE_CHEEVOS
   /* hardcore from the frame it waited: skipped, saves go ahead */
   reset(1, true);
   register_first = register_last = 1;
   runloop_content_saves_ready(&runloop_state);
   item_frame();
   hardcore = true;
   item_frame();
   assert(loads == 0 && !runloop_state.auto_state_load_pending);
   assert(!runloop_state.auto_state_owned);
   assert(runloop_state.auto_state_save_ready);
   hardcore = false;
#endif
   puts("auto-state item fill tests passed");
}

#define STATES "asl_states"
/* Older than any write the test makes, so a rewrite of the same size
 * still differs */
#define OLD_MTIME 1000000000

static void write_state(const char *name, const char *data, int64_t mtime)
{
   char path[PATH_MAX_LENGTH];
   fill_pathname_join(path, STATES, name, sizeof(path));
   assert(filestream_write_file(path, data, (int64_t)strlen(data)));
   if (mtime)
      assert(retro_vfs_set_mtime_impl(path, mtime) == 0);
}

static void put(const char *name) { write_state(name, name, 0); }
static void put_old(const char *name) { write_state(name, name, OLD_MTIME); }

static bool there(const char *name)
{
   char path[PATH_MAX_LENGTH];
   fill_pathname_join(path, STATES, name, sizeof(path));
   return filestream_exists(path);
}

/* Whether the menu's cached slot dates have @slot */
static bool slot_listed(int slot)
{
   return runloop_state_slot_mtimes(runloop_state.name.savestate, 3,
         NULL)[slot + 1] != 0;
}

static void states_clear(void)
{
   unsigned i;
   struct dir_listing *list = dir_paths_new(STATES, NULL, false, true,
         false, false);
   for (i = 0; list && i < list->size; i++)
      filestream_delete(list->entries[i].name);
   dir_listing_free(list);
}

static void states_reset(const char *game)
{
   states_clear();
   retro_vfs_mkdir_impl(STATES);
   reset(0, false);
   fill_pathname_join(runloop_state.name.savestate, STATES, game,
         sizeof(runloop_state.name.savestate));
   strlcat(runloop_state.name.savestate, ".state",
         sizeof(runloop_state.name.savestate));
   test_settings.bools.savestate_auto_index = true;
   test_settings.uints.savestate_max_keep   = 2;
   test_settings.ints.state_slot            = 0;
   save_done     = NULL;
   save_user     = NULL;
   saves         = 0;
   in_flight     = 0;
   ram_pending   = false;
   ram_meanwhile = NULL;
}

/* The RAM state written to @name now, as at close */
static void ram_write(const char *name)
{
   char path[PATH_MAX_LENGTH];
   fill_pathname_join(path, STATES, name, sizeof(path));
   ram_pending = true;
   assert(content_ram_state_to_file(path, false));
}

/* Ends the slot save the command pushed, once, as the task does */
static void save_finished(const char *error)
{
   retro_task_callback_t cb = save_done;
   save_done = NULL;
   if (in_flight)
      in_flight--;
   writes++;
   if (cb)
      cb(NULL, saved_path, save_user, error);
   save_user = NULL;
}

/* max_keep_on_success: nothing goes before the save is written */
static void lane_max_keep_on_success(void)
{
   states_reset("Game");
   put("Game.state1");
   put("Game.state2");
   put("Game.state1.png");
   assert(slot_listed(1) && slot_listed(2));
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   assert(saves == 1);
   assert(there("Game.state1") && there("Game.state2"));
   save_finished("failed");
   assert(there("Game.state1") && there("Game.state2"));
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   put("Game.state");
   save_finished(NULL);
   assert(there("Game.state") && !there("Game.state1")
         && !there("Game.state1.png") && there("Game.state2"));
   assert(slot_listed(0) && !slot_listed(1) && slot_listed(2));
}

/* max_keep_not_target: never the slot just written */
static void lane_max_keep_not_target(void)
{
   /* the lowest */
   states_reset("Game");
   put("Game.state");
   put("Game.state1");
   put("Game.state2");
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   save_finished(NULL);
   assert(there("Game.state") && !there("Game.state1")
         && there("Game.state2"));

   /* over a slot, under the limit without it */
   states_reset("Game");
   test_settings.uints.savestate_max_keep = 3;
   test_settings.ints.state_slot          = 2;
   put("Game.state");
   put("Game.state2");
   put("Game.state3");
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   save_finished(NULL);
   assert(there("Game.state") && there("Game.state2")
         && there("Game.state3"));
}

/* max_keep_victim_rewritten: the RAM state written at close lands in
 * the slot picked while the save was in flight */
static void lane_max_keep_victim_rewritten(void)
{
   states_reset("Game");
   test_settings.ints.state_slot = 2;
   put_old("Game.state");
   put_old("Game.state1");
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   ram_write("Game.state");
   put("Game.state2");
   save_finished(NULL);
   assert(there("Game.state") && there("Game.state1")
         && there("Game.state2"));
}

/* max_keep_victim_fetched: a sync downloads the slot picked, the same
 * size, while the save is in flight */
static void lane_max_keep_victim_fetched(void)
{
   states_reset("Game");
   put_old("Game.state1");
   put_old("Game.state2");
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   write_state("Game.state1", "Game.state9", 0);
   fetches++;
   put("Game.state");
   save_finished(NULL);
   assert(there("Game.state") && there("Game.state1")
         && there("Game.state2"));
}

/* max_keep_victim_resized: a download into the slot picked, keeping
 * the old mtime */
static void lane_max_keep_victim_resized(void)
{
   states_reset("Game");
   put_old("Game.state1");
   put_old("Game.state2");
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   write_state("Game.state1", "Game.state1 from the server", OLD_MTIME);
   put("Game.state");
   save_finished(NULL);
   assert(there("Game.state") && there("Game.state1")
         && there("Game.state2"));
}

/* max_keep_refused: a save the hold turns away deletes nothing, now
 * or at a later save */
static void lane_max_keep_refused(void)
{
   states_reset("Game");
   put("Game.state1");
   put("Game.state2");
   runloop_state.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC;
   assert(!command_event_main_state(CMD_EVENT_SAVE_STATE));
   assert(saves == 0 && !save_done);
   assert(there("Game.state1") && there("Game.state2"));
   runloop_state.save_load_hold = 0;
   test_settings.uints.savestate_max_keep = 3;
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   put("Game.state");
   save_finished(NULL);
   assert(there("Game.state") && there("Game.state1")
         && there("Game.state2"));

   /* max_keep_off_meanwhile: turned off before the save lands */
   states_reset("Game");
   put("Game.state1");
   put("Game.state2");
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   test_settings.uints.savestate_max_keep = 0;
   put("Game.state");
   save_finished(NULL);
   assert(there("Game.state") && there("Game.state1")
         && there("Game.state2"));

   /* max_keep_raised_meanwhile: picked under the old limit */
   states_reset("Game");
   put("Game.state1");
   put("Game.state2");
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   test_settings.uints.savestate_max_keep = 10;
   put("Game.state");
   save_finished(NULL);
   assert(there("Game.state") && there("Game.state1")
         && there("Game.state2"));
}

/* ram_state_max_keep: the RAM state's file keeps the limit too */
static void lane_ram_state_max_keep(void)
{
   char path[PATH_MAX_LENGTH];

   states_reset("Game");
   put_old("Game.state1");
   put_old("Game.state2");
   put_old("Game.state1.png");
   runloop_get_current_savestate_path(path, sizeof(path));
   assert(!command_event_ram_state_to_file(path, false));
   assert(!there("Game.state") && there("Game.state1")
         && there("Game.state1.png"));
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE_TO_RAM));
   assert(saves == 0);
   assert(!slot_listed(0) && slot_listed(1));
   assert(command_event_ram_state_to_file(path, false));
   assert(there("Game.state") && !there("Game.state1")
         && !there("Game.state1.png") && there("Game.state2"));
   assert(slot_listed(0) && !slot_listed(1));

   /* closed while a disk save is in flight */
   states_reset("Game");
   test_settings.ints.state_slot = 2;
   put_old("Game.state");
   put_old("Game.state1");
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   test_settings.ints.state_slot = 0;
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE_TO_RAM));
   runloop_get_current_savestate_path(path, sizeof(path));
   assert(command_event_ram_state_to_file(path, false));
   put("Game.state2");
   save_finished(NULL);
   assert(there("Game.state") && there("Game.state1")
         && there("Game.state2"));

   /* the in-flight save lands in the slot the RAM state picked */
   states_reset("Game");
   test_settings.ints.state_slot = 1;
   put_old("Game.state1");
   put_old("Game.state2");
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   test_settings.ints.state_slot = 0;
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE_TO_RAM));
   runloop_get_current_savestate_path(path, sizeof(path));
   ram_meanwhile = saved_path;
   assert(command_event_ram_state_to_file(path, false));
   save_finished(NULL);
   assert(there("Game.state") && there("Game.state1")
         && there("Game.state2"));
}

/* max_keep_exact_name: two names sharing their first 127 chars */
static void lane_max_keep_exact_name(void)
{
   char game[160];

   memset(game, 'T', 140);
   strcpy(game + 140, " (A)");
   states_reset(game);
   strcpy(game + 140, " (B).state");
   put(game);
   strcpy(game + 140, " (B).state1");
   put(game);
   strcpy(game + 140, " (B).state2");
   put(game);
   strcpy(game + 140, " (A).state1");
   put(game);
   strcpy(game + 140, " (A).state2");
   put(game);
   strcpy(game + 140, " (A).state.auto");
   put(game);
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   strcpy(game + 140, " (A).state");
   put(game);
   save_finished(NULL);
   strcpy(game + 140, " (A).state1");
   assert(!there(game));
   strcpy(game + 140, " (A).state2");
   assert(there(game));
   strcpy(game + 140, " (A).state.auto");
   assert(there(game));
   strcpy(game + 140, " (B).state");
   assert(there(game));
   strcpy(game + 140, " (B).state1");
   assert(there(game));
   strcpy(game + 140, " (B).state2");
   assert(there(game));
}

/* state_auto_index_unlisted: a state folder read only part-way keeps
 * the slot, so the next save goes over no state */
static void test_state_auto_index_unlisted(void)
{
   states_reset("Game");
   test_settings.uints.savestate_max_keep = 0;
   put("Game.state1");
   put("Game.state2");
   put("Game.state3");
   command_event_set_savestate_auto_index(&test_settings);
   assert(test_settings.ints.state_slot == 3);

   fail_read_after = 1;
   command_event_set_savestate_auto_index(&test_settings);
   assert(read_failed);
   fail_read_after = -1;
   read_failed     = false;
   assert(test_settings.ints.state_slot == 3);
   /* the advance CMD_EVENT_SAVE_STATE makes first (retroarch.c) */
   test_settings.ints.state_slot =
      command_event_get_next_savestate_auto_index(&test_settings);
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   assert(string_ends_with(saved_path, "Game.state4"));
   save_finished(NULL);
   assert(there("Game.state1") && there("Game.state2")
         && there("Game.state3"));
   puts("state auto-index tests passed");
}

/* replay_prune_unlisted: a replay folder read only part-way prunes
 * nothing, as a lower slot may be among those not listed */
static void test_replay_prune_unlisted(void)
{
   char path[PATH_MAX_LENGTH];
   states_reset("Game");
   put("Game.replay0");
   put("Game.replay1");
   put("Game.replay2");
   put("Game.replay3");
   put("Game.replay4");
   put("Game.replay5");
   fill_pathname_join(path, STATES, "Game.replay5", sizeof(path));
   /* at least three of them listed, whatever the order */
   fail_read_after = 5;
   command_event_replay_prune(path, 1, true);
   assert(read_failed);
   fail_read_after = -1;
   read_failed     = false;
   assert(there("Game.replay0") && there("Game.replay1")
         && there("Game.replay2") && there("Game.replay3")
         && there("Game.replay4") && there("Game.replay5"));
   command_event_replay_prune(path, 1, true);
   assert(!there("Game.replay0") && there("Game.replay1"));
   states_clear();
   puts("replay prune read error tests passed");
}

/* state_name_for_content: a playlist entry's states, named as a load
 * names them with the entry's core, and nothing made (none of these
 * folders is there) */
static void test_state_name_for_content(void)
{
   char s[PATH_MAX_LENGTH];

   reset(0, false);
   test_settings.bools.sort_savestates_enable            = true;
   test_settings.bools.sort_savestates_by_content_enable = true;
   /* a root that can't be used keeps the names, unsorted */
   strlcpy(test_dir_savestate, "gone/states", sizeof(test_dir_savestate));
   runloop_savestate_name_for_content(&test_settings, "roms/snes/Game.sfc",
         "snes9x", s, sizeof(s));
   assert(string_is_equal(s, "gone/states/Game.state"));
   test_dir_savestate[0] = '\0';

   /* beside the content: no content or core folder right under the
    * root takes a name the root keeps */
   test_settings.bools.savestates_in_content_dir = true;
   runloop_savestate_name_for_content(&test_settings, "roms/snes/Game.sfc",
         "snes9x", s, sizeof(s));
   assert(string_is_equal(s, "roms/snes/snes/snes9x/Game.state"));
   runloop_savestate_name_for_content(&test_settings, "roms/snes/Game.sfc",
         "mesen-s", s, sizeof(s));
   assert(string_is_equal(s, "roms/snes/snes/mesen-s/Game.state"));
   runloop_savestate_name_for_content(&test_settings,
         "roms/backups/Game.sfc", "System", s, sizeof(s));
   assert(string_is_equal(s, "roms/backups/Game.state"));
   runloop_savestate_name_for_content(&test_settings,
         "roms/backups/Game.sfc", "snes9x", s, sizeof(s));
   assert(string_is_equal(s, "roms/backups/snes9x/Game.state"));
   puts("state name tests passed");
}

static int free_replay_slot(int slot)
{
   assert(command_event_free_replay_slot(&slot));
   return slot;
}

static void test_replay_slots(void)
{
   char path[PATH_MAX_LENGTH];
   int slot;
   states_reset("Game");
   fill_pathname_join(runloop_state.name.replay, STATES, "Game.replay",
         sizeof(runloop_state.name.replay));
   put("Game.replay1");
   put("Game.replay2");
   put("Game.replay3");
   put("Game.replay3.png");

   /* replay_auto_index: the highest number there */
   test_settings.bools.replay_auto_index = true;
   test_settings.ints.replay_slot        = 0;
   command_event_set_replay_auto_index(&test_settings);
   assert(test_settings.ints.replay_slot == 3);

   /* the next free number from the one asked for */
   assert(free_replay_slot(4) == 4);
   put("Game.replay4");
   assert(free_replay_slot(4) == 5);
   assert(free_replay_slot(1) == 5);
   assert(free_replay_slot(0) == 0);
   /* the last slot, then none */
   assert(free_replay_slot(999) == 999);
   put("Game.replay999");
   slot = 999;
   assert(!command_event_free_replay_slot(&slot) && slot == 999);
   /* past the last slot (auto index at 999): none */
   slot = 1000;
   assert(!command_event_free_replay_slot(&slot) && slot == 1000);

   /* auto index off, the slot taken: the next free one, the setting
    * follows it, one notice */
   test_settings.bools.replay_auto_index = false;
   test_settings.ints.replay_slot        = 2;
   notices                               = 0;
   slot = free_replay_slot(test_settings.ints.replay_slot);
   assert(slot == 5);
   assert(runloop_get_replay_path(path, sizeof(path), slot));
   assert(string_is_equal(path_basename(path), "Game.replay5"));
   put("Game.replay5");
   command_event_set_replay_record_slot(&test_settings, 2, slot);
   assert(test_settings.ints.replay_slot == 5 && notices == 1);
   assert(string_is_equal(last_notice, "taken 5 2"));
   /* a free slot asked for, and auto index: no notice */
   test_settings.ints.replay_slot = 7;
   command_event_set_replay_record_slot(&test_settings, 7,
         free_replay_slot(7));
   assert(test_settings.ints.replay_slot == 7 && notices == 1);
   test_settings.bools.replay_auto_index = true;
   command_event_set_replay_record_slot(&test_settings, 7,
         free_replay_slot(8));
   assert(test_settings.ints.replay_slot == 8 && notices == 1);

   /* Auto (-1), auto index off: Game.replay while it is free */
   test_settings.bools.replay_auto_index = false;
   test_settings.ints.replay_slot        = -1;
   slot = free_replay_slot(test_settings.ints.replay_slot);
   assert(slot == -1);
   assert(runloop_get_replay_path(path, sizeof(path), slot));
   assert(string_is_equal(path_basename(path), "Game.replay"));
   put("Game.replay");
   command_event_set_replay_record_slot(&test_settings, -1, slot);
   assert(test_settings.ints.replay_slot == -1 && notices == 1);
   /* then the first free number from 0, with the Auto notice */
   slot = free_replay_slot(test_settings.ints.replay_slot);
   assert(slot == 0);
   assert(runloop_get_replay_path(path, sizeof(path), slot));
   assert(string_is_equal(path_basename(path), "Game.replay0"));
   put("Game.replay0");
   command_event_set_replay_record_slot(&test_settings, -1, slot);
   assert(test_settings.ints.replay_slot == 0 && notices == 2);
   assert(string_is_equal(last_notice, "taken auto 0"));
   /* the setting moved before the start: the notice names the slot
    * asked for */
   test_settings.ints.replay_slot = 4;
   command_event_set_replay_record_slot(&test_settings, 2, 6);
   assert(test_settings.ints.replay_slot == 6 && notices == 3);
   assert(string_is_equal(last_notice, "taken 6 2"));
   /* the notice follows the slot asked for, never the setting */
   test_settings.ints.replay_slot = 4;
   command_event_set_replay_record_slot(&test_settings, 2, 2);
   assert(test_settings.ints.replay_slot == 2 && notices == 3);
   test_settings.ints.replay_slot = 0;
   command_event_set_replay_record_slot(&test_settings, -1, 0);
   assert(notices == 4 && string_is_equal(last_notice, "taken auto 0"));
   test_settings.ints.replay_slot = 6;
   command_event_set_replay_record_slot(&test_settings, 3, 6);
   assert(notices == 5 && string_is_equal(last_notice, "taken 6 3"));
   states_clear();
   filestream_delete(STATES);
   puts("replay slot tests passed");
}

/* The Auto slot saved or loaded by hand: the .auto is the session's
 * once that is through */
/* Each content load hands its .auto to the sweep, before any frame */
static void test_content_load_sweep(void)
{
   reset(1, false);
   test_settings.bools.savestate_auto_load = false;
   sweeps = 0;
   assert(event_init_content(&runloop_state, &test_settings, NULL));
   assert(sweeps == 1 && runs == 0);
   assert(event_init_content(&runloop_state, &test_settings, NULL));
   assert(sweeps == 2);
   /* no content, no sweep */
   runloop_state.current_core_type = CORE_TYPE_DUMMY;
   assert(event_init_content(&runloop_state, &test_settings, NULL));
   assert(sweeps == 2);
   puts("content load sweep tests passed");
}

/* The close saves; the .auto is not the session's, so the writer sets
 * the old one aside first (save_state_io_test, auto_state_policy) */
static void policy_close(void)
{
   assert(runloop_state.auto_state_save_ready);
   assert(   runloop_state.auto_state_wanted
          && !runloop_state.auto_state_owned
          && !runloop_state.auto_state_kept);
   assert(command_event_save_auto_state() > 0 && auto_saves == 1);
}

/* auto_state_policy: an auto-load skipped by policy (an entry slot,
 * netplay, hardcore) stops no automatic save. A replay's skip, not
 * built here, is save_e2e's. */
static void test_auto_state_policy(void)
{
   unsigned i;

   reset(1, false);
   entry_path = "test2.entry";
   assert(filestream_write_file(entry_path, "e", 1));
   runloop_state.entry_state_slot = 2;
   runloop_content_saves_ready(&runloop_state);
   assert(loads == 1 && runloop_state.entry_state_slot == 2);
   policy_close();
   filestream_delete(entry_path);
   entry_path = NULL;
#ifdef HAVE_NETWORKING
   reset(1, false);
   netplay_on = true;
   runloop_content_saves_ready(&runloop_state);
   assert(loads == 0);
   policy_close();
   netplay_on = false;
#endif
#ifdef HAVE_CHEEVOS
   reset(1, false);
   test_settings.bools.cheevos_enable               = true;
   test_settings.bools.cheevos_hardcore_mode_enable = true;
   runloop_content_saves_ready(&runloop_state);
   assert(loads == 0);
   policy_close();
   /* on by the deferred auto-load */
   reset(3, true);
   runloop_content_saves_ready(&runloop_state);
   hardcore = true;
   for (i = 0; i < 3; i++)
   {
      core_run();
      runloop_load_deferred_auto_state();
   }
   assert(loads == 0);
   policy_close();
   hardcore = false;
#endif
   (void)i;

   /* a failed load, or Auto Load State off: the close saves */
   reset(1, false);
   runloop_content_saves_ready(&runloop_state);
   load_finished("failed");
   assert(command_event_save_auto_state() > 0 && auto_saves == 1);
   reset(1, false);
   test_settings.bools.savestate_auto_load = false;
   entry_path = "test2.entry";
   assert(filestream_write_file(entry_path, "e", 1));
   runloop_state.entry_state_slot = 2;
   runloop_content_saves_ready(&runloop_state);
   assert(loads == 1);
   assert(command_event_save_auto_state() > 0 && auto_saves == 1);
   filestream_delete(entry_path);
   entry_path = NULL;
   puts("auto-state policy tests passed");
}

static void test_auto_slot_owned(void)
{
   reset(0, false);
   test_settings.ints.state_slot = 0;
   save_done = NULL;
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   save_finished(NULL);
   assert(!runloop_state.auto_state_owned);
   test_settings.ints.state_slot = -1;
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   assert(save_done && !runloop_state.auto_state_owned);
   save_finished("failed");
   assert(!runloop_state.auto_state_owned);
   assert(command_event_main_state(CMD_EVENT_SAVE_STATE));
   save_finished(NULL);
   assert(runloop_state.auto_state_owned);
   reset(0, false);
   test_settings.ints.state_slot = -1;
   manual_load = true;
   assert(command_event_main_state(CMD_EVENT_LOAD_STATE));
   assert(loads == 1 && !runloop_state.auto_state_owned);
   load_finished("failed");
   assert(!runloop_state.auto_state_owned);
   assert(command_event_main_state(CMD_EVENT_LOAD_STATE));
   load_finished(NULL);
   assert(runloop_state.auto_state_owned);
   assert(!runloop_state.auto_state_save_ready);
}

/* The rolling lanes name a state by its file name or its path */
static bool has_file(const char *path)
{
   return there(path_basename(path));
}

static void add_file(const char *path)
{
   put(path_basename(path));
}

static unsigned state_files(void)
{
   unsigned n;
   struct dir_listing *list = dir_paths_new(STATES, NULL, false, true,
         false, false);
   n = list ? (unsigned)list->size : 0;
   dir_listing_free(list);
   return n;
}

static void rolling_reset(void)
{
   states_reset("test");
   rolling = true;
   saved_path[0] = loaded_path[0] = '\0';
   accept_save = true;
   accept_ram_save = true;
   delete_failure = NULL;
   runtime_present = true;
   runtime_slot = 9;
   memset(&saved_runtime, 0, sizeof(saved_runtime));
   runtime_saves = runtime_adds = runtime_dates = 0;
   runtime_open_fail = runtime_write_fail = false;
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
   if (success)
      add_file(saved_path);
   save_finished(success ? NULL : "write failed");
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

/* Loaded with its saves held by @hold: the use job's hold stands in at
 * event_init_content(), as no sync or discovery is built here, and
 * gives way to @hold */
static void load_held_by(uint8_t hold)
{
   test_settings.bools.savestate_auto_load = false;
   use_job_running = true;
   CHECK_ROLLING(event_init_content(&runloop_state, &test_settings, NULL));
   use_job_running = false;
   runloop_save_load_hold(hold);
   runloop_save_load_release(SAVE_LOAD_HOLD_USE_JOB);
   /* Discovery starts with the load, not after the hold */
   if (hold == SAVE_LOAD_HOLD_DISCOVERY)
      runloop_state.save_find_due = false;
   runloop_content_slots_init(&runloop_state, &test_settings);
   CHECK_ROLLING(runloop_state.save_load_hold != 0);
}

/* As the startup sync holds them */
static void load_held(void)
{
   load_held_by(SAVE_LOAD_HOLD_CLOUD_SYNC);
}

/* @hold ends; the next frame loads the saves */
static void hold_done(uint8_t hold)
{
   runloop_save_load_release(hold);
   core_run();
   CHECK_ROLLING(!runloop_state.save_load_hold);
}

static void sync_done(void)
{
   hold_done(SAVE_LOAD_HOLD_CLOUD_SYNC);
}

/* A fill that wrote into the core drops the run-ahead history: a
 * rollback to it would undo the fill */
static void test_fill_history(void)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      fill_wrote    = i != 0;
      history_drops = 0;
      runloop_save_items_fill(&runloop_state);
      assert(history_drops == i);
   }
   fill_wrote = false;
}

#ifdef HAVE_NETWORKING
/* A fill that wrote into the core goes to netplay as a state load, so
 * a rollback keeps it and the clients get it: from the host only */
static void test_fill_netplay(void)
{
   unsigned i;
   for (i = 0; i < 4; i++)
   {
      netplay_on          = i != 3;
      netplay_host        = i != 2;
      fill_wrote          = i != 1;
      netplay_state_loads = 0;
      runloop_save_items_fill(&runloop_state);
      assert(netplay_state_loads == (i == 0 ? 1U : 0U));
   }
   netplay_on = netplay_host = fill_wrote = false;
}
#endif

/* slots_after_hold: the state and replay slots follow the folders as
 * the startup sync left them, and the remembered slot is checked there */
static void test_slots_after_hold(void)
{
   unsigned i;
   bool aggregate;
   char path[PATH_MAX_LENGTH];
   /* The next save goes after the highest state the sync brought */
   rolling_reset();
   runtime_present = false;
   test_settings.bools.replay_auto_index = true;
   fill_pathname_join(runloop_state.name.replay, STATES, "test.replay",
         sizeof(runloop_state.name.replay));
   add_slot(0);
   add_slot(1);
   put("test.replay1");
   load_held();
   CHECK_ROLLING(test_settings.ints.state_slot == 1);
   CHECK_ROLLING(test_settings.ints.replay_slot == 1);
   add_slot(2);
   add_slot(3);
   put("test.replay4");
   sync_done();
   CHECK_ROLLING(test_settings.ints.state_slot == 3);
   CHECK_ROLLING(test_settings.ints.replay_slot == 4);
   test_settings.ints.state_slot =
      command_event_get_next_savestate_auto_index(&test_settings);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   CHECK_ROLLING(!strcmp(path_basename(saved_path), "test.state4"));
   finish_save(true);
   CHECK_ROLLING(has_file("test.state3") && state_files() == 7);
   test_settings.bools.replay_auto_index = false;

   /* Discovery adds no state or replay: held by it, the state and
    * replay scans list their folder once each; after a sync, again */
   for (i = 0; i < 2; i++)
   {
      uint8_t hold = i == 0 ? SAVE_LOAD_HOLD_DISCOVERY
                            : SAVE_LOAD_HOLD_CLOUD_SYNC;
      rolling_reset();
      runtime_present = false;
      test_settings.bools.replay_auto_index = true;
      fill_pathname_join(runloop_state.name.replay, STATES, "test.replay",
            sizeof(runloop_state.name.replay));
      add_slot(0);
      add_slot(1);
      add_slot(2);
      put("test.replay3");
      listings = 0;
      load_held_by(hold);
      CHECK_ROLLING(listings == 2);
      hold_done(hold);
      CHECK_ROLLING(listings == (i == 0 ? 2 : 4));
      CHECK_ROLLING(test_settings.ints.state_slot == 2);
      CHECK_ROLLING(test_settings.ints.replay_slot == 3);
   }
   test_settings.bools.replay_auto_index = false;

   /* A slot picked while held is kept; one left alone follows the
    * folder as the sync left it */
   for (i = 0; i < 2; i++)
   {
      rolling_reset();
      runtime_slot = 1;
      test_settings.bools.replay_auto_index = true;
      fill_pathname_join(runloop_state.name.replay, STATES, "test.replay",
            sizeof(runloop_state.name.replay));
      test_settings.ints.state_slot         = 0;
      test_settings.ints.replay_slot        = 0;
      add_slot(0);
      add_slot(1);
      put("test.replay1");
      load_held();
      if (i == 0)
         test_settings.ints.state_slot      = 5;
      else
         test_settings.ints.replay_slot     = 7;
      add_slot(2);
      put("test.replay4");
      sync_done();
      CHECK_ROLLING(test_settings.ints.state_slot == (i == 0 ? 5 : 1));
      CHECK_ROLLING(test_settings.ints.replay_slot == (i == 0 ? 4 : 7));
   }
   test_settings.bools.replay_auto_index = false;

   /* While held, the slot is the one a load without a hold sets, so a
    * pick of the configured slot is a pick */
   aggregate = test_settings.bools.content_runtime_log_aggregate;
   for (i = 0; i < 2; i++)
   {
      rolling_reset();
      test_settings.bools.savestate_auto_index          = false;
      test_settings.bools.content_runtime_log           = false;
      test_settings.bools.content_runtime_log_aggregate = false;
      test_settings.ints.state_slot                     = 3;
      add_slot(0);
      add_slot(3);
      load_held();
      CHECK_ROLLING(test_settings.ints.state_slot == 0);
      if (i == 1)
         test_settings.ints.state_slot = 3;
      add_slot(4);
      sync_done();
      CHECK_ROLLING(test_settings.ints.state_slot == (i == 1 ? 3 : 0));
   }
   test_settings.bools.content_runtime_log_aggregate = aggregate;

   /* The remembered state came with the sync */
   rolling_reset();
   runtime_slot = 2;
   add_slot(0);
   add_slot(1);
   load_held();
   add_slot(2);
   add_slot(5);
   sync_done();
   CHECK_ROLLING(test_settings.ints.state_slot == 2);

   /* The sync took the remembered state away */
   rolling_reset();
   runtime_slot = 2;
   add_slot(0);
   add_slot(1);
   add_slot(2);
   load_held();
   runloop_get_savestate_path(path, sizeof(path), 2);
   filestream_delete(path);
   sync_done();
   CHECK_ROLLING(test_settings.ints.state_slot == 1);

   /* The remembered slot is shown while held; the sync takes it away,
    * and the slot left alone follows the folder */
   rolling_reset();
   runtime_slot = 1;
   add_slot(0);
   add_slot(1);
   add_slot(2);
   load_held();
   CHECK_ROLLING(test_settings.ints.state_slot == 1);
   runloop_get_savestate_path(path, sizeof(path), 1);
   filestream_delete(path);
   sync_done();
   CHECK_ROLLING(test_settings.ints.state_slot == 0);

   /* An entry slot still wins */
   rolling_reset();
   runtime_slot = 1;
   add_slot(0);
   add_slot(1);
   runloop_state.entry_state_slot = 0;
   load_held();
   add_slot(4);
   sync_done();
   CHECK_ROLLING(test_settings.ints.state_slot == 0);
   runloop_state.entry_state_slot = -1;

   /* An entry slot whose state fails to load gives way to the
    * remembered slot, held or not */
   for (i = 0; i < 2; i++)
   {
      rolling_reset();
      test_settings.bools.savestate_auto_load = false;
      runtime_slot = 1;
      add_slot(0);
      add_slot(1);
      runloop_state.entry_state_slot = 4;
      if (i == 0)
      {
         load_held();
         sync_done();
      }
      else
      {
         CHECK_ROLLING(event_init_content(&runloop_state, &test_settings,
                  NULL));
         runloop_runtime_log_init(&runloop_state);
      }
      CHECK_ROLLING(runloop_state.entry_state_slot == -1);
      CHECK_ROLLING(test_settings.ints.state_slot == 1);
   }

   /* Suspended or closed while held: the log keeps its slot */
   rolling_reset();
   runtime_slot = 3;
   add_slot(0);
   add_slot(1);
   load_held();
   runloop_runtime_log_save_state_slot(&runloop_state, &test_settings);
   CHECK_ROLLING(runtime_slot == 3);
   runloop_state.core_runtime_usec = 1000000;
   runloop_runtime_log_deinit(&runloop_state, true, false, "", "");
   CHECK_ROLLING(runtime_slot == 3);
   runloop_state.save_load_hold = 0;

   /* Use This Save mid-session holds the saves again: the session's
    * slot is still remembered */
   rolling_reset();
   test_settings.bools.savestate_auto_load = false;
   runtime_slot = 1;
   add_slot(0);
   add_slot(1);
   CHECK_ROLLING(event_init_content(&runloop_state, &test_settings, NULL));
   runloop_runtime_log_init(&runloop_state);
   test_settings.ints.state_slot = 5;
   runloop_state.save_load_hold |= SAVE_LOAD_HOLD_REPLACED;
   runloop_runtime_log_save_state_slot(&runloop_state, &test_settings);
   CHECK_ROLLING(runtime_slot == 5);
   runtime_slot = 1;
   runloop_state.core_runtime_usec = 1000000;
   runloop_runtime_log_deinit(&runloop_state, true, false, "", "");
   CHECK_ROLLING(runtime_slot == 5);
   runloop_state.save_load_hold = 0;

   /* Nothing held: set by the content load, as without a sync */
   rolling_reset();
   test_settings.bools.savestate_auto_load = false;
   runtime_slot = 1;
   add_slot(0);
   add_slot(1);
   add_slot(2);
   CHECK_ROLLING(event_init_content(&runloop_state, &test_settings, NULL));
   CHECK_ROLLING(!runloop_state.save_load_hold);
   CHECK_ROLLING(test_settings.ints.state_slot == 2);
   runloop_runtime_log_init(&runloop_state);
   CHECK_ROLLING(test_settings.ints.state_slot == 1);
   runtime_slot = 5;
   CHECK_ROLLING(event_init_content(&runloop_state, &test_settings, NULL));
   runloop_runtime_log_init(&runloop_state);
   CHECK_ROLLING(test_settings.ints.state_slot == 2);
   runloop_state.entry_state_slot = 0;
   runtime_slot = 1;
   CHECK_ROLLING(event_init_content(&runloop_state, &test_settings, NULL));
   runloop_runtime_log_init(&runloop_state);
   CHECK_ROLLING(test_settings.ints.state_slot == 0);
   runloop_state.entry_state_slot = -1;
   rolling = false;
}

static void test_rolling_states(void)
{
   unsigned i;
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
   strcpy(runloop_state.name.savestate, STATES "/");
   memset(runloop_state.name.savestate + sizeof(STATES), 'g', 150);
   strcpy(runloop_state.name.savestate + sizeof(STATES) + 150, ".state");
   add_slot(3);
   command_event_set_savestate_auto_index(&test_settings);
   CHECK_ROLLING(test_settings.ints.state_slot == 3);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
   CHECK_ROLLING(has_file(loaded_path));

   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   CHECK_ROLLING(has_file("test.state") && state_files() == 10);
   test_settings.ints.state_slot = 4;
   finish_save(true);
   CHECK_ROLLING(!has_file("test.state") && has_file("test.state10"));
   CHECK_ROLLING(state_files() == 10 && test_settings.ints.state_slot == 4);

   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(false);
   CHECK_ROLLING(has_file("test.state") && state_files() == 10);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(true);
   CHECK_ROLLING(!has_file("test.state") && has_file("test.state10"));
   CHECK_ROLLING(state_files() == 10);

   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 9;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(true);
   CHECK_ROLLING(has_file("test.state") && state_files() == 10);
   command_event_set_savestate_auto_index(&test_settings);
   CHECK_ROLLING(test_settings.ints.state_slot == 9);
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE_TO_RAM));
   CHECK_ROLLING(has_file("test.state") && state_files() == 10);
   accept_ram_save = false;
   CHECK_ROLLING(!command_event_main_state(CMD_EVENT_SAVE_STATE_TO_RAM));
   CHECK_ROLLING(test_settings.ints.state_slot == 9);
   CHECK_ROLLING(has_file("test.state") && state_files() == 10);
   accept_ram_save = true;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE_TO_RAM));
   CHECK_ROLLING(test_settings.ints.state_slot == 9 && state_files() == 10);
   accept_save = false;
   CHECK_ROLLING(!command_event_main_state(CMD_EVENT_SAVE_STATE));
   CHECK_ROLLING(has_file("test.state") && state_files() == 10);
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
   CHECK_ROLLING(state_files() == 10);
   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   pending_path = "test.state";
   finish_save(true);
   CHECK_ROLLING(has_file("test.state") && state_files() == 11);
   test_settings.ints.state_slot = 0;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_LOAD_STATE));
   pending_path = NULL;
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   finish_save(true);
   CHECK_ROLLING(!has_file("test.state") && state_files() == 10);
   /* The name and slot changed while the save was pending: the prune
    * follows the save that was written */
   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   fill_pathname_join(runloop_state.name.savestate, STATES, "other.state",
         sizeof(runloop_state.name.savestate));
   test_settings.ints.state_slot = 2;
   add_slot(0);
   add_slot(1);
   finish_save(true);
   CHECK_ROLLING(!has_file("test.state") && has_file("test.state10"));
   CHECK_ROLLING(has_file("other.state") && has_file("other.state1"));
   CHECK_ROLLING(test_settings.ints.state_slot == 2);
   rolling_reset();
   fill_ring();
   test_settings.ints.state_slot = 10;
   CHECK_ROLLING(command_event_main_state(CMD_EVENT_SAVE_STATE));
   fill_pathname_join(runloop_state.name.savestate, STATES, "other.state",
         sizeof(runloop_state.name.savestate));
   test_settings.uints.savestate_max_keep = 100;
   test_settings.ints.state_slot = 2;
   add_slot(0);
   add_slot(1);
   finish_save(true);
   /* Max Keep changed while the save was pending: nothing deleted */
   CHECK_ROLLING(has_file("test.state") && has_file("test.state10"));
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
   strlcpy(test_dir_savefile, T "/other", sizeof(test_dir_savefile));
   runloop_state.system.info.library_name = "Harness";
   session_pending = 3;
   /* the load has checked the root: none is made here past one level */
   CHECK_CONSOLE(path_mkdir(T "/saves"), "console paths: no save folder");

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
         && string_ends_with(out->savefile, "/saves/Emerald (P2).srm"),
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
   session_pending    = 0;
   *test_dir_savefile = '\0';
   console_paths_clean();
}

int main(void)
{
   unsigned i;
   struct retro_vfs_interface vfs;
   struct retro_vfs_interface_info vfs_info;
   memset(&vfs, 0, sizeof(vfs));
   vfs.remove                          = test_remove;
   vfs_info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   vfs_info.iface                      = &vfs;
   filestream_vfs_init(&vfs_info);
   for (mtime_mode = 0; mtime_mode < 3; mtime_mode++)
   {
      printf("max_keep, mtime mode %d\n", mtime_mode);
      fflush(stdout);
      lane_max_keep_on_success();
      lane_max_keep_not_target();
      lane_max_keep_victim_rewritten();
      lane_max_keep_victim_fetched();
      lane_max_keep_victim_resized();
      lane_max_keep_refused();
      lane_ram_state_max_keep();
      lane_max_keep_exact_name();
   }
   mtime_mode = 0;
   states_clear();
   filestream_delete(STATES);
   puts("max_keep tests passed");
   test_state_auto_index_unlisted();
   test_replay_slots();
   test_replay_prune_unlisted();
   test_auto_slot_owned();
   test_auto_state_policy();
   test_auto_state_order();
   test_auto_state_item_fill();
   test_content_load_sweep();
   test_state_name_for_content();
   test_suspend_slot();
   test_slots_after_hold();
   test_fill_history();
#ifdef HAVE_NETWORKING
   test_fill_netplay();
#endif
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
   assert(runloop_state.auto_state_save_ready);

   reset(3, true);
   assert(command_event_load_auto_state());
   runloop_state.current_core.flags = 0;
   runloop_load_deferred_auto_state();
   assert(loads == 0 && !runloop_state.auto_state_load_pending);

   reset(3, true);
   assert(command_event_load_auto_state());
   core_run();
   runloop_state.auto_state_save_ready       = true;
   runloop_state.auto_state_owned            = true;
   runloop_state.auto_state_interval_started = true;
   runloop_reset_auto_state_load(&runloop_state);
   assert(!runloop_state.auto_state_save_ready);
   assert(!runloop_state.auto_state_owned);
   assert(!runloop_state.auto_state_interval_started);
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
   if (console_failures)
   {
      puts("console-path failures");
      return 1;
   }
   states_clear();
   filestream_delete(STATES);
   puts(rolling_failures ? "rolling-state failures" : "auto-state and rolling-state tests passed");
   return rolling_failures ? 1 : 0;
}
