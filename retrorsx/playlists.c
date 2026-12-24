/* RetroRSX: the system game lists made and kept up to date at start
 * SPDX-License-Identifier: GPL-3.0-or-later */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "playlists.h"
#include "../defaults.h"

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
/* The same drives without "/ROMS", "" for one that is not there */
static char ps3_drives[PS3_ROMS_ROOTS_MAX][32];
/* The last drive found present, with its slash */
static char ps3_drive_checked[32];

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

/* A list for an external emulator (external.h) names in this key where that
 * emulator finds games on the internal drive. It can read the system's USB
 * drives too, but not the NTFS and exFAT ones, which only we can. */
#define PS3_INTERNAL_DIR_KEY "\"internal_content_dir\": \""

static bool ps3_playlist_seed_one(const char *src, const char *dst,
      const bool *roots)
{
   char internal[128];
   char from[128];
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
   *internal = '\0';
   {
      const char *dir = strstr((const char*)buf, PS3_INTERNAL_DIR_KEY);
      const char *dir_end;
      if (     dir
            && (dir_end = strchr(dir += STRLEN_CONST(PS3_INTERNAL_DIR_KEY), '"'))
            && (size_t)(dir_end - dir) < sizeof(internal))
         strlcpy(internal, dir, (size_t)(dir_end - dir) + 1);
   }
   for (i = 0; i < ps3_roms_roots_count; i++)
   {
      char *text;
      size_t _len;
      const char *to = ps3_roms_roots[i];
      strlcpy(from, "@ROMS@", sizeof(from));
      if (*internal && !strncmp(to, "/dev_hdd0", 9))
      {
         if ((size_t)(end - at) >= sizeof(from))
            continue;
         strlcpy(from, at, (size_t)(end - at) + 1);
         to = internal;
         strlcpy(folder, internal, sizeof(folder));
      }
      else
      {
         if (!roots[i] || (*internal && strncmp(to, "/dev_usb", 8)))
            continue;
         _len = strlcpy(folder, to, sizeof(folder));
         strlcpy(folder + _len, at + STRLEN_CONST("@ROMS@"),
               (size_t)(end - at) - STRLEN_CONST("@ROMS@") + 1);
      }
      /* An empty folder gets no list: the menu shows only systems
       * with games */
      if (!ps3_dir_has_entries(folder))
         continue;
      if ((text = string_replace_substring((const char*)buf, (size_t)len,
            from, strlen(from), to, strlen(to))))
      {
         ret = filestream_write_file_atomic(dst, text, strlen(text));
         free(text);
      }
      break;
   }
   free(buf);
   return ret;
}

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

void ps3_user_playlists_seed(const char *root)
{
   bool roots[PS3_ROMS_ROOTS_MAX];
   struct string_list *list;
   char path[PATH_MAX_LENGTH];
   size_t i;

   ps3_roms_roots_init();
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
   fill_pathname_join(path, root, "defaults/playlists", sizeof(path));
   if (     !path_is_directory(path)
         || !(list = dir_list_new(path, "lpl", false, false, false, false)))
      return;
   for (i = 0; i < ps3_roms_roots_count; i++)
      roots[i] = path_is_directory(ps3_roms_roots[i]);
   if (path_mkdir(g_defaults.dirs[DEFAULT_DIR_PLAYLIST]))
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
