/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: GPL-3.0-or-later */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "platform_ps3_paths.h"
#include "../../defaults.h"
#include "../../file_path_special.h"

/* Builds under another title ID keep their users' data apart. */
#ifndef PS3_USER_DIR_NAME
#define PS3_USER_DIR_NAME "retroarch"
#endif

/* name: below the user directory. legacy: below USRDIR in the shared
 * layout, NULL where that layout left the directory unset. migrate:
 * copied to a user on their first boot. */
static const struct
{
   const char *name;
   const char *legacy;
   const char *setting;
   enum default_dirs dir;
   bool migrate;
} ps3_user_dirs[] = {
   { "config", "config", "rgui_config_directory", DEFAULT_DIR_MENU_CONFIG, true },
   { "remaps", "remaps", "input_remapping_directory", DEFAULT_DIR_REMAP, true },
   { "savefiles", "savefiles", "savefile_directory", DEFAULT_DIR_SRAM, true },
   { "savestates", "savestates", "savestate_directory", DEFAULT_DIR_SAVESTATE, true },
   { "screenshots", NULL, "screenshot_directory", DEFAULT_DIR_SCREENSHOT, false },
   { "playlists", "playlists", "playlist_directory", DEFAULT_DIR_PLAYLIST, true },
   { "", NULL, "content_favorites_directory", DEFAULT_DIR_CONTENT_FAVORITES, false },
   { "", "", "content_history_directory", DEFAULT_DIR_CONTENT_HISTORY, false },
   { "", NULL, "content_image_history_directory", DEFAULT_DIR_CONTENT_IMAGE_HISTORY, false },
   { "", NULL, "content_music_history_directory", DEFAULT_DIR_CONTENT_MUSIC_HISTORY, false },
   { "", NULL, "content_video_history_directory", DEFAULT_DIR_CONTENT_VIDEO_HISTORY, false },
   { "autoconfig", "autoconfig", "joypad_autoconfig_dir", DEFAULT_DIR_AUTOCONFIG, true },
   { "cache", NULL, "cache_directory", DEFAULT_DIR_CACHE, false },
   { "logs", "logs", "log_dir", DEFAULT_DIR_LOGS, false },
   { "records_config", NULL, "recording_config_directory", DEFAULT_DIR_RECORD_CONFIG, false },
   { "records", NULL, "recording_output_directory", DEFAULT_DIR_RECORD_OUTPUT, false }
};

/* Set to "" so they follow the directories above */
static const char *const ps3_user_files[] = {
   "content_history_path",
   "content_favorites_path",
   "content_image_history_path",
   "content_music_history_path",
   "content_video_history_path",
   "core_options_path",
   "runtime_log_directory"
};

/* Kept beside retroarch.cfg in the shared layout */
static const char *const ps3_legacy_root_files[] = {
   FILE_PATH_CORE_OPTIONS_CONFIG,
   FILE_PATH_CONTENT_HISTORY,
   FILE_PATH_CONTENT_FAVORITES,
   FILE_PATH_CONTENT_IMAGE_HISTORY,
   FILE_PATH_CONTENT_MUSIC_HISTORY,
   FILE_PATH_CONTENT_VIDEO_HISTORY,
   "retroarch-keychain.cfg",
   "retroarch-keychain.key"
};

#define PS3_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PS3_COPY_DEPTH 8

bool ps3_user_paths_init(unsigned user_id)
{
   char user_dir[128];
   size_t i;

   if (!user_id || user_id > 99999999)
      return false;

   snprintf(user_dir, sizeof(user_dir),
         "/dev_hdd0/home/%08u/" PS3_USER_DIR_NAME, user_id);
   for (i = 0; i < PS3_ARRAY_SIZE(ps3_user_dirs); i++)
      fill_pathname_join(g_defaults.dirs[ps3_user_dirs[i].dir], user_dir,
            ps3_user_dirs[i].name, sizeof(g_defaults.dirs[0]));
   fill_pathname_join(g_defaults.path_config, user_dir,
         FILE_PATH_MAIN_CONFIG, sizeof(g_defaults.path_config));
   return true;
}

