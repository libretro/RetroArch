/* Where runloop_path_set_redirect() puts a game's saves and states.
 *
 * With sort-by-content on, the content folder's name becomes a folder
 * under the save and state roots, except "backups", "records",
 * "system" and "cloud-sync" in any case, which the roots keep for safety
 * copies, records, the system folder's copies and cloud sync's backups:
 * those games use the root (and the core's folder when that is on).
 *
 * A netplay client whose ".netplay" folder can't be made writes no
 * saves for that content, says so once, and the next content saves
 * again. The flags that gate the writes stand in for them here;
 * save_e2e's nosave_netplay_disconnect lane counts the writes.
 *
 * A save asked for from another thread (3DS's suspend hook) is made
 * once, at the main thread's next frame.
 *
 * Cloud sync, which walks the main config's folders only, waits while
 * one of them is missing, and says so when it was the one replaced.
 * The log line comes once for each folder it waits on.
 *
 * Console 1 of a session keeps its save where its ROM loaded alone does.
 *
 * The shipping function is included and run over a real folder. */
#include <string.h>
#include <lists/dir_list.h>

/* A folder named "roms" that can't be listed, as a flaky share's */
static bool roms_unlistable;

static struct dir_listing *test_dir_paths_new(const char *dir,
      const char *ext, bool include_dirs, bool include_hidden,
      bool include_compressed, bool recursive)
{
   size_t n = strlen(dir);
   while (n && (dir[n - 1] == '/' || dir[n - 1] == '\\'))
      n--;
   if (roms_unlistable && n >= 4 && !strncmp(dir + n - 4, "roms", 4))
      return NULL;
   return dir_paths_new(dir, ext, include_dirs, include_hidden,
         include_compressed, recursive);
}

#define dir_paths_new test_dir_paths_new
#include "../../../runloop.c"
#undef dir_paths_new
#include "../../../defaults.h"
#include <stdio.h>
#include <stdarg.h>
#include <rthreads/rthreads.h>

#define ROOT "save_paths_test_files"

static int failures;
static settings_t test_settings;

#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
static int pause_logs;
static char last_log[DIR_MAX_LENGTH * 3];
void RARCH_WARN(const char *fmt, ...)
{
   va_list ap;
   if (strstr(fmt, "[CloudSync] Paused"))
      pause_logs++;
   va_start(ap, fmt);
   vsnprintf(last_log, sizeof(last_log), fmt, ap);
   va_end(ap);
}
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
bool verbosity_is_enabled(void) { return false; }
static int fallback_notices;
static int missing_notices;
static int sync_notices;
const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   switch (msg)
   {
      case MSG_SAVE_FOLDER_FALLBACK:
         fallback_notices++;
         return "save fallback %s %s";
      case MSG_SAVE_FOLDER_MISSING:
         missing_notices++;
         return "save missing %s";
      case MSG_STATE_FOLDER_FALLBACK:
         return "state fallback %s %s";
      case MSG_STATE_FOLDER_MISSING:
         return "state missing %s";
      case MSG_NETPLAY_SAVES_OFF:
         return "saves off";
      case MSG_CLOUD_SYNC_PAUSED_FALLBACK:
         sync_notices++;
         return "sync paused";
      default:
         break;
   }
   return "";
}
struct defaults g_defaults;
/* The configured roots; "" is the default, as in the config file. */
static char cfg_saves[DIR_MAX_LENGTH];
static char cfg_states[DIR_MAX_LENGTH];
/* The roots in use, as the check sets them. */
static char live_saves[DIR_MAX_LENGTH];
static char live_states[DIR_MAX_LENGTH];
/* The main config's roots, "default" resolved. */
static char base_saves[DIR_MAX_LENGTH];
static char base_states[DIR_MAX_LENGTH];
void dir_set(enum rarch_dir_type type, const char *path)
{
   if (type == RARCH_DIR_SAVEFILE)
      strlcpy(live_saves, path, sizeof(live_saves));
   else if (type == RARCH_DIR_SAVESTATE)
      strlcpy(live_states, path, sizeof(live_states));
}
char *dir_get_ptr(enum rarch_dir_type type)
{
   switch (type)
   {
      case RARCH_DIR_SAVESTATE_CONFIGURED:
         return cfg_states;
      case RARCH_DIR_SAVEFILE:
         return live_saves;
      case RARCH_DIR_SAVESTATE:
         return live_states;
      case RARCH_DIR_SAVEFILE_BASE:
         return base_saves;
      case RARCH_DIR_SAVESTATE_BASE:
         return base_states;
      default:
         break;
   }
   return cfg_saves;
}
/* A pending --session's ROMs */
static const char *session_roms[RUNLOOP_CONSOLES];
unsigned core_session_count;
const char *core_session_rom(unsigned console)
{
   return console < core_session_count ? session_roms[console] : NULL;
}
static char test_content_path[PATH_MAX_LENGTH];
bool path_set(enum rarch_path_type type, const char *path)
{
   if (type == RARCH_PATH_CONTENT)
      strlcpy(test_content_path, path, sizeof(test_content_path));
   return true;
}
static char test_config_path[PATH_MAX_LENGTH];
const char *path_get(enum rarch_path_type type)
{
   if (type == RARCH_PATH_CONTENT)
      return test_content_path;
   return type == RARCH_PATH_CONFIG ? test_config_path : "";
}
/* A main config load, which records the file's folder */
static void config_loaded(const char *path)
{
   strlcpy(test_config_path, path, sizeof(test_config_path));
   runloop_save_root_set_config(path);
}
settings_t *config_get_ptr(void) { return &test_settings; }
/* -s */
static bool cli_save_path;
bool retroarch_override_setting_is_set(
      enum rarch_override_setting enum_idx, void *data)
{
   (void)data;
   return cli_save_path && enum_idx == RARCH_OVERRIDE_SETTING_SAVE_PATH;
}
static bool sync_paused;
void task_cloud_sync_set_paused(bool paused) { sync_paused = paused; }

static bool netplay_client;
bool netplay_driver_ctl(enum rarch_netplay_ctl_state state, void *data)
{
   (void)data;
   switch (state)
   {
      case RARCH_NETPLAY_CTL_IS_ENABLED:
         return netplay_client;
      default:
         break;
   }
   return false;
}
static int saves_off_notices;
static unsigned recover_calls;
static char last_notice[DIR_MAX_LENGTH * 2 + 64];
void ui_companion_driver_msg_queue_push(const char *msg, unsigned priority,
      unsigned duration, bool flush)
{
   (void)priority; (void)duration; (void)flush;
   if (string_is_equal(msg, "saves off"))
      saves_off_notices++;
   strlcpy(last_notice, msg, sizeof(last_notice));
}
void path_deinit_savefile(void) { }
void path_init_savefile_new(void) { }
void path_init_savefile_rtc(const char *savefile_path) { (void)savefile_path; }
/* The members file_archive_read_paths() lists: pack.7z's, and any
 * other archive's. Each listing is counted. */
static const char *archive_members[4];
static const char *other_members[4];
static bool archive_unreadable;
static unsigned archive_lists;
struct file_archive_paths *file_archive_read_paths(const char *path,
      const char *valid_exts)
{
   size_t i, n, bytes = 0;
   char *names;
   struct file_archive_paths *list;
   const char **members = strstr(path, "pack.7z")
      ? archive_members : other_members;
   (void)valid_exts;
   archive_lists++;
   if (archive_unreadable)
      return NULL;
   for (n = 0; n < ARRAY_SIZE(archive_members) && members[n]; n++)
      bytes += strlen(members[n]) + 1;
   if (!(list = (struct file_archive_paths*)malloc(sizeof(*list) + bytes)))
      return NULL;
   names       = (char*)(list + 1);
   list->size  = n;
   list->names = names;
   for (i = 0; i < n; i++)
   {
      size_t _len = strlen(members[i]) + 1;
      memcpy(names, members[i], _len);
      names += _len;
   }
   return list;
}

/* Equal but for which slash separates folders. */
static bool same_path(const char *a, const char *b)
{
   for (; *a && *b; a++, b++)
      if (*a != *b && !(PATH_CHAR_IS_SLASH(*a) && PATH_CHAR_IS_SLASH(*b)))
         return false;
   return !*a && !*b;
}

/* @path with each "@" the checksum the name of @rom's folder ends in: of
 * the archive's name, "#" and the folder, with "/" for a slash */
static const char *climb_path(const char *path, const char *rom)
{
   static char paths[4][PATH_MAX_LENGTH];
   static unsigned next;
   size_t _len      = 0;
   char *s          = paths[next++ % ARRAY_SIZE(paths)];
   const char *hash = strchr(rom, '#');
   const char *end  = strrchr(rom, '/');
   const char *arc  = hash;
   while (arc && arc > rom && arc[-1] != '/')
      arc--;
   for (; *path; path++)
      if (*path == '@')
         _len += snprintf(s + _len, PATH_MAX_LENGTH - _len, "%08lx",
               (unsigned long)encoding_crc32(0, (const uint8_t*)arc,
                  end - arc));
      else
         s[_len++] = *path;
   s[_len] = '\0';
   return s;
}

static void redirect(const char *content, bool per_core)
{
   memset(&runloop_state, 0, sizeof(runloop_state));
   memset(&test_settings, 0, sizeof(test_settings));
   test_settings.bools.sort_savefiles_by_content_enable  = true;
   test_settings.bools.sort_savestates_by_content_enable = true;
   test_settings.bools.sort_savefiles_enable             = per_core;
   test_settings.bools.sort_savestates_enable            = per_core;
   runloop_state.system.info.library_name = "Snes9x";
   strlcpy(runloop_state.runtime_content_path_basename, content,
         sizeof(runloop_state.runtime_content_path_basename));
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
}

static void rm_tree(const char *dir)
{
   size_t i;
   struct dir_listing *l = dir_paths_new(dir, NULL, true, true, false, false);
   if (l)
   {
      for (i = 0; i < l->size; i++)
      {
         if (path_is_directory(l->entries[i].name))
            rm_tree(l->entries[i].name);
         else
            filestream_delete(l->entries[i].name);
      }
      dir_listing_free(l);
   }
   path_rmdir(dir);
}

static void reserved_rom_folder(void)
{
   redirect("/roms/snes/Game", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate, ROOT "/states/snes/Game.state"));

   redirect("/roms/backups/Game", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate, ROOT "/states/Game.state"));

   redirect("/roms/Records/Game", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate, ROOT "/states/Game.state"));

   redirect("/roms/BACKUPS/Game", true);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Snes9x/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate, ROOT "/states/Snes9x/Game.state"));

   redirect("/roms/system/Game", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate, ROOT "/states/Game.state"));

   redirect("/roms/System/Game", true);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Snes9x/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate, ROOT "/states/Snes9x/Game.state"));

   redirect("/roms/cloud-sync/Game", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate, ROOT "/states/Game.state"));

   redirect("/roms/Cloud-Sync/Game", true);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Snes9x/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate, ROOT "/states/Snes9x/Game.state"));

   redirect("/roms/backups2/Game", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/backups2/Game.srm"));

   CHECK(!path_is_directory(ROOT "/saves/backups"));
   CHECK(!path_is_directory(ROOT "/saves/Records"));
   CHECK(!path_is_directory(ROOT "/states/backups"));
   CHECK(!path_is_directory(ROOT "/states/Records"));
   CHECK(!path_is_directory(ROOT "/saves/BACKUPS"));
   CHECK(!path_is_directory(ROOT "/states/BACKUPS"));
   CHECK(!path_is_directory(ROOT "/saves/system"));
   CHECK(!path_is_directory(ROOT "/states/system"));
   CHECK(!path_is_directory(ROOT "/saves/System"));
   CHECK(!path_is_directory(ROOT "/states/System"));
   CHECK(!path_is_directory(ROOT "/saves/cloud-sync"));
   CHECK(!path_is_directory(ROOT "/states/cloud-sync"));
   CHECK(!path_is_directory(ROOT "/saves/Cloud-Sync"));
   CHECK(!path_is_directory(ROOT "/states/Cloud-Sync"));
}

/* A core named as a folder the roots keep gets no folder of its own
 * under them, as a content folder of that name does not; under a
 * content folder its name is free. */