void ps3_legacy_paths_init(const char *root)
{
   size_t i;

   for (i = 0; i < PS3_ARRAY_SIZE(ps3_user_dirs); i++)
   {
      char *dir = g_defaults.dirs[ps3_user_dirs[i].dir];
      if (!ps3_user_dirs[i].legacy)
         *dir = '\0';
      else if (!*ps3_user_dirs[i].legacy)
         strlcpy(dir, root, sizeof(g_defaults.dirs[0]));
      else
         fill_pathname_join(dir, root, ps3_user_dirs[i].legacy,
               sizeof(g_defaults.dirs[0]));
   }
   fill_pathname_join(g_defaults.path_config, root,
         FILE_PATH_MAIN_CONFIG, sizeof(g_defaults.path_config));
}

/* Whether a path setting points at personal data: unset, or inside
 * root. With no root, every value does. */
static bool ps3_path_is_personal(const config_file_t *config,
      const char *key, const char *root)
{
   const struct config_entry_list *entry;
   size_t len;

   if (!root)
      return true;
   if (   !(entry = config_get_entry(config, key))
       || !entry->value || !*entry->value
       || string_is_equal(entry->value, "default"))
      return true;
   len = strlen(root);
   return !strncmp(entry->value, root, len)
      && (   entry->value[len] == '/' || entry->value[len] == '\\'
          || !entry->value[len]);
}

/* A copy of path with its includes flattened and its personal paths
 * moved to the user's directories */
static config_file_t *ps3_config_rebased(const char *path, const char *root)
{
   struct config_file_entry entry;
   config_file_t *source;
   config_file_t *config;
   size_t i;

   if (!(source = config_file_new_from_path_to_string(path)))
      return NULL;
   if (!(config = config_file_new_alloc()))
   {
      config_file_free(source);
      return NULL;
   }

   if (config_get_entry_list_head(source, &entry))
      do
      {
         if (   entry.key && entry.value
             && !config_get_entry(config, entry.key))
            config_set_string(config, entry.key, entry.value);
      } while (config_get_entry_list_next(&entry));
   config_file_free(source);

   for (i = 0; i < PS3_ARRAY_SIZE(ps3_user_dirs); i++)
      if (ps3_path_is_personal(config, ps3_user_dirs[i].setting, root))
         config_set_path(config, ps3_user_dirs[i].setting,
               g_defaults.dirs[ps3_user_dirs[i].dir]);
   for (i = 0; i < PS3_ARRAY_SIZE(ps3_user_files); i++)
      if (ps3_path_is_personal(config, ps3_user_files[i], root))
         config_set_path(config, ps3_user_files[i], "");
   return config;
}

bool ps3_config_import(const char *path, char *dest, size_t len)
{
   config_file_t *config;
   char user_dir[DIR_MAX_LENGTH];
   char base[32];
   char name[64];
   const char *s;
   uint32_t hash = 5381;
   bool ret      = false;

   fill_pathname_basedir(user_dir, g_defaults.path_config, sizeof(user_dir));
   if (   !*user_dir || !path || !*path
       || strlen(path) >= len
       || strlen(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG]) + sizeof(name) >= len)
      return false;

   strlcpy(dest, path, len);
   if (   !strncmp(dest, user_dir, strlen(user_dir))
       && !strstr(dest, ".."))
      return true;

   /* One copy per source: imported again, it is used as it is now */
   for (s = path; *s; s++)
      hash = hash * 33 + (unsigned char)*s;
   fill_pathname_base(base, path, sizeof(base));
   path_remove_extension(base);
   snprintf(name, sizeof(name), "imported-%s-%08lx.cfg",
         base, (unsigned long)hash);
   fill_pathname_join(dest, g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG],
         name, len);
   if (path_is_valid(dest))
      return true;

   if (!(config = ps3_config_rebased(path, NULL)))
      return false;
   if (path_mkdir(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG]))
      ret = config_file_write(config, dest, true);
   config_file_free(config);
   return ret;
}