static void reserved_core_name(void)
{
   static const char *const names[] = { "System", "backups", "RECORDS",
      "Cloud-Sync" };
   static const char *const no_folder[] = { "/roms/backups/Game", "/Game" };
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(names); i++)
   {
      char dir[PATH_MAX_LENGTH];
      memset(&runloop_state, 0, sizeof(runloop_state));
      memset(&test_settings, 0, sizeof(test_settings));
      test_settings.bools.sort_savefiles_enable  = true;
      test_settings.bools.sort_savestates_enable = true;
      runloop_state.system.info.library_name     = names[i];
      strlcpy(runloop_state.runtime_content_path_basename,
            "/roms/snes/Game",
            sizeof(runloop_state.runtime_content_path_basename));
      runloop_path_set_redirect(&test_settings, ROOT "/saves",
            ROOT "/states");
      CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Game.srm"));
      CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/Game.state"));
      fill_pathname_join(dir, ROOT "/saves", names[i], sizeof(dir));
      CHECK(!path_is_directory(dir));
      fill_pathname_join(dir, ROOT "/states", names[i], sizeof(dir));
      CHECK(!path_is_directory(dir));
   }

   /* Sorted by content too, with no content folder to go under */
   for (i = 0; i < ARRAY_SIZE(no_folder); i++)
   {
      memset(&runloop_state, 0, sizeof(runloop_state));
      memset(&test_settings, 0, sizeof(test_settings));
      test_settings.bools.sort_savefiles_by_content_enable  = true;
      test_settings.bools.sort_savestates_by_content_enable = true;
      test_settings.bools.sort_savefiles_enable             = true;
      test_settings.bools.sort_savestates_enable            = true;
      runloop_state.system.info.library_name = "System";
      strlcpy(runloop_state.runtime_content_path_basename, no_folder[i],
            sizeof(runloop_state.runtime_content_path_basename));
      runloop_path_set_redirect(&test_settings, ROOT "/saves",
            ROOT "/states");
      CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Game.srm"));
      CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/Game.state"));
   }
   CHECK(!path_is_directory(ROOT "/saves/System"));
   CHECK(!path_is_directory(ROOT "/states/System"));

   memset(&runloop_state, 0, sizeof(runloop_state));
   memset(&test_settings, 0, sizeof(test_settings));
   test_settings.bools.sort_savefiles_by_content_enable  = true;
   test_settings.bools.sort_savestates_by_content_enable = true;
   test_settings.bools.sort_savefiles_enable             = true;
   test_settings.bools.sort_savestates_enable            = true;
   runloop_state.system.info.library_name = "System";
   strlcpy(runloop_state.runtime_content_path_basename, "/roms/snes/Game",
         sizeof(runloop_state.runtime_content_path_basename));
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
   CHECK(same_path(runloop_state.name.savefile,
         ROOT "/saves/snes/System/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
         ROOT "/states/snes/System/Game.state"));

   /* Beside the content; an archive member's old folder there is
    * looked for where its saves now go, with no core folder */
   CHECK(path_mkdir(ROOT "/roms/Disks/System"));
   CHECK(filestream_write_file(ROOT "/roms/Disks/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Disks/Game.state", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Disks/System/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Disks/System/Game.state",
         "x", 1));
   memset(&runloop_state, 0, sizeof(runloop_state));
   memset(&test_settings, 0, sizeof(test_settings));
   test_settings.bools.savefiles_in_content_dir  = true;
   test_settings.bools.savestates_in_content_dir = true;
   test_settings.bools.sort_savefiles_enable     = true;
   test_settings.bools.sort_savestates_enable    = true;
   runloop_state.system.info.library_name = "System";
   runloop_path_set_basename(ROOT "/roms/snes/Game.sfc");
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/snes/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
         ROOT "/roms/snes/Game.state"));
   CHECK(!path_is_directory(ROOT "/roms/snes/System"));
   runloop_path_set_basename(ROOT "/roms/pack.7z#Disks/Game.sfc");
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/Disks/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
         ROOT "/roms/Disks/Game.state"));
   CHECK(!path_is_directory(ROOT "/roms/System"));
   runloop_path_set_basename("");
   rm_tree(ROOT "/roms");
}

/* A content load: the paths, then the save list. */
static void load(const char *content)
{
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
   runloop_state.flags |= RUNLOOP_FLAG_USE_SRAM;
   strlcpy(runloop_state.runtime_content_path_basename, content,
         sizeof(runloop_state.runtime_content_path_basename));
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
   runloop_path_init_savefile(&runloop_state);
}

static void netplay_no_folder(void)
{
   CHECK(path_mkdir(ROOT "/saves/snes"));
   CHECK(filestream_write_file(ROOT "/saves/snes/.netplay", "x", 1));

   redirect("/roms/snes/Game", false);
   netplay_client    = true;
   saves_off_notices = 0;
   load("/roms/snes/Game");
   CHECK(runloop_state.flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED);
   CHECK(!(runloop_state.flags & RUNLOOP_FLAG_USE_SRAM));
   CHECK(saves_off_notices == 1);
   CHECK(!runloop_netplay_dir);

   /* The next content, not under netplay, saves again. */
   netplay_client = false;
   load("/roms/snes/Game");
   CHECK(!(runloop_state.flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED));
   CHECK(runloop_state.flags & RUNLOOP_FLAG_USE_SRAM);
   CHECK(saves_off_notices == 1);

   /* --sram-mode's own setting outlives the netplay session. */
   runloop_state.flags |= RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED;
   netplay_client       = true;
   load("/roms/snes/Game");
   netplay_client       = false;
   load("/roms/snes/Game");
   CHECK(runloop_state.flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED);
   CHECK(saves_off_notices == 1);

   /* A folder that can be made: saves on. */
   CHECK(filestream_delete(ROOT "/saves/snes/.netplay") == 0);
   runloop_state.flags &= ~RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED;
   netplay_client       = true;
   load("/roms/snes/Game");
   CHECK(path_is_directory(ROOT "/saves/snes/.netplay"));
   CHECK(!(runloop_state.flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED));
   CHECK(saves_off_notices == 1);
   /* In use until the next load, connected or not */
   CHECK(runloop_netplay_dir);
   netplay_client       = false;
   CHECK(runloop_netplay_dir);
   load("/roms/snes/Game");
   CHECK(!runloop_netplay_dir);
}

/* The configured roots are checked at each load: a missing folder is
 * made again when its parent is there; a missing parent (a card or a
 * share not there) uses the default folder for that load with one
 * notice, and makes nothing under it; with no default either, saves
 * are off for that load. */
static void folder_check_each_load(void)
{
   strlcpy(cfg_saves, ROOT "/card/RetroArch/saves", sizeof(cfg_saves));
   strlcpy(cfg_states, ROOT "/card/RetroArch/states", sizeof(cfg_states));
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SRAM], ROOT "/default/saves",
         sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SAVESTATE], ROOT "/default/states",
         sizeof(g_defaults.dirs[DEFAULT_DIR_SAVESTATE]));
   CHECK(path_mkdir(ROOT "/card/RetroArch/saves"));
   CHECK(path_mkdir(ROOT "/card/RetroArch/states"));
   CHECK(path_mkdir(ROOT "/default/saves"));
   CHECK(path_mkdir(ROOT "/default/states"));
   fallback_notices = missing_notices = 0;

   redirect("/roms/snes/Game", false);
   load("/roms/snes/Game");
   CHECK(same_path(runloop_state.name.savefile,
            ROOT "/card/RetroArch/saves/snes/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/card/RetroArch/states/snes/Game.state"));
   CHECK(fallback_notices == 0);

   /* The card goes away before the next load. */
   rm_tree(ROOT "/card/RetroArch");
   last_notice[0] = '\0';
   load("/roms/snes/Game");
   CHECK(same_path(runloop_state.name.savefile,
            ROOT "/default/saves/snes/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/default/states/snes/Game.state"));
   CHECK(fallback_notices == 1);
   CHECK(same_path(last_notice, "save fallback "
            ROOT "/card/RetroArch/saves " ROOT "/default/saves"));
   CHECK(same_path(last_log, "[SRAM] save fallback "
            ROOT "/card/RetroArch/saves " ROOT "/default/saves\n"));
   CHECK(runloop_state.flags & RUNLOOP_FLAG_USE_SRAM);
   CHECK(!path_is_directory(ROOT "/card/RetroArch"));

   /* Back, but only its parent: the folders are made again. */
   CHECK(path_mkdir(ROOT "/card/RetroArch"));
   load("/roms/snes/Game");
   CHECK(same_path(runloop_state.name.savefile,
            ROOT "/card/RetroArch/saves/snes/Game.srm"));
   CHECK(path_is_directory(ROOT "/card/RetroArch/states/snes"));
   CHECK(fallback_notices == 1);

   /* No default either: no saves, and nothing beside the content. */
   rm_tree(ROOT "/card");
   rm_tree(ROOT "/default");
   last_notice[0] = '\0';
   load("/roms/snes/Game");
   CHECK(runloop_state.flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED);
   CHECK(!(runloop_state.flags & RUNLOOP_FLAG_USE_SRAM));
   CHECK(missing_notices == 1);
   CHECK(same_path(last_notice, "save missing " ROOT "/card/RetroArch/saves"));
   CHECK(same_path(last_log, "[SRAM] save missing "
            ROOT "/card/RetroArch/saves\n"));
   CHECK(!same_path(runloop_state.name.savestate, "/roms/snes/Game.state"));
   CHECK(!path_is_directory(ROOT "/card"));
   recover_calls = 0;
   runloop_recover_save_files(true);
   CHECK(recover_calls == 1);

   /* A netplay client's save RAM is the host's: off, and not kept. */
   netplay_client    = true;
   saves_off_notices = 0;
   load("/roms/snes/Game");
   CHECK(runloop_state.flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED);
   /* The folder's notice already said saves are off */
   CHECK(saves_off_notices == 0);
   runloop_recover_save_files(true);
   CHECK(recover_calls == 1);
   CHECK(missing_notices == 2);
   netplay_client    = false;

   /* The card again: saves on. */
   CHECK(path_mkdir(ROOT "/card/RetroArch/saves"));
   CHECK(path_mkdir(ROOT "/card/RetroArch/states"));
   load("/roms/snes/Game");
   CHECK(!(runloop_state.flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED));
   CHECK(runloop_state.flags & RUNLOOP_FLAG_USE_SRAM);
   CHECK(missing_notices == 2);

   cfg_saves[0] = cfg_states[0] = '\0';
   g_defaults.dirs[DEFAULT_DIR_SRAM][0]      = '\0';
   g_defaults.dirs[DEFAULT_DIR_SAVESTATE][0] = '\0';
}

/* A member in a folder of an archive is named after the folder the
 * archive is in, as a loose file there would be. */
static void archive_member_folder(void)
{
   runloop_path_set_basename("/roms/snes/pack.7z#SNES/Game.sfc");
   CHECK(same_path(runloop_state.runtime_content_path_basename,
            "/roms/snes/Game"));
   runloop_path_set_basename("/roms/snes/pack.7z#Game.sfc");
   CHECK(same_path(runloop_state.runtime_content_path_basename,
            "/roms/snes/Game"));

   strlcpy(cfg_saves, ROOT "/saves", sizeof(cfg_saves));
   strlcpy(cfg_states, ROOT "/states", sizeof(cfg_states));
   memset(&test_settings, 0, sizeof(test_settings));
   test_settings.bools.sort_savefiles_by_content_enable = true;
   runloop_state.system.info.library_name = "Snes9x";
   runloop_path_set_basename("/roms/snes/pack.7z#Disks/Game.sfc");
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));
   CHECK(!path_is_directory(ROOT "/saves/Disks"));
}

/* The core's extensions, as runloop_event_init_core() passes them */
static const char *member_exts = "sfc|smc";

static void member_load(const char *content, bool per_core)
{
   memset(&runloop_state, 0, sizeof(runloop_state));
   memset(&test_settings, 0, sizeof(test_settings));
   test_settings.bools.sort_savefiles_by_content_enable  = true;
   test_settings.bools.sort_savestates_by_content_enable = true;
   test_settings.bools.sort_savefiles_enable             = per_core;
   runloop_state.system.info.library_name     = "Snes9x";
   runloop_state.system.info.valid_extensions = member_exts;
   runloop_path_set_basename(content);
   runloop_path_set_basename_kept(&runloop_state, content, member_exts);
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
}

/* Sorted by content, a member's saves were in the folder named after
 * its folder inside the archive. That folder stays in use, for saves
 * and states apart, while it has the game's and the new one has none. */