/* A file not already at dst, copied whole or not at all */
static bool ps3_copy_file(const char *src, const char *dst)
{
   void *buf   = NULL;
   int64_t len = 0;
   bool ret;

   if (path_is_valid(dst))
      return true;
   if (!filestream_read_file(src, &buf, &len))
      return false;
   ret = filestream_write_file_atomic(dst, buf, len);
   free(buf);
   return ret;
}

static bool ps3_copy_tree(const char *src, const char *dst, unsigned depth)
{
   struct string_list *list;
   char *path;
   size_t i;
   bool ret = true;

   if (!path_is_directory(src))
      return true;
   if (   depth > PS3_COPY_DEPTH
       || !path_mkdir(dst)
       || !(list = dir_list_new(src, NULL, true, true, false, false)))
      return false;
   if (!(path = (char*)malloc(PATH_MAX_LENGTH)))
   {
      string_list_free(list);
      return false;
   }

   for (i = 0; ret && i < list->size; i++)
   {
      const char *entry = list->elems[i].data;
      fill_pathname_join(path, dst, path_basename(entry), PATH_MAX_LENGTH);
      if (list->elems[i].attr.i == RARCH_DIRECTORY)
         ret = ps3_copy_tree(entry, path, depth + 1);
      else
         ret = ps3_copy_file(entry, path);
   }

   free(path);
   string_list_free(list);
   return ret;
}

bool ps3_user_data_migrate(const char *root)
{
   char user_dir[DIR_MAX_LENGTH];
   config_file_t *config;
   char *src;
   char *dst;
   size_t i;
   bool ret = false;

   if (!(src = (char*)malloc(2 * PATH_MAX_LENGTH)))
      return false;
   dst = src + PATH_MAX_LENGTH;

   /* The user's own configuration is written last, so a boot cut
    * short copies again rather than starting the user empty */
   fill_pathname_join(src, root, FILE_PATH_MAIN_CONFIG, PATH_MAX_LENGTH);
   if (path_is_valid(g_defaults.path_config) || !path_is_valid(src))
   {
      free(src);
      return true;
   }

   for (i = 0; i < PS3_ARRAY_SIZE(ps3_user_dirs); i++)
   {
      if (!ps3_user_dirs[i].migrate)
         continue;
      fill_pathname_join(src, root, ps3_user_dirs[i].legacy,
            PATH_MAX_LENGTH);
      if (!ps3_copy_tree(src, g_defaults.dirs[ps3_user_dirs[i].dir], 0))
         goto end;
   }

   fill_pathname_basedir(user_dir, g_defaults.path_config, sizeof(user_dir));
   for (i = 0; i < PS3_ARRAY_SIZE(ps3_legacy_root_files); i++)
   {
      fill_pathname_join(src, root, ps3_legacy_root_files[i],
            PATH_MAX_LENGTH);
      fill_pathname_join(dst, user_dir, ps3_legacy_root_files[i],
            PATH_MAX_LENGTH);
      if (path_is_valid(src) && !ps3_copy_file(src, dst))
         goto end;
   }

   fill_pathname_join(src, root, FILE_PATH_MAIN_CONFIG, PATH_MAX_LENGTH);
   if ((config = ps3_config_rebased(src, root)))
   {
      ret = config_file_write(config, g_defaults.path_config, true);
      config_file_free(config);
   }

end:
   free(src);
   return ret;
}

bool ps3_user_defaults_seed(const char *root)
{
   char src[PATH_MAX_LENGTH];

   fill_pathname_join(src, root, "defaults/config", sizeof(src));
   return ps3_copy_tree(src, g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG], 0);
}

/* The ROMS folders a template's "@ROMS@" may stand for, in order: the
 * system's USB drives, the NTFS and exFAT ones, the internal drive */
#ifdef HAVE_PS3_USB_DRIVES
#include <ps3_usb_drives.h>
#define PS3_ROMS_ROOTS_MAX (9 + PS3_USB_DRIVES_MAX)
#else
#define PS3_ROMS_ROOTS_MAX 9
#endif
static char ps3_roms_roots[PS3_ROMS_ROOTS_MAX][32];
static size_t ps3_roms_roots_count;
#ifndef IS_SALAMANDER
/* The same drives without "/ROMS", "" for one that is not there */
static char ps3_drives[PS3_ROMS_ROOTS_MAX][32];
/* The last drive found present, with its slash */
static char ps3_drive_checked[32];
#endif

static void ps3_roms_roots_init(void)
{
   size_t i;
   ps3_roms_roots_count = 0;
   for (i = 0; i < 8; i++)
      snprintf(ps3_roms_roots[ps3_roms_roots_count++],
            sizeof(ps3_roms_roots[0]), "/dev_usb%03u/ROMS", (unsigned)i);
#ifdef HAVE_PS3_USB_DRIVES
   {
      struct ps3_usb_drive drives[PS3_USB_DRIVES_MAX];
      size_t n = ps3_usb_drives_list(drives, PS3_USB_DRIVES_MAX);
      for (i = 0; i < n; i++)
         snprintf(ps3_roms_roots[ps3_roms_roots_count++],
               sizeof(ps3_roms_roots[0]), "%sROMS", drives[i].root);
   }
#endif
   strlcpy(ps3_roms_roots[ps3_roms_roots_count++], "/dev_hdd0/ROMS",
         sizeof(ps3_roms_roots[0]));
}

/* Whether a folder holds any file or folder (hidden ones aside) */
static bool ps3_dir_has_entries(const char *dir)
{
   struct string_list *list = dir_list_new(dir, NULL, true, false,
         false, false);
   bool ret                 = list && list->size > 0;
   if (list)
      string_list_free(list);
   return ret;
}

/* Removes a system list that still has no games when its folder is
 * empty or gone, so the menu shows only systems with games; it is
 * seeded again once its folder holds something */
static void ps3_playlist_prune_empty(const char *path)
{
   static const char key[] = "\"scan_content_dir\": \"";
   char folder[PATH_MAX_LENGTH];
   void *buf      = NULL;
   int64_t len    = 0;
   const char *at;
   const char *end;
   bool empty     = false;

   if (!filestream_read_file(path, &buf, &len))
      return;
   if (     (at = strstr((const char*)buf, "\"items\""))
         && (at = strchr(at, '[')))
   {
      for (at++; *at == ' ' || *at == '\t' || *at == '\r' || *at == '\n'; at++);
      empty = *at == ']';
   }
   if (     empty
         && (at = strstr((const char*)buf, key))
         && (end = strchr(at += STRLEN_CONST(key), '"'))
         && end > at
         && (size_t)(end - at) < sizeof(folder))
   {
      strlcpy(folder, at, (size_t)(end - at) + 1);
      if (!ps3_dir_has_entries(folder))
         filestream_delete(path);
   }
   free(buf);
}

static bool ps3_playlist_seed_one(const char *src, const char *dst,
      const bool *roots)
{
   char folder[PATH_MAX_LENGTH];
   void *buf      = NULL;
   int64_t len    = 0;
   const char *at;
   const char *end;
   size_t i;
   bool ret       = false;

   if (!filestream_read_file(src, &buf, &len))
      return false;
   if (     !(at = strstr((const char*)buf, "@ROMS@/"))
         || !(end = strchr(at, '"'))
         || (size_t)(end - at) >= sizeof(folder) - 32)
   {
      free(buf);
      return false;
   }
   for (i = 0; i < ps3_roms_roots_count; i++)
   {
      char *text;
      size_t _len;
      if (!roots[i])
         continue;
      _len = strlcpy(folder, ps3_roms_roots[i], sizeof(folder));
      strlcpy(folder + _len, at + STRLEN_CONST("@ROMS@"),
            (size_t)(end - at) - STRLEN_CONST("@ROMS@") + 1);
      /* An empty folder gets no list: the menu shows only systems
       * with games */
      if (!ps3_dir_has_entries(folder))
         continue;
      if ((text = string_replace_substring((const char*)buf, (size_t)len,
            "@ROMS@", STRLEN_CONST("@ROMS@"),
            ps3_roms_roots[i], strlen(ps3_roms_roots[i]))))
      {
         ret = filestream_write_file_atomic(dst, text, strlen(text));
         free(text);
      }
      break;
   }
   free(buf);
   return ret;
}