static void archive_member_old_folder(void)
{
   const char *member = ROOT "/roms/snes/pack.7z#Disks/Game.sfc";
   rm_tree(ROOT "/saves");
   rm_tree(ROOT "/states");
   CHECK(path_mkdir(ROOT "/saves/Disks/Snes9x"));
   CHECK(path_mkdir(ROOT "/states/Disks"));
   strlcpy(cfg_saves, ROOT "/saves", sizeof(cfg_saves));
   strlcpy(cfg_states, ROOT "/states", sizeof(cfg_states));

   CHECK(filestream_write_file(ROOT "/saves/Disks/Game.srm", "x", 1));
   member_load(member, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Disks/Game.srm"));
   CHECK(!path_is_directory(ROOT "/saves/snes"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/snes/Game.state"));

   CHECK(filestream_write_file(ROOT "/states/Disks/Game.state.auto", "x", 1));
   member_load(member, false);
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/Disks/Game.state"));
   CHECK(filestream_delete(ROOT "/states/Disks/Game.state.auto") == 0);
   CHECK(filestream_write_file(ROOT "/states/Disks/Game.state12", "x", 1));
   member_load(member, false);
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/Disks/Game.state"));
   CHECK(filestream_delete(ROOT "/states/Disks/Game.state12") == 0);
   CHECK(filestream_write_file(ROOT "/states/Disks/Game.state3.png", "x", 1));
   CHECK(filestream_write_file(ROOT "/states/Disks/Game2.state", "x", 1));
   member_load(member, false);
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/snes/Game.state"));

   CHECK(filestream_write_file(ROOT "/saves/Disks/Snes9x/Game.srm", "x", 1));
   member_load(member, true);
   CHECK(same_path(runloop_state.name.savefile,
            ROOT "/saves/Disks/Snes9x/Game.srm"));

   CHECK(path_mkdir(ROOT "/saves/snes"));
   CHECK(filestream_write_file(ROOT "/saves/snes/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/states/Disks/Game.state", "x", 1));
   CHECK(filestream_write_file(ROOT "/states/snes/Game.state.auto", "x", 1));
   member_load(member, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/snes/Game.state"));

   CHECK(filestream_delete(ROOT "/saves/snes/Game.srm") == 0);
   CHECK(filestream_delete(ROOT "/saves/Disks/Game.srm") == 0);
   member_load(member, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));

   /* Loose content, and a member in a folder the roots keep */
   CHECK(filestream_write_file(ROOT "/saves/Disks/Game.srm", "x", 1));
   member_load(ROOT "/roms/snes/Game.sfc", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));
   CHECK(path_mkdir(ROOT "/saves/system"));
   CHECK(filestream_write_file(ROOT "/saves/system/Game.srm", "x", 1));
   member_load(ROOT "/roms/snes/pack.7z#system/Game.sfc", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));

   /* Two folders down: named after the inner one */
   CHECK(path_mkdir(ROOT "/saves/B"));
   CHECK(filestream_write_file(ROOT "/saves/B/Game.srm", "x", 1));
   member_load(ROOT "/roms/snes/pack.7z#A/B/Game.sfc", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/B/Game.srm"));

   /* No content (a contentless start): nothing is looked for */
   CHECK(filestream_write_file(ROOT "/saves/Disks/.srm", "x", 1));
   member_load(member, false);
   runloop_state.runtime_content_path_basename[0] = '\0';
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/Snes9x.srm"));

   rm_tree(ROOT "/saves");
   rm_tree(ROOT "/states");
   CHECK(path_mkdir(ROOT "/saves"));
   CHECK(path_mkdir(ROOT "/states"));
}

/* A save item's file named after the game (ROOT_FRONTEND) keeps the
 * old folder in use as a .srm does; a state, a name with more than one
 * extension and another game's file do not. */
static void archive_member_old_folder_item(void)
{
   const char *member = ROOT "/roms/snes/pack.7z#Disks/Game.sfc";
   rm_tree(ROOT "/saves");
   rm_tree(ROOT "/states");
   CHECK(path_mkdir(ROOT "/saves/Disks"));
   CHECK(path_mkdir(ROOT "/states"));
   strlcpy(cfg_saves, ROOT "/saves", sizeof(cfg_saves));
   strlcpy(cfg_states, ROOT "/states", sizeof(cfg_states));

   CHECK(filestream_write_file(ROOT "/saves/Disks/Game.state", "x", 1));
   CHECK(filestream_write_file(ROOT "/saves/Disks/Game.flash.bak", "x", 1));
   CHECK(filestream_write_file(ROOT "/saves/Disks/Game2.flash", "x", 1));
   member_load(member, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));

   CHECK(filestream_write_file(ROOT "/saves/Disks/Game.flash", "x", 1));
   member_load(member, false);
   CHECK(same_path(runloop_state.name.savefile,
            ROOT "/saves/Disks/Game.srm"));

   rm_tree(ROOT "/saves");
   rm_tree(ROOT "/states");
   CHECK(path_mkdir(ROOT "/saves"));
   CHECK(path_mkdir(ROOT "/states"));
}

static void member_load_beside(const char *content, bool by_content,
      bool per_core)
{
   memset(&runloop_state, 0, sizeof(runloop_state));
   memset(&test_settings, 0, sizeof(test_settings));
   test_settings.bools.savefiles_in_content_dir          = true;
   test_settings.bools.savestates_in_content_dir         = true;
   test_settings.bools.sort_savefiles_by_content_enable  = by_content;
   test_settings.bools.sort_savestates_by_content_enable = by_content;
   test_settings.bools.sort_savefiles_enable             = per_core;
   test_settings.bools.sort_savestates_enable            = per_core;
   runloop_state.system.info.library_name     = "Snes9x";
   runloop_state.system.info.valid_extensions = member_exts;
   runloop_path_set_basename(content);
   runloop_path_set_basename_kept(&runloop_state, content, member_exts);
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
}

/* What shares the game's name beside the content is no save: the
 * archive, a playlist, a cue sheet or art. A core's own file is. */
static void archive_named_after_game(void)
{
   const char *member = ROOT "/probe/Game.zip#Disks/Game.sfc";
   rm_tree(ROOT "/probe");
   CHECK(path_mkdir(ROOT "/probe/Disks"));
   CHECK(filestream_write_file(ROOT "/probe/Disks/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/probe/Game.zip", "PK", 2));
   member_load_beside(member, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/probe/Disks/Game.srm"));
   CHECK(filestream_write_file(ROOT "/probe/Game.m3u", "x", 1));
   member_load_beside(member, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/probe/Disks/Game.srm"));
   CHECK(filestream_write_file(ROOT "/probe/Game.CUE", "x", 1));
   member_load_beside(member, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/probe/Disks/Game.srm"));
   CHECK(filestream_write_file(ROOT "/probe/Game.png", "x", 1));
   member_load_beside(member, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/probe/Disks/Game.srm"));
   CHECK(filestream_write_file(ROOT "/probe/Game.jpg", "x", 1));
   member_load_beside(member, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/probe/Disks/Game.srm"));

   /* Another kind of save in the new folder does not take over */
   CHECK(filestream_write_file(ROOT "/probe/Game.flash", "x", 1));
   member_load_beside(member, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/probe/Disks/Game.srm"));
   CHECK(filestream_delete(ROOT "/probe/Game.flash") == 0);

   /* A game of that name in the old folder is no save there: by the
    * core's extensions, and by the member's own */
   CHECK(filestream_delete(ROOT "/probe/Disks/Game.srm") == 0);
   CHECK(filestream_write_file(ROOT "/probe/Disks/Game.smc", "x", 1));
   member_load_beside(member, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/probe/Game.srm"));
   CHECK(filestream_delete(ROOT "/probe/Disks/Game.smc") == 0);
   CHECK(filestream_write_file(ROOT "/probe/Disks/Game.sfc", "x", 1));
   member_exts = NULL;
   member_load_beside(member, false, false);
   member_exts = "sfc|smc";
   CHECK(same_path(runloop_state.name.savefile, ROOT "/probe/Game.srm"));
   rm_tree(ROOT "/probe");
}

#define KIND_OLD ROOT "/kind/Disks/"
#define KIND_NEW ROOT "/kind/"

/* Game.<ext> in @dir for each of @exts ("srm|flash") */
static void kind_put(const char *dir, const char *exts)
{
   size_t i;
   char path[PATH_MAX_LENGTH];
   struct string_list *list = string_split(exts, "|");
   CHECK(list != NULL);
   for (i = 0; list && i < list->size; i++)
   {
      snprintf(path, sizeof(path), "%sGame.%s", dir, list->elems[i].data);
      CHECK(filestream_write_file(path, path, (int64_t)strlen(path)));
   }
   string_list_free(list);
}

static void kind_reset(void)
{
   rm_tree(ROOT "/kind");
   CHECK(path_mkdir(ROOT "/kind/Disks"));
   CHECK(filestream_write_file(ROOT "/kind/Game.zip", "PK", 2));
}

static bool kind_uses(const char *expected)
{
   member_load_beside(ROOT "/kind/Game.zip#Disks/Game.sfc", false, false);
   return same_path(runloop_state.name.savefile, expected);
}

/* The folder the member's save goes to, with these files in each */
#define KIND_ROW(olds, news, where) do { \
   kind_reset(); \
   kind_put(KIND_OLD, olds); \
   kind_put(KIND_NEW, news); \
   if (!kind_uses(where "Game.srm")) { \
      fprintf(stderr, "FAIL line %d: old [%s] new [%s] should use %s\n", \
            __LINE__, olds, news, where); \
      failures++; } } while (0)

/* Spellings differing in case are one file only where names ignore case */
#define KIND_ROW_CASE(olds, news) do { \
   if (srm_opens) KIND_ROW(olds, news, KIND_NEW); \
   else KIND_ROW(olds, news, KIND_OLD); } while (0)

static bool kind_srm_opens_any_case(void)
{
   kind_reset();
   CHECK(filestream_write_file(KIND_NEW "Game.SRM", "x", 1));
   return path_is_valid(KIND_NEW "Game.srm");
}

/* The new folder takes over with a .srm, or a save of a kind the old
 * folder has. What comes with a game is no save on either side. */
static void archive_same_kind_saves(void)
{
   static const char *const companions[] = {
      "ips", "bps", "ups", "xdelta", "txt", "nfo", "pdf", "xml", "sfv",
      "md5", "png", "jpg", "jpeg", "bmp", "webp", "tga", "cht", "lpl",
      "ldci", "replay", "replay3", "cue", "m3u", "IPS", "Txt", "REPLAY7"
   };
   /* Any of these can be a core's save */
   static const char *const kinds[] = {
      "flash", "eep", "rtc", "sav", "bin", "img", "iso", "sub", "dat"
   };
   /* An archive, and what the core takes as content */
   static const char *const skipped[] = { "7z", "zip", "smc", "sfc" };
   char olds[32];
   char news[32];
   size_t i;
   bool srm_opens = kind_srm_opens_any_case();

   KIND_ROW("srm", "srm", KIND_NEW);
   KIND_ROW("flash", "srm", KIND_NEW);
   KIND_ROW("srm|flash", "srm", KIND_NEW);
   KIND_ROW_CASE("flash", "SRM");
   KIND_ROW_CASE("srm", "SRM");
   KIND_ROW_CASE("SRM", "SRM");

   KIND_ROW("srm|flash", "flash", KIND_NEW);
   KIND_ROW("flash", "flash", KIND_NEW);
   KIND_ROW_CASE("FLASH", "flash");
   KIND_ROW_CASE("flash", "FLASH");
   KIND_ROW_CASE("srm|flash", "FLASH");

   KIND_ROW("srm", "flash", KIND_OLD);
   KIND_ROW("eep", "flash", KIND_OLD);

   for (i = 0; i < ARRAY_SIZE(companions); i++)
   {
      snprintf(olds, sizeof(olds), "srm|%s", companions[i]);
      KIND_ROW("srm", companions[i], KIND_OLD);
      KIND_ROW(olds, companions[i], KIND_OLD);
      snprintf(olds, sizeof(olds), "flash|%s", companions[i]);
      KIND_ROW(olds, companions[i], KIND_OLD);
      KIND_ROW(companions[i], "", KIND_NEW);
   }

   for (i = 0; i < ARRAY_SIZE(kinds); i++)
   {
      KIND_ROW(kinds[i], kinds[i], KIND_NEW);
      snprintf(olds, sizeof(olds), "srm|%s", kinds[i]);
      KIND_ROW(olds, kinds[i], KIND_NEW);
      /* Both orders: a listing may follow either */
      snprintf(news, sizeof(news), "SRM|%s", kinds[i]);
      KIND_ROW(kinds[i], news, KIND_NEW);
      snprintf(news, sizeof(news), "%s|SRM", kinds[i]);
      KIND_ROW(kinds[i], news, KIND_NEW);
   }

   /* Alike or not, one kind is one kind */
   kind_reset();
   CHECK(filestream_write_file(KIND_OLD "Game.flash", "same", 4));
   CHECK(filestream_write_file(KIND_NEW "Game.flash", "same", 4));
   CHECK(kind_uses(KIND_NEW "Game.srm"));

   /* A folder of that name is no save */
   kind_reset();
   kind_put(KIND_OLD, "srm");
   CHECK(path_mkdir(KIND_NEW "Game.srm"));
   CHECK(kind_uses(KIND_OLD "Game.srm"));

   /* Another game's, or not a save's name */
   kind_reset();
   kind_put(KIND_OLD, "flash");
   CHECK(filestream_write_file(KIND_NEW "Gaem.flash", "new", 3));
   CHECK(filestream_write_file(KIND_NEW "Game-flash", "new", 3));
   CHECK(filestream_write_file(KIND_NEW "Game2.srm", "new", 3));
   CHECK(kind_uses(KIND_OLD "Game.srm"));

   /* What the old folder's scan skips is no kind */
   KIND_ROW("flash|flash.bak", "flash.bak", KIND_OLD);
   KIND_ROW("flash|state1", "state1", KIND_OLD);
   KIND_ROW("state1", "", KIND_NEW);

   /* A state's name is lower case on every platform */
   KIND_ROW("flash|STATE1", "STATE1", KIND_NEW);
   KIND_ROW("STATE1", "", KIND_OLD);
   rm_tree(ROOT "/kind");

   /* Away from the content, where these name no other game */
   for (i = 0; i < ARRAY_SIZE(skipped); i++)
   {
      rm_tree(ROOT "/saves");
      CHECK(path_mkdir(ROOT "/saves/Disks"));
      CHECK(path_mkdir(ROOT "/saves/snes"));
      snprintf(olds, sizeof(olds), "flash|%s", skipped[i]);
      kind_put(ROOT "/saves/Disks/", olds);
      kind_put(ROOT "/saves/snes/", skipped[i]);
      member_load(ROOT "/roms/snes/pack.7z#Disks/Game.sfc", false);
      CHECK(same_path(runloop_state.name.savefile,
               ROOT "/saves/Disks/Game.srm"));
   }

   /* The .srm counts even in an extension the core takes as content */
   rm_tree(ROOT "/saves");
   CHECK(path_mkdir(ROOT "/saves/Disks"));
   CHECK(path_mkdir(ROOT "/saves/snes"));
   CHECK(filestream_write_file(ROOT "/saves/Disks/Game.flash", "x", 1));
   CHECK(filestream_write_file(ROOT "/saves/snes/Game.srm", "x", 1));
   member_exts = "sfc|smc|srm";
   member_load(ROOT "/roms/snes/pack.7z#Disks/Game.sfc", false);
   member_exts = "sfc|smc";
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));
   rm_tree(ROOT "/saves");
   CHECK(path_mkdir(ROOT "/saves"));
}

/* Beside the content, a member's folders were folders there too, with
 * each sorting's folder under them. */
static void archive_member_old_folder_beside(void)
{
   const char *member = ROOT "/roms/pack.7z#Disks/Game.sfc";
   CHECK(path_mkdir(ROOT "/roms/Disks/Disks/Snes9x"));
   CHECK(filestream_write_file(ROOT "/roms/Disks/Disks/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Disks/Disks/Game.state.auto",
            "x", 1));
   member_load_beside(member, true, false);
   CHECK(same_path(runloop_state.name.savefile,
            ROOT "/roms/Disks/Disks/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/roms/Disks/Disks/Game.state"));
   CHECK(!path_is_directory(ROOT "/roms/roms"));
   CHECK(filestream_write_file(ROOT "/roms/Disks/Disks/Snes9x/Game.srm",
            "x", 1));
   member_load_beside(member, true, true);
   CHECK(same_path(runloop_state.name.savefile,
            ROOT "/roms/Disks/Disks/Snes9x/Game.srm"));

   CHECK(path_mkdir(ROOT "/roms/A/B/B"));
   CHECK(filestream_write_file(ROOT "/roms/A/B/B/Game.srm", "x", 1));
   member_load_beside(ROOT "/roms/pack.7z#A/B/Game.sfc", true, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/A/B/B/Game.srm"));

   /* Sorted by core only */
   CHECK(path_mkdir(ROOT "/roms/Disks/Snes9x"));
   CHECK(filestream_write_file(ROOT "/roms/Disks/Snes9x/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Disks/Snes9x/Game.state3",
            "x", 1));
   member_load_beside(member, false, true);
   CHECK(same_path(runloop_state.name.savefile,
            ROOT "/roms/Disks/Snes9x/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/roms/Disks/Snes9x/Game.state"));
   CHECK(!path_is_directory(ROOT "/roms/Snes9x"));

   /* Not sorted; the new folder wins once it has a save too */
   CHECK(filestream_write_file(ROOT "/roms/Disks/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Disks/Game.state", "x", 1));
   member_load_beside(member, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/Disks/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/roms/Disks/Game.state"));
   CHECK(filestream_write_file(ROOT "/roms/Game.srm", "x", 1));
   member_load_beside(member, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/roms/Disks/Game.state"));

   rm_tree(ROOT "/roms");
   rm_tree(ROOT "/saves");
   rm_tree(ROOT "/states");
   CHECK(path_mkdir(ROOT "/saves"));
   CHECK(path_mkdir(ROOT "/states"));
}

/* Members of one archive with one name in different folders keep
 * their folders, so their saves stay apart; the others don't. */
static void archive_member_same_name(void)
{
   const char *usa = ROOT "/roms/snes/pack.7z#USA/Game.sfc";
   archive_members[0] = "USA/Game.sfc";
   archive_members[1] = "JPN/";
   archive_members[2] = "JPN/game.smc";
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/USA/Game.state"));
   member_load(ROOT "/roms/snes/pack.7z#JPN/game.smc", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/JPN/game.srm"));

   /* Beside the content, the folder is made */
   CHECK(path_mkdir(ROOT "/roms"));
   member_load_beside(ROOT "/roms/pack.7z#USA/Game.sfc", false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/USA/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/roms/USA/Game.state"));
   CHECK(path_is_directory(ROOT "/roms/USA"));

   /* One folder, another name, or a member with no folder */
   archive_members[2] = "USA/Game.smc";
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));
   archive_members[2] = "JPN/Other.sfc";
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));
   archive_members[2] = "Game.sfc";
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   member_load(ROOT "/roms/snes/pack.7z#Game.sfc", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/snes/Game.srm"));

   archive_members[0] = archive_members[1] = archive_members[2] = NULL;
   rm_tree(ROOT "/roms");
   rm_tree(ROOT "/saves");
   rm_tree(ROOT "/states");
   CHECK(path_mkdir(ROOT "/saves"));
   CHECK(path_mkdir(ROOT "/states"));
}

/* Beside the archive, a loose game of the name, or another archive's
 * member of it, keeps the folder too; past 32 archives there none is
 * listed and it is kept. The frontend's own files don't count, and an
 * archive that can't be listed changes nothing unless the folder is
 * there. */
static void archive_member_name_beside(void)
{
   char arc[PATH_MAX_LENGTH];
   unsigned i;
   const char *usa = ROOT "/roms/pack.7z#USA/Game.sfc";
   const char *up  = ROOT "/roms/pack.7z#../up/Game.sfc";
   archive_members[0] = "USA/Game.sfc";
   CHECK(path_mkdir(ROOT "/roms"));
   CHECK(filestream_write_file(ROOT "/roms/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Game.state1", "x", 1));
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/roms/Game.srm"));

   /* Only content the core takes counts, or the member's own kind */
   CHECK(filestream_write_file(ROOT "/roms/Game.bkr", "x", 1));
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/roms/Game.srm"));
   CHECK(filestream_write_file(ROOT "/roms/game.smc", "x", 1));
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   member_exts = NULL;
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/roms/Game.srm"));
   member_exts = "sfc|smc";
   CHECK(filestream_delete(ROOT "/roms/game.smc") == 0);

   CHECK(filestream_write_file(ROOT "/roms/other.zip", "x", 1));
   other_members[0] = "JPN/GAME.sfc";
   archive_lists = 0;
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   CHECK(archive_lists == 2);
   other_members[0] = "Other.sfc";
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/roms/Game.srm"));

   for (i = 1; i < 32; i++)
   {
      snprintf(arc, sizeof(arc), ROOT "/roms/a%02u.zip", i);
      CHECK(filestream_write_file(arc, "x", 1));
   }
   archive_lists = 0;
   member_load(usa, false);
   CHECK(archive_lists == 33);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/roms/Game.srm"));
   /* Kept once a 33rd comes; a save made without the folder is left
    * where it is */
   CHECK(filestream_write_file(ROOT "/saves/roms/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/a32.7z", "x", 1));
   archive_lists = 0;
   member_load(usa, false);
   CHECK(archive_lists == 1);
   CHECK(same_path(runloop_state.runtime_content_path_basename,
            ROOT "/roms/USA/Game"));
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   member_load_beside(usa, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/USA/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/roms/USA/Game.state"));
   CHECK(path_is_valid(ROOT "/saves/roms/Game.srm"));
   CHECK(filestream_delete(ROOT "/saves/roms/Game.srm") == 0);

   rm_tree(ROOT "/roms");
   CHECK(path_mkdir(ROOT "/roms"));
   archive_members[1] = "JPN/Game.sfc";
   rm_tree(ROOT "/saves/USA");
   archive_unreadable = true;
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/roms/Game.srm"));
   CHECK(path_mkdir(ROOT "/saves/USA"));
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   /* Its content folder gone too */
   rm_tree(ROOT "/roms");
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   CHECK(path_mkdir(ROOT "/roms"));
   archive_unreadable = false;

#ifdef _WIN32
   /* Its own archive, named in another case */
   CHECK(filestream_write_file(ROOT "/roms/PACK.7z", "x", 1));
   archive_members[1] = NULL;
   other_members[0]   = "USA/Game.sfc";
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/roms/Game.srm"));
   CHECK(filestream_delete(ROOT "/roms/PACK.7z") == 0);
   archive_members[1] = "JPN/Game.sfc";
#endif

   /* A folder that climbs out is one in the archive's; "Vol..2" is as it
    * is */
   archive_members[0] = "../up/Game.sfc";
   member_load_beside(up, false, false);
   CHECK(same_path(runloop_state.runtime_content_path_basename,
            climb_path(ROOT "/roms/pack_7z____up_@/Game", up)));
   CHECK(path_is_directory(climb_path(ROOT "/roms/pack_7z____up_@", up)));
   CHECK(!path_is_directory(ROOT "/up"));
   archive_members[0] = "Vol..2/Game.sfc";
   member_load_beside(ROOT "/roms/pack.7z#Vol..2/Game.sfc", false, false);
   CHECK(path_is_directory(ROOT "/roms/Vol..2"));

   archive_members[0] = archive_members[1] = other_members[0] = NULL;
   rm_tree(ROOT "/roms");
   rm_tree(ROOT "/saves");
   rm_tree(ROOT "/states");
   CHECK(path_mkdir(ROOT "/saves"));
   CHECK(path_mkdir(ROOT "/states"));
}

/* A kept folder of ".." is one named after the archive under the save and
 * state roots, never outside them; a ROM given by a relative path keeps what
 * its ".." gives. Beside the content, sorting makes none outside. */
static void archive_member_name_climbs(void)
{
   const char *top = ROOT "/roms/pack.7z#../Game.sfc";
   const char *up  = ROOT "/roms/pack.7z#../up/Game.sfc";
   archive_members[0] = "../Game.sfc";
   archive_members[1] = "JPN/Game.sfc";
   CHECK(path_mkdir(ROOT "/roms"));
   member_load(top, false);
   CHECK(runloop_archive_kept);
   CHECK(same_path(runloop_state.name.savefile,
            climb_path(ROOT "/saves/pack_7z____@/Game.srm", top)));
   CHECK(same_path(runloop_state.name.savestate,
            climb_path(ROOT "/states/pack_7z____@/Game.state", top)));
   member_load(top, true);
   CHECK(same_path(runloop_state.name.savefile,
            climb_path(ROOT "/saves/pack_7z____@/Snes9x/Game.srm", top)));

   member_load("../Game.sfc", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/../Game.srm"));

   archive_members[0] = "../up/Game.sfc";
   member_load_beside(up, false, true);
   CHECK(!path_is_directory(ROOT "/up"));
   member_load_beside(up, true, false);
   CHECK(!path_is_directory(ROOT "/up"));
   netplay_client = true;
   member_load_beside(up, false, false);
   netplay_client = false;
   CHECK(!path_is_directory(ROOT "/up"));
   CHECK(!runloop_netplay_saves_off);
   CHECK(same_path(runloop_state.name.savefile,
            climb_path(ROOT "/roms/pack_7z____up_@/.netplay/Game.srm", up)));
   runloop_netplay_saves_off = false;

   archive_members[0] = archive_members[1] = NULL;
   rm_tree(ROOT "/up");
   rm_tree(ROOT "/roms");
   rm_tree(ROOT "/saves");
   rm_tree(ROOT "/states");
   CHECK(path_mkdir(ROOT "/saves"));
   CHECK(path_mkdir(ROOT "/states"));
}

/* A member kept apart from a game of its name never takes that game's
 * saves where the name without its folders puts them: a loose game's,
 * a root member's, or a sibling's from before this member was added.
 * Its own start in its folder; theirs are left as they are. */
static void archive_member_kept_apart(void)
{
   char arc[PATH_MAX_LENGTH];
   unsigned i;
   const char *usa = ROOT "/roms/pack.7z#USA/Game.sfc";
   CHECK(path_mkdir(ROOT "/roms"));
   CHECK(path_mkdir(ROOT "/saves/roms"));
   CHECK(path_mkdir(ROOT "/states/roms"));
   CHECK(filestream_write_file(ROOT "/saves/roms/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/states/roms/Game.state", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Game.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Game.state", "x", 1));
   archive_members[0] = "USA/Game.sfc";

   CHECK(filestream_write_file(ROOT "/roms/Game.sfc", "x", 1));
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/USA/Game.state"));
   member_load_beside(usa, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/USA/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/roms/USA/Game.state"));
   CHECK(filestream_delete(ROOT "/roms/Game.sfc") == 0);

   archive_members[1] = "Game.sfc";
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   member_load_beside(usa, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/USA/Game.srm"));

   archive_members[1] = "JPN/Game.sfc";
   member_load(ROOT "/roms/pack.7z#JPN/Game.sfc", false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/JPN/Game.srm"));
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   CHECK(path_is_valid(ROOT "/saves/roms/Game.srm"));

   /* An archive of its name, not opened; with 32 more beside it */
   archive_members[1] = NULL;
   CHECK(filestream_write_file(ROOT "/roms/Game.zip", "x", 1));
   archive_lists = 0;
   member_load(usa, false);
   CHECK(archive_lists == 1);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   for (i = 1; i <= 32; i++)
   {
      snprintf(arc, sizeof(arc), ROOT "/roms/a%02u.zip", i);
      CHECK(filestream_write_file(arc, "x", 1));
   }
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   member_load_beside(usa, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/USA/Game.srm"));

   archive_members[0] = archive_members[1] = NULL;
   rm_tree(ROOT "/roms");
   rm_tree(ROOT "/saves");
   rm_tree(ROOT "/states");
   CHECK(path_mkdir(ROOT "/saves"));
   CHECK(path_mkdir(ROOT "/states"));
}

/* With the archive's folder unlisted, a member uses the folder a kept
 * name gives it only when that folder is there (a clash was seen),
 * else goes without it as when nothing clashes. A loose game of its
 * name keeps its own saves. */
static void archive_member_unlisted(void)
{
   const char *usa = ROOT "/roms/pack.7z#USA/Game.sfc";
   archive_members[0] = "USA/Game.sfc";
   CHECK(path_mkdir(ROOT "/roms"));
   CHECK(filestream_write_file(ROOT "/roms/Game.sfc", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Game.srm", "x", 1));
   roms_unlistable = true;

   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/roms/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/roms/Game.state"));
   member_load_beside(usa, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/Game.srm"));
   CHECK(!path_is_directory(ROOT "/roms/USA"));

   CHECK(path_mkdir(ROOT "/saves/USA"));
   CHECK(path_mkdir(ROOT "/states/USA"));
   member_load(usa, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/saves/USA/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/states/USA/Game.state"));

   /* Beside the content: the loose game's save is not the member's */
   CHECK(path_mkdir(ROOT "/roms/USA"));
   member_load_beside(usa, false, false);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/USA/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/roms/USA/Game.state"));
   roms_unlistable = false;
   member_load_beside(usa, false, false);
   CHECK(runloop_archive_kept);
   CHECK(same_path(runloop_state.name.savefile, ROOT "/roms/USA/Game.srm"));

   archive_members[0] = NULL;
   rm_tree(ROOT "/roms");
   rm_tree(ROOT "/saves");
   rm_tree(ROOT "/states");
   CHECK(path_mkdir(ROOT "/saves"));
   CHECK(path_mkdir(ROOT "/states"));
}

/* Netplay's saves-off from the last load is undone before the folder
 * check, so a root gone at this load still turns saves off. One
 * redirect: load()'s second one would hide the order. */
static void netplay_then_folder_gone(void)
{
   rm_tree(ROOT "/card");
   strlcpy(cfg_saves, ROOT "/card/saves", sizeof(cfg_saves));
   strlcpy(cfg_states, ROOT "/states", sizeof(cfg_states));
   CHECK(path_mkdir(ROOT "/card/saves/snes"));
   CHECK(filestream_write_file(ROOT "/card/saves/snes/.netplay", "x", 1));
   redirect("/roms/snes/Game", false);
   netplay_client = true;
   load("/roms/snes/Game");
   netplay_client = false;
   CHECK(runloop_netplay_saves_off);

   rm_tree(ROOT "/card");
   runloop_path_set_redirect(&test_settings, ROOT "/saves", ROOT "/states");
   CHECK(runloop_save_roots[0] == RUNLOOP_SAVE_ROOT_NONE);
   CHECK(runloop_save_folder_off);
   CHECK(runloop_state.flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED);

   cfg_saves[0] = cfg_states[0] = '\0';
}

/* A netplay client with no usable save root makes no ".netplay"
 * chain under the missing parent, and its saves are off as a client's:
 * the host's save RAM goes to no recovery file. */
static void netplay_folder_gone(void)
{
   rm_tree(ROOT "/card");
   strlcpy(cfg_saves, ROOT "/card/saves", sizeof(cfg_saves));
   strlcpy(cfg_states, ROOT "/states", sizeof(cfg_states));
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SRAM], ROOT "/default/saves",
         sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   redirect("/roms/snes/Game", false);
   netplay_client = true;
   load("/roms/snes/Game");
   netplay_client = false;
   CHECK(!path_is_directory(ROOT "/card"));
   CHECK(!path_is_directory(ROOT "/default"));
   CHECK(!runloop_save_folder_off);
   CHECK(runloop_netplay_saves_off);
   CHECK(runloop_state.flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED);

   cfg_saves[0] = cfg_states[0] = '\0';
   g_defaults.dirs[DEFAULT_DIR_SRAM][0] = '\0';
}

/* A savestate folder not found has its own notice, naming the folders;
 * a save folder not found comes first, with the save notice. */
static void state_folder_notice(void)
{
   rm_tree(ROOT "/card");
   rm_tree(ROOT "/default");
   strlcpy(cfg_saves, ROOT "/saves", sizeof(cfg_saves));
   strlcpy(cfg_states, ROOT "/card/states", sizeof(cfg_states));
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SAVESTATE], ROOT "/default/states",
         sizeof(g_defaults.dirs[DEFAULT_DIR_SAVESTATE]));
   fallback_notices = missing_notices = 0;
   redirect("/roms/snes/Game", false);

   last_notice[0] = '\0';
   load("/roms/snes/Game");
   CHECK(same_path(last_notice, "state missing " ROOT "/card/states"));
   CHECK(!(runloop_state.flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED));

   CHECK(path_mkdir(ROOT "/default/states"));
   last_notice[0] = '\0';
   load("/roms/snes/Game");
   CHECK(same_path(last_notice, "state fallback "
            ROOT "/card/states " ROOT "/default/states"));
   CHECK(fallback_notices == 0 && missing_notices == 0);

   strlcpy(cfg_saves, ROOT "/card/saves", sizeof(cfg_saves));
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SRAM], ROOT "/default/saves",
         sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   CHECK(path_mkdir(ROOT "/default/saves"));
   last_notice[0] = '\0';
   load("/roms/snes/Game");
   CHECK(same_path(last_notice, "save fallback "
            ROOT "/card/saves " ROOT "/default/saves"));
   CHECK(fallback_notices == 1);

   rm_tree(ROOT "/default");
   cfg_saves[0] = cfg_states[0] = '\0';
   g_defaults.dirs[DEFAULT_DIR_SRAM][0]      = '\0';
   g_defaults.dirs[DEFAULT_DIR_SAVESTATE][0] = '\0';
}

/* Sync waits while a main config folder is missing, whichever folder
 * the game uses: an override's or -s's, or the content's. Only a
 * replaced main folder has the notice; a replaced override folder
 * does not pause. */
static void pause_follows_main_folder(void)
{
   rm_tree(ROOT "/card");
   rm_tree(ROOT "/default");
   CHECK(path_mkdir(ROOT "/card/saves"));
   CHECK(path_mkdir(ROOT "/other/saves"));
   CHECK(path_mkdir(ROOT "/default/saves"));
   CHECK(path_mkdir(ROOT "/default/states"));
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SRAM], ROOT "/default/saves",
         sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SAVESTATE], ROOT "/default/states",
         sizeof(g_defaults.dirs[DEFAULT_DIR_SAVESTATE]));
   strlcpy(base_saves, ROOT "/card/saves", sizeof(base_saves));
   strlcpy(base_states, ROOT "/default/states", sizeof(base_states));
   cfg_states[0] = '\0';
   redirect("/roms/snes/Game", false);
   test_settings.bools.cloud_sync_enable = true;
   fallback_notices = sync_notices = 0;

   /* An override's folder gone */
   strlcpy(cfg_saves, ROOT "/gone/saves", sizeof(cfg_saves));
   sync_paused = true;
   load("/roms/snes/Game");
   CHECK(same_path(live_saves, ROOT "/default/saves"));
   CHECK(fallback_notices == 1);
   CHECK(!sync_paused);
   CHECK(sync_notices == 0);

   /* The main folder gone, an override's in use */
   rm_tree(ROOT "/card");
   strlcpy(cfg_saves, ROOT "/other/saves", sizeof(cfg_saves));
   load("/roms/snes/Game");
   CHECK(same_path(live_saves, ROOT "/other/saves"));
   CHECK(sync_paused);
   CHECK(sync_notices == 0);

   /* and in use */
   strlcpy(cfg_saves, ROOT "/card/saves", sizeof(cfg_saves));
   sync_paused = false;
   load("/roms/snes/Game");
   CHECK(same_path(live_saves, ROOT "/default/saves"));
   CHECK(sync_paused);
   CHECK(sync_notices == 1);

   /* Saves beside the content, then -s */
   test_settings.bools.savefiles_in_content_dir = true;
   sync_paused = false;
   load("/roms/snes/Game");
   CHECK(sync_paused);
   test_settings.bools.savefiles_in_content_dir = false;
   cli_save_path = true;
   sync_paused   = false;
   load("/roms/snes/Game");
   CHECK(sync_paused);
   CHECK(sync_notices == 1);

   CHECK(path_mkdir(ROOT "/card/saves"));
   load("/roms/snes/Game");
   CHECK(!sync_paused);
   cli_save_path = false;

   rm_tree(ROOT "/card");
   rm_tree(ROOT "/other");
   rm_tree(ROOT "/default");
   cfg_saves[0] = cfg_states[0] = '\0';
   base_saves[0] = base_states[0] = '\0';
   g_defaults.dirs[DEFAULT_DIR_SRAM][0]      = '\0';
   g_defaults.dirs[DEFAULT_DIR_SAVESTATE][0] = '\0';
}

/* Checked again where a main folder may have been made or set (Apple
 * makes the default folders after the config load), the state folder
 * as much as the save folder, and logged once for each folder the
 * pause waits on: a playlist redirects for each entry. */
static void pause_checked_again(void)
{
   rm_tree(ROOT "/main");
   CHECK(path_mkdir(ROOT "/main/saves"));
   strlcpy(base_saves, ROOT "/main/saves", sizeof(base_saves));
   strlcpy(base_states, ROOT "/main/states", sizeof(base_states));
   pause_logs  = 0;
   sync_paused = false;

   runloop_save_base_check();
   CHECK(sync_paused);
   CHECK(pause_logs == 1);
   redirect("/roms/snes/Game", false);
   redirect("/roms/snes/Other", false);
   CHECK(sync_paused);
   CHECK(pause_logs == 1);

   CHECK(path_mkdir(ROOT "/main/states"));
   runloop_save_base_check();
   CHECK(!sync_paused);
   CHECK(pause_logs == 1);

   rm_tree(ROOT "/main/states");
   runloop_save_base_check();
   CHECK(sync_paused);
   CHECK(pause_logs == 2);
   strlcpy(base_states, ROOT "/main/other", sizeof(base_states));
   runloop_save_base_check();
   CHECK(sync_paused);
   CHECK(pause_logs == 3);

   rm_tree(ROOT "/main");
   base_saves[0] = base_states[0] = '\0';
   runloop_save_base_check();
   CHECK(!sync_paused);
}

static unsigned kept_flushes;
void event_flush_kept_save_files(bool sram_used, bool compress_files)
{
   (void)compress_files;
   if (sram_used)
      kept_flushes++;
}

/* Saving off for want of a folder is save_e2e's folder_off_recovers;
 * here only whether it is asked for. */
void event_recover_save_files(bool sync)
{
   (void)sync;
   recover_calls++;
}

void event_seed_recovered_save_files(void) { }

bool event_save_files_recovered(void)
{
   return false;
}

static void request_save_files(void *data)
{
   (void)data;
   runloop_request_save_files();
}

static void save_files_request(void)
{
   sthread_t *t;
   memset(&runloop_state, 0, sizeof(runloop_state));
   runloop_state.flags |= RUNLOOP_FLAG_USE_SRAM;
   kept_flushes = 0;
   runloop_take_save_files_request();
   CHECK(kept_flushes == 0);
   t = sthread_create(request_save_files, NULL);
   CHECK(t != NULL);
   if (t)
      sthread_join(t);
   CHECK(kept_flushes == 0);
   runloop_take_save_files_request();
   CHECK(kept_flushes == 1);
   runloop_take_save_files_request();
   CHECK(kept_flushes == 1);
}

/* A relative configured root is under the config file's folder,
 * wherever RetroArch was started from. */
static void relative_root(void)
{
   config_loaded(ROOT "/cfg/retroarch.cfg");
   strlcpy(cfg_saves, "saves", sizeof(cfg_saves));
   strlcpy(cfg_states, "states", sizeof(cfg_states));
   CHECK(path_mkdir(ROOT "/cfg"));
   fallback_notices = missing_notices = 0;

   redirect("/roms/snes/Game", false);
   load("/roms/snes/Game");
   CHECK(same_path(runloop_state.name.savefile,
            ROOT "/cfg/saves/snes/Game.srm"));
   CHECK(same_path(runloop_state.name.savestate,
            ROOT "/cfg/states/snes/Game.state"));
   CHECK(fallback_notices == 0 && missing_notices == 0);
   CHECK(!path_is_directory("saves"));

   config_loaded("");
   cfg_saves[0] = cfg_states[0] = '\0';
}

/* Not relative, or no config file: as written */
static void relative_root_kept(void)
{
   static const char *kept[] = {
      "", "default", "sd:/saves", "C:foo", "/saves",
#ifdef _WIN32
      "\\saves", "C:\\saves",
#endif
   };
   char s[DIR_MAX_LENGTH];
   size_t i;
   config_loaded(ROOT "/cfg/retroarch.cfg");
   for (i = 0; i < ARRAY_SIZE(kept); i++)
   {
      strlcpy(s, kept[i], sizeof(s));
      runloop_save_root_resolve(s, sizeof(s));
      if (!string_is_equal(s, kept[i]))
      {
         fprintf(stderr, "FAIL kept \"%s\": \"%s\"\n", kept[i], s);
         failures++;
      }
   }
   config_loaded("");
   strlcpy(s, "saves", sizeof(s));
   runloop_save_root_resolve(s, sizeof(s));
   CHECK(string_is_equal(s, "saves"));
}

/* A folder that does not fit under the config file's stays as written,
 * logged once, never cut. */
static void relative_root_too_long(void)
{
   char cfg[DIR_MAX_LENGTH + 16];
   char s[DIR_MAX_LENGTH];
   char big[PATH_MAX_LENGTH];
   size_t i = strlcpy(cfg, ROOT "/", sizeof(cfg));
   for (; i < DIR_MAX_LENGTH - 5; i++)
      cfg[i] = 'a';
   strlcpy(cfg + i, "/r.cfg", sizeof(cfg) - i);
   config_loaded(cfg);

   last_log[0] = '\0';
   strlcpy(s, "saves", sizeof(s));
   runloop_save_root_resolve(s, sizeof(s));
   CHECK(string_is_equal(s, "saves"));
   CHECK(strstr(last_log, "\"saves\"") != NULL);
   last_log[0] = '\0';
   runloop_save_root_resolve(s, sizeof(s));
   CHECK(string_is_equal(s, "saves"));
   CHECK(!*last_log);

   /* config_load_file's buffer has room for it */
   strlcpy(big, "saves", sizeof(big));
   runloop_save_root_resolve(big, sizeof(big));
   CHECK(strlen(big) == i + 1 + strlen("saves"));

   /* Longer than the resolver's copy */
   config_loaded(ROOT "/cfg/retroarch.cfg");
   memset(big, 'b', DIR_MAX_LENGTH + 8);
   big[DIR_MAX_LENGTH + 8] = '\0';
   runloop_save_root_resolve(big, sizeof(big));
   CHECK(strlen(big) == DIR_MAX_LENGTH + 8 && *big == 'b');
   config_loaded("");
}

/* A relative main folder gone: sync pauses and says so, as for an
 * absolute one. The notice names the folder resolved; the log line
 * names it as written too. */
static void relative_root_gone(void)
{
   CHECK(path_mkdir(ROOT "/cfg"));
   CHECK(path_mkdir(ROOT "/default/saves"));
   CHECK(path_mkdir(ROOT "/default/states"));
   config_loaded(ROOT "/cfg/retroarch.cfg");
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SRAM], ROOT "/default/saves",
         sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SAVESTATE], ROOT "/default/states",
         sizeof(g_defaults.dirs[DEFAULT_DIR_SAVESTATE]));
   /* As config_load_file sets them */
   strlcpy(cfg_saves, "../card/saves", sizeof(cfg_saves));
   strlcpy(base_saves, cfg_saves, sizeof(base_saves));
   runloop_save_root_resolve(base_saves, sizeof(base_saves));
   strlcpy(base_states, ROOT "/default/states", sizeof(base_states));
   cfg_states[0] = '\0';
   redirect("/roms/snes/Game", false);
   fallback_notices = missing_notices = sync_notices = 0;

   last_notice[0] = last_log[0] = '\0';
   load("/roms/snes/Game");
   CHECK(fallback_notices == 1);
   CHECK(same_path(last_notice, "save fallback " ROOT "/cfg/../card/saves "
            ROOT "/default/saves"));
   CHECK(same_path(last_log, "[SRAM] save fallback " ROOT "/cfg/../card/saves "
            ROOT "/default/saves (\"../card/saves\" -> \""
            ROOT "/cfg/../card/saves\")\n"));

   test_settings.bools.cloud_sync_enable = true;
   sync_paused = false;
   load("/roms/snes/Game");
   CHECK(fallback_notices == 2);
   CHECK(sync_paused);
   CHECK(sync_notices == 1);
   test_settings.bools.cloud_sync_enable = false;

   rm_tree(ROOT "/default");
   last_notice[0] = '\0';
   load("/roms/snes/Game");
   CHECK(missing_notices == 1);
   CHECK(same_path(last_notice, "save missing " ROOT "/cfg/../card/saves"));

   rm_tree(ROOT "/cfg");
   config_loaded("");
   cfg_saves[0] = '\0';
   base_saves[0] = base_states[0] = '\0';
   g_defaults.dirs[DEFAULT_DIR_SRAM][0]      = '\0';
   g_defaults.dirs[DEFAULT_DIR_SAVESTATE][0] = '\0';
}

/* "Save Configuration As" names another config file without loading
 * it: a relative root stays where it is, with the folder sync walks,
 * until a config is loaded again. */
static void relative_root_save_as(void)
{
   CHECK(path_mkdir(ROOT "/cfg/saves"));
   CHECK(path_mkdir(ROOT "/cfg/states"));
   CHECK(path_mkdir(ROOT "/cfg/config"));
   config_loaded(ROOT "/cfg/retroarch.cfg");
   strlcpy(cfg_saves, "saves", sizeof(cfg_saves));
   strlcpy(cfg_states, "states", sizeof(cfg_states));
   strlcpy(base_saves, cfg_saves, sizeof(base_saves));
   runloop_save_root_resolve(base_saves, sizeof(base_saves));
   strlcpy(base_states, cfg_states, sizeof(base_states));
   runloop_save_root_resolve(base_states, sizeof(base_states));
   redirect("/roms/snes/Game", false);
   fallback_notices = missing_notices = 0;
   load("/roms/snes/Game");
   CHECK(same_path(live_saves, ROOT "/cfg/saves"));

   strlcpy(test_config_path, ROOT "/cfg/config/mine.cfg",
         sizeof(test_config_path));
   sync_paused = false;
   load("/roms/snes/Game");
   CHECK(same_path(live_saves, base_saves));
   CHECK(same_path(live_states, base_states));
   CHECK(!path_is_directory(ROOT "/cfg/config/saves"));
   CHECK(!sync_paused);
   CHECK(fallback_notices == 0 && missing_notices == 0);

   config_loaded(ROOT "/cfg/config/mine.cfg");
   load("/roms/snes/Game");
   CHECK(same_path(live_saves, ROOT "/cfg/config/saves"));

   rm_tree(ROOT "/cfg");
   config_loaded("");
   cfg_saves[0] = cfg_states[0] = '\0';
   base_saves[0] = base_states[0] = '\0';
}

/* @rom loaded alone, or as console 1 of a session with @first */
static void session_load(const char *first, const char *rom,
      const char *core, bool by_content, bool per_core, bool beside,
      bool takes_archives)
{
   const char *content = first ? first : rom;
   free(runloop_state.consoles[1].savefile);
   free(runloop_state.consoles[1].savefile_dir);
   memset(&runloop_state, 0, sizeof(runloop_state));
   memset(&test_settings, 0, sizeof(test_settings));
   test_settings.bools.savefiles_in_content_dir         = beside;
   test_settings.bools.sort_savefiles_by_content_enable = by_content;
   test_settings.bools.sort_savefiles_enable            = per_core;
   runloop_state.system.info.library_name     = core;
   runloop_state.system.info.valid_extensions = member_exts;
   runloop_state.system.info.block_extract    = takes_archives;
   runloop_path_set_basename(content);
   if (takes_archives)
      runloop_path_set_basename_to_archive(&runloop_state);
   else
      runloop_path_set_basename_kept(&runloop_state, content, member_exts);
   session_roms[0]    = first;
   session_roms[1]    = rom;
   core_session_count = first ? 2 : 0;
   runloop_path_set_redirect(&test_settings,
         cli_save_path ? cfg_saves : ROOT "/saves", ROOT "/states");
   core_session_count = 0;
}

/* Console 1 of a session keeps its save where its ROM alone does, and its
 * own folder is beside that save. */
static void session_as_alone(void)
{
   static const struct
   {
      const char *rom;
      const char *core;
      bool by_content, per_core, beside, takes_archives;
   } cases[] = {
      /* names the save folder keeps for itself */
      { ROOT "/roms/backups/Game.sfc", "Snes9x", true, false, false, false },
      { ROOT "/roms/snes/Game.sfc", "system", false, true, false, false },
      { ROOT "/roms/snes/Game.sfc", "system", true, true, false, false },
      /* a save in the folder an archive's once named, and none there */
      { ROOT "/roms/pack.7z#Disks/Old.sfc", "Snes9x", true, false, false, false },
      { ROOT "/roms/pack.7z#Disks/Old.sfc", "Snes9x", false, false, true, false },
      { ROOT "/roms/pack.7z#Disks/New.sfc", "Snes9x", true, true, false, false },
      /* one name in two folders of the archive */
      { ROOT "/roms/pack.7z#USA/Game.sfc", "Snes9x", true, false, false, false },
      { ROOT "/roms/pack.7z#USA/Game.sfc", "Snes9x", false, false, true, false },
      /* a core that takes the archive itself */
      { ROOT "/roms/pack.7z#Disks/Old.sfc", "Snes9x", true, false, false, true }
   };
   size_t i;
   char alone[PATH_MAX_LENGTH];
   char dir[PATH_MAX_LENGTH];
   const runloop_console_t *rec = &runloop_state.consoles[1];

   archive_members[0] = "USA/Game.sfc";
   archive_members[1] = "JPN/Game.sfc";
   archive_members[2] = "Disks/Old.sfc";
   archive_members[3] = "Disks/New.sfc";
   strlcpy(cfg_saves, ROOT "/saves", sizeof(cfg_saves));
   CHECK(path_mkdir(ROOT "/saves/Disks"));
   CHECK(path_mkdir(ROOT "/roms/Disks"));
   CHECK(filestream_write_file(ROOT "/saves/Disks/Old.srm", "x", 1));
   CHECK(filestream_write_file(ROOT "/roms/Disks/Old.srm", "x", 1));
   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      session_load(NULL, cases[i].rom, cases[i].core, cases[i].by_content,
            cases[i].per_core, cases[i].beside, cases[i].takes_archives);
      strlcpy(alone, runloop_state.name.savefile, sizeof(alone));
      fill_pathname_basedir(dir, alone, sizeof(dir));
      fill_pathname_join(dir, dir, "player2", sizeof(dir));
      session_load(ROOT "/roms/First.sfc", cases[i].rom, cases[i].core,
            cases[i].by_content, cases[i].per_core, cases[i].beside,
            cases[i].takes_archives);
      if (     !rec->savefile || !same_path(rec->savefile, alone)
            || !rec->savefile_dir || !same_path(rec->savefile_dir, dir)
            || !path_is_directory(dir) || rec->failed)
      {
         printf("FAIL session case %u: \"%s\", \"%s\", alone \"%s\"\n",
               (unsigned)i, rec->savefile ? rec->savefile : "",
               rec->savefile_dir ? rec->savefile_dir : "", alone);
         failures++;
      }
   }
   for (i = 0; i < ARRAY_SIZE(archive_members); i++)
      archive_members[i] = NULL;
   rm_tree(ROOT "/roms");
   rm_tree(ROOT "/saves");
   CHECK(path_mkdir(ROOT "/saves"));
}

/* Nothing but the ROM, save and state folders is in ROOT */
static bool outside_clean(void)
{
   size_t i;
   bool clean             = true;
   struct dir_listing *in = dir_paths_new(ROOT, NULL, true, true, false,
         false);
   for (i = 0; in && i < in->size; i++)
   {
      const char *name = path_basename_nocompression(in->entries[i].name);
      if (     !string_is_equal(name, "roms")
            && !string_is_equal(name, "saves")
            && !string_is_equal(name, "states"))
         clean = false;
   }
   dir_listing_free(in);
   return clean;
}

static void climb_dirs(void)
{
   rm_tree(ROOT);
   CHECK(path_mkdir(ROOT "/roms"));
   CHECK(path_mkdir(ROOT "/saves"));
   CHECK(path_mkdir(ROOT "/states"));
   strlcpy(cfg_saves, ROOT "/saves", sizeof(cfg_saves));
   strlcpy(cfg_states, ROOT "/states", sizeof(cfg_states));
}

/* @rom's save alone and as console 1 of a session is in @dir (with "@" as
 * climb_path() has it), and nothing is made outside the ROM and save folders */
static bool climb_case(const char *rom, bool by_content, bool per_core,
      bool beside, const char *dir)
{
   char save[PATH_MAX_LENGTH];
   char player[PATH_MAX_LENGTH];
   bool ok;
   runloop_console_t *rec = &runloop_state.consoles[1];
   dir = climb_path(dir, rom);
   fill_pathname_join(save, dir, "Game.srm", sizeof(save));
   fill_pathname_join(player, dir, "player2", sizeof(player));
   session_load(NULL, rom, "Snes9x", by_content, per_core, beside, false);
   ok = same_path(runloop_state.name.savefile, save);
   if (!ok)
      fprintf(stderr, "alone: \"%s\", not \"%s\"\n",
            runloop_state.name.savefile, save);
   session_load(ROOT "/roms/First.sfc", rom, "Snes9x", by_content,
         per_core, beside, false);
   if (     rec->failed
         || !rec->savefile || !same_path(rec->savefile, save)
         || !rec->savefile_dir || !same_path(rec->savefile_dir, player)
         || !path_is_directory(player))
   {
      fprintf(stderr, "session: \"%s\", not \"%s\"\n",
            rec->savefile ? rec->savefile : "", save);
      ok = false;
   }
   free(rec->savefile);
   free(rec->savefile_dir);
   rec->savefile = rec->savefile_dir = NULL;
   return ok;
}

/* A kept folder that climbs out of the archive's is one folder there named
 * after the archive and it, with every sorting: no save, player or core
 * folder is outside. */
static void archive_member_climbs_sorted(void)
{
   static const struct
   {
      const char *rom;
      bool by_content, per_core, beside;
      const char *dir;
   } cases[] = {
      { "../Game.sfc",    false, false, true,  "/roms/pack_7z____@" },
      { "../Game.sfc",    true,  false, true,  "/roms/pack_7z____@/pack_7z____@" },
      { "../Game.sfc",    false, true,  true,  "/roms/pack_7z____@/Snes9x" },
      { "../Game.sfc",    true,  true,  true,
         "/roms/pack_7z____@/pack_7z____@/Snes9x" },
      { "../Game.sfc",    true,  false, false, "/saves/pack_7z____@" },
      { "../Game.sfc",    false, true,  false, "/saves/Snes9x" },
      { "../Game.sfc",    true,  true,  false, "/saves/pack_7z____@/Snes9x" },
      { "../up/Game.sfc", false, false, true,  "/roms/pack_7z____up_@" },
      { "../up/Game.sfc", true,  false, true,
         "/roms/pack_7z____up_@/pack_7z____up_@" },
      { "../up/Game.sfc", false, true,  true,  "/roms/pack_7z____up_@/Snes9x" },
      { "../up/Game.sfc", true,  true,  true,
         "/roms/pack_7z____up_@/pack_7z____up_@/Snes9x" },
      { "../up/Game.sfc", true,  false, false, "/saves/pack_7z____up_@" },
      { "../up/Game.sfc", false, true,  false, "/saves/Snes9x" },
      { "../up/Game.sfc", true,  true,  false, "/saves/pack_7z____up_@/Snes9x" },
      { "a/.././../b/Game.sfc", false, false, true,
         "/roms/pack_7z_a_________b_@" },
      { ".././Game.sfc",  true,  false, false, "/saves/pack_7z______@" }
   };
   size_t i;
   char rom[PATH_MAX_LENGTH];
   char dir[PATH_MAX_LENGTH];
   archive_members[1] = "JPN/Game.sfc";
   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      climb_dirs();
      archive_members[0] = cases[i].rom;
      snprintf(rom, sizeof(rom), ROOT "/roms/pack.7z#%s", cases[i].rom);
      snprintf(dir, sizeof(dir), ROOT "%s", cases[i].dir);
      if (     !climb_case(rom, cases[i].by_content, cases[i].per_core,
               cases[i].beside, dir)
            || !outside_clean())
      {
         printf("FAIL climbing case %u\n", (unsigned)i);
         failures++;
      }
   }
   archive_members[0] = archive_members[1] = NULL;

   /* An archive whose name is ".." but for its extension */
   climb_dirs();
   other_members[0] = "../Game.sfc";
   other_members[1] = "JPN/Game.sfc";
   CHECK(climb_case(ROOT "/roms/...zip#../Game.sfc", true, false, false,
            ROOT "/saves/___zip____@"));
   CHECK(outside_clean());
   other_members[0] = other_members[1] = NULL;
}

/* A letter often enough for a folder's name to be cut */
#define A6   "AAAAAA"
#define A54  A6 A6 A6 A6 A6 A6 A6 A6 A6
#define A234 A54 A54 A54 A54 A6 A6 A6

/* The members of one archive that have one file name have a save each,
 * beside the content and sorted by content, with the others' there: also
 * when their folders read alike with a "_" for each "." and slash, or are
 * too long for a name, which is cut before a whole UTF-8 character. */
static void archive_member_climbs_apart(void)
{
   static const struct
   {
      const char *member;
      const char *beside;
      const char *sorted;
   } cases[] = {
      { "Game.sfc",          "/roms",    "/saves/roms" },
      { "up/Game.sfc",       "/roms/up", "/saves/up" },
      { "../Game.sfc",       "/roms/pack_7z____@", "/saves/pack_7z____@" },
      { "../../Game.sfc",
         "/roms/pack_7z_______@", "/saves/pack_7z_______@" },
      { "../up/Game.sfc",
         "/roms/pack_7z____up_@", "/saves/pack_7z____up_@" },
      { "../../up/Game.sfc",
         "/roms/pack_7z_______up_@", "/saves/pack_7z_______up_@" },
      { "x/../Game.sfc",
         "/roms/pack_7z_x____@", "/saves/pack_7z_x____@" },
      { "../x/Game.sfc",
         "/roms/pack_7z____x_@", "/saves/pack_7z____x_@" },
      { "../up.x/Game.sfc",
         "/roms/pack_7z____up_x_@", "/saves/pack_7z____up_x_@" },
      { "../up/x/Game.sfc",
         "/roms/pack_7z____up_x_@", "/saves/pack_7z____up_x_@" },
      { "../a.b/Game.sfc",
         "/roms/pack_7z____a_b_@", "/saves/pack_7z____a_b_@" },
      { "../a/b/Game.sfc",
         "/roms/pack_7z____a_b_@", "/saves/pack_7z____a_b_@" },
      { "../a_b/Game.sfc",
         "/roms/pack_7z____a_b_@", "/saves/pack_7z____a_b_@" }
#ifndef _WIN32
      /* Too long a path there */
      ,
      { "../" A234 "AAA/x/Game.sfc",
         "/roms/pack_7z____" A234 "A_@", "/saves/pack_7z____" A234 "A_@" },
      { "../" A234 "AAA/y/Game.sfc",
         "/roms/pack_7z____" A234 "A_@", "/saves/pack_7z____" A234 "A_@" },
      { "../" A234 "\303\251x/Game.sfc",
         "/roms/pack_7z____" A234 "_@", "/saves/pack_7z____" A234 "_@" },
      { "../" A234 "\303\251y/Game.sfc",
         "/roms/pack_7z____" A234 "_@", "/saves/pack_7z____" A234 "_@" }
#endif
   };
   size_t i, k;
   char rom[PATH_MAX_LENGTH];
   char dir[PATH_MAX_LENGTH];
   archive_members[1] = "JPN/Game.sfc";
   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      bool ok;
      climb_dirs();
      CHECK(path_mkdir(ROOT "/roms/x"));
      for (k = 0; k < 2 * ARRAY_SIZE(cases); k++)
      {
         if (k / 2 == i)
            continue;
         snprintf(dir, sizeof(dir), ROOT "%s",
               (k & 1) ? cases[k / 2].sorted : cases[k / 2].beside);
         snprintf(rom, sizeof(rom), "/pack.7z#%s", cases[k / 2].member);
         strlcpy(dir, climb_path(dir, rom), sizeof(dir));
         CHECK(path_mkdir(dir));
         strlcat(dir, "/Game.srm", sizeof(dir));
         CHECK(filestream_write_file(dir, "x", 1));
      }
      archive_members[0] = cases[i].member;
      snprintf(rom, sizeof(rom), ROOT "/roms/pack.7z#%s", cases[i].member);
      snprintf(dir, sizeof(dir), ROOT "%s", cases[i].beside);
      ok = climb_case(rom, false, false, true, dir);
      snprintf(dir, sizeof(dir), ROOT "%s", cases[i].sorted);
      if (     !climb_case(rom, true, false, false, dir) || !ok
            || !outside_clean())
      {
         printf("FAIL apart case %u\n", (unsigned)i);
         failures++;
      }
   }
   archive_members[0] = archive_members[1] = NULL;
}

/* An archive's name in another case gives a folder that differs in its
 * readable part only: where the file system ignores case it is one folder,
 * as the archive is one file. A member's folder in another case is another
 * member's. */
static void archive_member_climbs_case(void)
{
   const char *lower = ROOT "/roms/pack.7z#../up/Game.sfc";
   climb_dirs();
   archive_members[0] = other_members[0] = "../up/Game.sfc";
   archive_members[1] = other_members[1] = "JPN/Game.sfc";
   CHECK(climb_case(lower, false, false, true,
            ROOT "/roms/pack_7z____up_@"));
   CHECK(climb_case(ROOT "/roms/PACK.7z#../up/Game.sfc", false, false, true,
            climb_path(ROOT "/roms/PACK_7z____up_@", lower)));
   archive_members[0] = "../UP/Game.sfc";
   CHECK(climb_case(ROOT "/roms/pack.7z#../UP/Game.sfc", false, false, true,
            ROOT "/roms/pack_7z____UP_@"));
   CHECK(outside_clean());
   archive_members[0] = archive_members[1] = NULL;
   other_members[0] = other_members[1] = NULL;
}

/* One member spelled with either slash, where both are, has one save;
 * elsewhere "\" is a letter, and the members are two. */
static void archive_member_climbs_slash(void)
{
   const char *dir   = ROOT "/roms/pack_7z_______up_@";
   const char *slash = ROOT "/roms/pack.7z#../../up/Game.sfc";
   const char *mixed = ROOT "/roms/pack.7z#../..\\up/Game.sfc";
   climb_dirs();
   archive_members[0] = "../../up/Game.sfc";
   archive_members[1] = "../..\\up/Game.sfc";
   archive_members[2] = "JPN/Game.sfc";
   CHECK(climb_case(slash, false, false, true, dir));
   CHECK(climb_case(mixed, false, false, true, climb_path(dir,
               PATH_CHAR_IS_SLASH('\\') ? slash : mixed)));
#ifdef _WIN32
   CHECK(climb_case(ROOT "\\roms\\pack.7z#..\\..\\up\\Game.sfc", false, false,
            true, climb_path(dir, slash)));
#endif
   CHECK(outside_clean());
   archive_members[0] = archive_members[1] = archive_members[2] = NULL;
}

/* With the archive or its folder unlisted, a folder outside is no sign of
 * a clash, as one the archive names is. */
static void archive_member_climbs_unlisted(void)
{
   const char *rom = ROOT "/roms/pack.7z#../Game.sfc";
   const char *up  = ROOT "/roms/pack.7z#../up/Game.sfc";
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      climb_dirs();
      archive_members[0] = "../Game.sfc";
      archive_unreadable = !pass;
      roms_unlistable    = pass != 0;
      CHECK(climb_case(rom, true, false, false, ROOT "/saves/roms"));
      CHECK(climb_case(rom, false, false, true, ROOT "/roms"));
      CHECK(outside_clean());
      CHECK(path_mkdir(ROOT "/up"));
      archive_members[0] = "../up/Game.sfc";
      CHECK(climb_case(up, false, false, true, ROOT "/roms"));
      CHECK(!path_is_directory(ROOT "/up/player2"));

      /* Its folder from when it was listed, and a save from outside */
      CHECK(path_mkdir(climb_path(ROOT "/roms/pack_7z____up_@", up)));
      CHECK(climb_case(up, false, false, true, ROOT "/roms/pack_7z____up_@"));
      archive_members[0] = "../Game.sfc";
      CHECK(path_mkdir(climb_path(ROOT "/saves/pack_7z____@", rom)));
      CHECK(climb_case(rom, true, false, false, ROOT "/saves/pack_7z____@"));
      rm_tree(climb_path(ROOT "/saves/pack_7z____@", rom));
      rm_tree(ROOT "/saves/roms");
      CHECK(filestream_write_file(ROOT "/Game.srm", "x", 1));
      CHECK(climb_case(rom, true, false, false, ROOT "/saves/.."));
   }
   archive_unreadable = roms_unlistable = false;
   archive_members[0] = NULL;
}

/* A save a climbing folder once put outside stays in use there, kept name
 * or not, until the new folder has one; what else is there, also of the
 * game's name, does not count. States go by their own. */
static void archive_member_climbs_old(void)
{
   const char *rom = ROOT "/roms/pack.7z#../Game.sfc";
   const char *up  = ROOT "/roms/pack.7z#../up/Game.sfc";
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      const char *clash = pass ? NULL : "JPN/Game.sfc";
      climb_dirs();
      archive_members[0] = "../up/Game.sfc";
      archive_members[1] = clash;
      CHECK(path_mkdir(ROOT "/up"));
      CHECK(filestream_write_file(ROOT "/up/Other.srm", "x", 1));
      CHECK(filestream_write_file(ROOT "/up/Game.gba", "x", 1));
      CHECK(filestream_write_file(ROOT "/up/Game.state", "x", 1));
      CHECK(climb_case(up, false, false, true,
               clash ? ROOT "/roms/pack_7z____up_@" : ROOT "/roms"));
      CHECK(!path_is_directory(ROOT "/up/player2"));
      member_load_beside(up, false, false);
      CHECK(same_path(runloop_state.name.savestate,
               ROOT "/roms/../up/Game.state"));
      CHECK(same_path(runloop_state.name.savefile, climb_path(clash
               ? ROOT "/roms/pack_7z____up_@/Game.srm"
               : ROOT "/roms/Game.srm", up)));
      CHECK(filestream_write_file(ROOT "/up/Game.rtc", "x", 1));
      CHECK(climb_case(up, false, false, true, ROOT "/roms/../up"));
      CHECK(filestream_delete(ROOT "/up/Game.rtc") == 0);
      CHECK(filestream_write_file(ROOT "/up/Game.srm", "x", 1));
      CHECK(climb_case(up, false, false, true, ROOT "/roms/../up"));
      CHECK(path_mkdir(ROOT "/up/Snes9x"));
      CHECK(filestream_write_file(ROOT "/up/Snes9x/Game.srm", "x", 1));
      CHECK(climb_case(up, false, true, true, ROOT "/roms/../up/Snes9x"));
      CHECK(path_mkdir(climb_path(ROOT "/roms/pack_7z____up_@", up)));
      CHECK(filestream_write_file(climb_path(clash
                  ? ROOT "/roms/pack_7z____up_@/Game.srm"
                  : ROOT "/roms/Game.srm", up), "x", 1));
      CHECK(climb_case(up, false, false, true,
               clash ? ROOT "/roms/pack_7z____up_@" : ROOT "/roms"));

      climb_dirs();
      archive_members[0] = "../Game.sfc";
      CHECK(filestream_write_file(ROOT "/Game.srm", "x", 1));
      CHECK(climb_case(rom, false, false, true, ROOT "/roms/.."));
      CHECK(climb_case(rom, true, false, false, ROOT "/saves/.."));
      CHECK(filestream_delete(ROOT "/Game.srm") == 0);
      CHECK(climb_case(rom, true, false, false,
               clash ? ROOT "/saves/pack_7z____@" : ROOT "/saves/roms"));
   }
   archive_members[0] = archive_members[1] = NULL;
   climb_dirs();
}

/* Another game's save in a folder named after the archive without its
 * extension is not the member's: an extracted copy's, beside the archive,
 * one of a folder in the archive, or, sorted by content, one of the ROM
 * folder. The member keeps its own outside, and without one starts new. */
static void archive_member_climbs_taken(void)
{
   static const struct
   {
      const char *rom;
      const char *clash;
      const char *loose;
      const char *other;
      bool by_content;
      const char *old;
      const char *dir;
   } cases[] = {
      { "/roms/pack.7z", "JPN/Game.sfc", "/roms/pack/Game.sfc", "/roms/pack",
         false, "/roms/..", "/roms/pack_7z____@" },
      { "/roms/pack.7z", NULL, "/roms/pack/Game.sfc", "/roms/pack",
         false, "/roms/..", "/roms" },
      { "/roms/pack.7z", "pack/Game.sfc", NULL, "/roms/pack",
         false, "/roms/..", "/roms/pack_7z____@" },
      { "/roms/pack/pack.7z", "Game.sfc", NULL, "/saves/pack",
         true, "/saves/..", "/saves/pack_7z____@" }
   };
   size_t i;
   unsigned pass;
   char rom[PATH_MAX_LENGTH];
   char path[PATH_MAX_LENGTH];
   archive_members[0] = "../Game.sfc";
   for (i = 0; i < ARRAY_SIZE(cases); i++)
      for (pass = 0; pass < 2; pass++)
      {
         climb_dirs();
         archive_members[1] = cases[i].clash;
         CHECK(path_mkdir(ROOT "/roms/pack"));
         if (cases[i].loose)
         {
            snprintf(path, sizeof(path), ROOT "%s", cases[i].loose);
            CHECK(filestream_write_file(path, "x", 1));
         }
         snprintf(path, sizeof(path), ROOT "%s", cases[i].other);
         CHECK(path_mkdir(path));
         strlcat(path, "/Game.srm", sizeof(path));
         CHECK(filestream_write_file(path, "x", 1));
         if (pass)
            CHECK(filestream_write_file(ROOT "/Game.srm", "x", 1));
         snprintf(rom, sizeof(rom), ROOT "%s#../Game.sfc", cases[i].rom);
         snprintf(path, sizeof(path), ROOT "%s",
               pass ? cases[i].old : cases[i].dir);
         if (     !climb_case(rom, cases[i].by_content, false,
                  !cases[i].by_content, path)
               || (!pass && !outside_clean()))
         {
            printf("FAIL taken case %u, pass %u\n", (unsigned)i, pass);
            failures++;
         }
      }
   archive_members[0] = archive_members[1] = NULL;
   climb_dirs();
}

/* A folder in the archive kept in the member's name that climbs out is
 * never made outside, for console 1 too. */
static void session_folder_outside(void)
{
   const char *rom              = ROOT "/roms/pack.7z#../up/Game.sfc";
   const runloop_console_t *rec = &runloop_state.consoles[1];
   char alone[PATH_MAX_LENGTH];

   archive_members[0] = "../up/Game.sfc";
   archive_members[1] = "JPN/Game.sfc";
   CHECK(path_mkdir(ROOT "/roms"));
   session_load(NULL, rom, "Snes9x", false, false, true, false);
   strlcpy(alone, runloop_state.name.savefile, sizeof(alone));
   CHECK(!path_is_directory(ROOT "/up"));
   session_load(ROOT "/roms/First.sfc", rom, "Snes9x", false, false, true,
         false);
   CHECK(!rec->failed && rec->savefile && same_path(rec->savefile, alone));
   CHECK(!path_is_directory(ROOT "/up"));

   /* Sorted by content, a kept ".." is named after the archive */
   archive_members[0] = "../Game.sfc";
   session_load(ROOT "/roms/First.sfc", ROOT "/roms/pack.7z#../Game.sfc",
         "Snes9x", true, false, false, false);
   CHECK(!rec->failed && rec->savefile
         && same_path(rec->savefile, climb_path(
               ROOT "/saves/pack_7z____@/Game.srm",
               ROOT "/roms/pack.7z#../Game.sfc")));
   archive_members[0] = archive_members[1] = NULL;
   rm_tree(ROOT "/up");
   rm_tree(ROOT "/roms");
   rm_tree(ROOT "/saves");
   CHECK(path_mkdir(ROOT "/saves"));
}

/* With no folder to save in, console 1's saves are off as console 0's are:
 * the session goes on, named in the folder that is gone, and nothing is
 * made there. A folder that stands in is used, and a console whose own
 * folder can't be made in a good one ends the session. */
static void session_no_folder(void)
{
   const char *first            = ROOT "/roms/First.sfc";
   const char *rom              = ROOT "/roms/snes/Second.sfc";
   const runloop_console_t *rec = &runloop_state.consoles[1];
   unsigned pass;

   rm_tree(ROOT "/card");
   strlcpy(cfg_saves, ROOT "/card/saves", sizeof(cfg_saves));
   for (pass = 0; pass < 2; pass++)
   {
      /* -s names a folder no load checks */
      cli_save_path = pass != 0;
      session_load(first, rom, "Snes9x", !pass, !pass, false, false);
      CHECK(runloop_save_folder_off == !pass);
      CHECK(!rec->failed);
      CHECK(rec->savefile
            && same_path(rec->savefile, ROOT "/card/saves/Second.srm"));
      CHECK(rec->savefile_dir
            && same_path(rec->savefile_dir, ROOT "/card/saves/player2"));
      CHECK(!path_is_directory(ROOT "/card"));
   }
   cli_save_path = false;

   strlcpy(g_defaults.dirs[DEFAULT_DIR_SRAM], ROOT "/standin",
         sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   session_load(first, rom, "Snes9x", true, false, false, false);
   CHECK(rec->savefile && !rec->failed
         && same_path(rec->savefile, ROOT "/standin/snes/Second.srm"));
   CHECK(path_is_directory(ROOT "/standin/snes/player2"));
   CHECK(!path_is_directory(ROOT "/card"));
   g_defaults.dirs[DEFAULT_DIR_SRAM][0] = '\0';

   strlcpy(cfg_saves, ROOT "/saves", sizeof(cfg_saves));
   CHECK(filestream_write_file(ROOT "/saves/player2", "x", 1));
   session_load(first, rom, "Snes9x", false, false, false, false);
   CHECK(rec->failed && !rec->savefile);

   rm_tree(ROOT "/standin");
   rm_tree(ROOT "/saves");
   CHECK(path_mkdir(ROOT "/saves"));
}

int main(void)
{
   rm_tree(ROOT);
   CHECK(path_mkdir(ROOT "/saves"));
   CHECK(path_mkdir(ROOT "/states"));
   strlcpy(cfg_saves, ROOT "/saves", sizeof(cfg_saves));
   strlcpy(cfg_states, ROOT "/states", sizeof(cfg_states));
   reserved_rom_folder();
   reserved_core_name();
   netplay_no_folder();
   folder_check_each_load();
   archive_member_folder();
   archive_member_old_folder();
   archive_member_old_folder_item();
   archive_member_old_folder_beside();
   archive_named_after_game();
   archive_same_kind_saves();
   archive_member_same_name();
   archive_member_name_beside();
   archive_member_name_climbs();
   archive_member_kept_apart();
   archive_member_unlisted();
   netplay_then_folder_gone();
   netplay_folder_gone();
   state_folder_notice();
   pause_follows_main_folder();
   pause_checked_again();
   save_files_request();
   relative_root();
   relative_root_kept();
   relative_root_too_long();
   relative_root_gone();
   relative_root_save_as();
   session_as_alone();
   session_folder_outside();
   archive_member_climbs_sorted();
   archive_member_climbs_apart();
   archive_member_climbs_case();
   archive_member_climbs_slash();
   archive_member_climbs_unlisted();
   archive_member_climbs_old();
   archive_member_climbs_taken();
   session_no_folder();
   rm_tree(ROOT);
   puts(failures ? "FAIL save_paths_test" : "PASS save_paths_test");
   return failures ? 1 : 0;
}