#ifndef IS_SALAMANDER
/* Length of the drive an absolute path starts with, without the slash
 * after it ("/dev_usb001", "/ntfs1a:", "/exfat1:"); 0 for any other
 * path, the internal drive's included: that one never moves. */
static size_t ps3_drive_root_len(const char *s)
{
   if (!strncmp(s, "/dev_usb", 8))
      return (    s[8]  >= '0' && s[8]  <= '9'
               && s[9]  >= '0' && s[9]  <= '9'
               && s[10] >= '0' && s[10] <= '9'
               && s[11] == '/') ? 11 : 0;
   if (!strncmp(s, "/ntfs", 5))
      return (    s[5] >= '0' && s[5] <= '9'
               && s[6] >= 'a' && s[6] <= 'z'
               && s[7] == ':' && s[8] == '/') ? 8 : 0;
   if (!strncmp(s, "/exfat", 6))
      return (    s[6] >= '0' && s[6] <= '9'
               && s[7] == ':' && s[8] == '/') ? 8 : 0;
   return 0;
}

static bool ps3_drive_present(const char *root, size_t len)
{
   char path[32];
   strlcpy(path, root, len + 1);
   strlcat(path, "/", sizeof(path));
   return path_is_directory(path);
}

/* Whether a list's game is on a drive: rest is its path past the
 * drive. A game in an archive is "file.zip#game". */
static bool ps3_game_on_drive(const char *root, const char *rest,
      size_t rest_len)
{
   char path[PATH_MAX_LENGTH];
   char *hash;
   size_t _len = strlcpy(path, root, sizeof(path));
   if (_len + rest_len >= sizeof(path))
      return false;
   strlcpy(path + _len, rest, rest_len + 1);
   if (path_is_valid(path))
      return true;
   if (!(hash = strrchr(path, '#')))
      return false;
   *hash = '\0';
   return path_is_valid(path);
}

#define PS3_MOVED_SAMPLES 8

/* The drive that now holds the games a list has on @old, a drive that
 * is gone: the one with most of the first few, and more than half of
 * them, so a list never moves to another drive that shares a game or
 * two. NULL when there is none. */
static const char *ps3_drive_moved_to(const char *text, const char *old,
      size_t old_len)
{
   static const char key[] = "\"path\": \"";
   unsigned found[PS3_ROMS_ROOTS_MAX] = {0};
   unsigned samples  = 0;
   size_t best       = 0;
   size_t i;
   const char *at    = text;

   while (samples < PS3_MOVED_SAMPLES && (at = strstr(at, key)))
   {
      const char *end;
      at += STRLEN_CONST(key);
      if (!(end = strchr(at, '"')))
         break;
      if (     ps3_drive_root_len(at) == old_len
            && !strncmp(at, old, old_len)
            && !memchr(at, '\\', (size_t)(end - at)))
      {
         samples++;
         for (i = 0; i < ps3_roms_roots_count; i++)
            if (     *ps3_drives[i]
                  && ps3_game_on_drive(ps3_drives[i], at + old_len,
                        (size_t)(end - at) - old_len))
               found[i]++;
      }
      at = end;
   }
   for (i = 1; i < ps3_roms_roots_count; i++)
      if (found[i] > found[best])
         best = i;
   return (found[best] * 2 > samples) ? ps3_drives[best] : NULL;
}

/* A drive's path changes with its USB port and its format. Points a
 * list whose drive is gone at the drive that holds its games now. */
static void ps3_playlist_follow_drive(const char *path)
{
   void *buf      = NULL;
   int64_t len    = 0;
   bool changed   = false;
   const char *at;

   if (!filestream_read_file(path, &buf, &len))
      return;
   at = (const char*)buf;
   while ((at = strstr(at, "\"/")))
   {
      char from[36];
      char to[36];
      const char *drive;
      char *text;
      size_t skip = (size_t)(++at - (const char*)buf);
      size_t _len = ps3_drive_root_len(at);
      if (     !_len
            || (     *ps3_drive_checked
                  && !strncmp(at, ps3_drive_checked, _len + 1)))
         continue;
      if (ps3_drive_present(at, _len))
      {
         strlcpy(ps3_drive_checked, at, _len + 2);
         continue;
      }
      /* Quote to slash, so only whole paths match */
      strlcpy(from, at - 1, _len + 3);
      if (!(drive = ps3_drive_moved_to((const char*)buf, at, _len)))
      {
         /* Nowhere to be found: on to the next drive in the list */
         while ((at = strstr(at, "\"/")))
         {
            if (strncmp(at, from, _len + 2))
               break;
            at++;
         }
         if (!at)
            break;
         continue;
      }
      snprintf(to, sizeof(to), "\"%s/", drive);
      if (!(text = string_replace_substring((const char*)buf, (size_t)len,
            from, strlen(from), to, strlen(to))))
         break;
      free(buf);
      buf     = text;
      len     = (int64_t)strlen(text);
      at      = text + skip;
      changed = true;
   }
   if (changed)
      filestream_write_file_atomic(path, buf, len);
   free(buf);
}

static void ps3_playlists_follow_drives(const char *dir)
{
   size_t i;
   struct string_list *list = dir_list_new(dir, "lpl", false, false,
         false, false);
   if (!list)
      return;
   for (i = 0; i < list->size; i++)
      ps3_playlist_follow_drive(list->elems[i].data);
   string_list_free(list);
}
#endif

void ps3_user_playlists_seed(const char *root)
{
   bool roots[PS3_ROMS_ROOTS_MAX];
   bool any = false;
   struct string_list *list;
   char path[PATH_MAX_LENGTH];
   size_t i;

   ps3_roms_roots_init();
#ifndef IS_SALAMANDER
   *ps3_drive_checked = '\0';
   for (i = 0; i < ps3_roms_roots_count; i++)
   {
      size_t _len = strlen(ps3_roms_roots[i]) - STRLEN_CONST("/ROMS");
      if (ps3_drive_present(ps3_roms_roots[i], _len))
         strlcpy(ps3_drives[i], ps3_roms_roots[i], _len + 1);
      else
         *ps3_drives[i] = '\0';
   }
   ps3_playlists_follow_drives(g_defaults.dirs[DEFAULT_DIR_PLAYLIST]);
   fill_pathname_join(path, g_defaults.dirs[DEFAULT_DIR_PLAYLIST],
         "builtin", sizeof(path));
   ps3_playlists_follow_drives(path);
#endif
   fill_pathname_join(path, root, "defaults/playlists", sizeof(path));
   if (     !path_is_directory(path)
         || !(list = dir_list_new(path, "lpl", false, false, false, false)))
      return;
   for (i = 0; i < ps3_roms_roots_count; i++)
      any |= (roots[i] = path_is_directory(ps3_roms_roots[i]));
   if (any && path_mkdir(g_defaults.dirs[DEFAULT_DIR_PLAYLIST]))
   {
      for (i = 0; i < list->size; i++)
      {
         const char *src = list->elems[i].data;
         fill_pathname_join(path, g_defaults.dirs[DEFAULT_DIR_PLAYLIST],
               path_basename(src), sizeof(path));
         if (path_is_valid(path))
            ps3_playlist_prune_empty(path);
         if (!path_is_valid(path))
            ps3_playlist_seed_one(src, path, roots);
      }
   }
   string_list_free(list);
}
