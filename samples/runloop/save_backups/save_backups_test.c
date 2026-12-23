/* save_backups.c: where safety copies go, how they are named and read
 * back, copy numbers, the identical-copy skip, retention and the
 * recovery-file chain. Included with its clock, its time format
 * and its two writes set here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <encodings/crc32.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <time/rtime.h>
#include <vfs/vfs_implementation.h>

static struct tm test_tm;

static struct tm *test_localtime(const time_t *timep, struct tm *result)
{
   (void)timep;
   *result = test_tm;
   return result;
}

static bool strftime_fails;

static size_t test_strftime(char *s, size_t len, const char *format,
      const struct tm *tm)
{
   if (!strftime_fails)
      return strftime(s, len, format, tm);
   *s = '\0';
   return 0;
}

static unsigned plain_writes, synced_writes;
static bool write_fails;
/* Files under it stand in for ones on smb:// or nfs://: written in
 * place, as file_stream.c writes those; write_fails cuts them short. */
static const char *in_place_dir;

static bool test_in_place(const char *path)
{
   return   (in_place_dir && string_starts_with(path, in_place_dir))
         || filestream_atomic_in_place(path);
}

static bool write_in_place(const char *path, const void *data,
      int64_t len)
{
   int64_t n = write_fails ? len / 2 : len;
   RFILE *f  = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   bool ok   = f && filestream_write(f, data, n) == n;
   if (f && filestream_close(f) != 0)
      ok = false;
   return ok && !write_fails;
}

/* Runs once inside the next plain write, its name already taken */
static void (*in_write)(void);

static bool test_write(const char *path, const void *data, int64_t len)
{
   void (*run)(void) = in_write;
   in_write          = NULL;
   if (run)
      run();
   plain_writes++;
   if (test_in_place(path))
      return write_in_place(path, data, len);
   if (write_fails)
      return false;
   return filestream_write_file_atomic(path, data, len);
}

static bool test_write_synced(const char *path, const void *data,
      int64_t len)
{
   synced_writes++;
   if (test_in_place(path))
      return write_in_place(path, data, len);
   return filestream_write_file_atomic_synced(path, data, len);
}

static bool rename_fails, read_fails;

static int test_rename(const char *old_path, const char *new_path)
{
   return rename_fails ? -1 : filestream_rename(old_path, new_path);
}

static int64_t test_read_file(const char *path, void **buf, int64_t *len)
{
   if (read_fails)
      return 0;
   return filestream_read_file(path, buf, len);
}

/* Read one byte at a time, then optionally fail after the first. */
static bool short_copy_reads, size_unknown;
static int copy_read_fault;

static int64_t test_copy_read(RFILE *stream, void *buf, int64_t len)
{
   if (copy_read_fault && filestream_tell(stream) > 0)
      return copy_read_fault == 1 ? 0 : -1;
   if (short_copy_reads && len > 1)
      len = 1;
   return filestream_read(stream, buf, len);
}

static int64_t test_copy_size(RFILE *stream)
{
   return size_unknown ? -1 : filestream_get_size(stream);
}

static unsigned file_syncs;
static bool sync_fails;

static int test_sync(RFILE *stream)
{
   file_syncs++;
   return sync_fails ? -1 : filestream_sync(stream);
}

static unsigned dir_syncs;

static int test_dir_sync(const char *dir)
{
   dir_syncs++;
   return retro_vfs_dir_sync_impl(dir);
}

static bool list_fails, list_reversed, list_makes;

/* A folder listing that fails, as an opendir() refused or OOM; or
 * comes in the other order */
static struct dir_listing *test_dir_paths_new(const char *dir,
      const char *ext, bool include_dirs, bool include_hidden,
      bool include_compressed, bool recursive)
{
   size_t i;
   struct dir_listing *l;
   if (list_fails)
      return NULL;
   l = dir_paths_new(dir, ext, include_dirs, include_hidden,
         include_compressed, recursive);
   /* Another writer's first copy makes the folder meanwhile */
   if (list_makes && !l)
      path_mkdir(dir);
   for (i = 0; list_reversed && l && i < l->size / 2; i++)
   {
      struct dir_listing_entry e    = l->entries[i];
      l->entries[i]                 = l->entries[l->size - 1 - i];
      l->entries[l->size - 1 - i]   = e;
   }
   return l;
}

/* Runs once just after the look at a first copy's name */
static void (*in_look)(void);

static bool test_path_is_valid(const char *path)
{
   bool valid        = path_is_valid(path);
   void (*run)(void) = strstr(path, " - 0001-") ? in_look : NULL;
   if (run)
   {
      in_look = NULL;
      run();
   }
   return valid;
}

/* Runs once just before a copy's temporary opens */
static void (*in_open)(void);

static RFILE *test_open_atomic(const char *path)
{
   void (*run)(void) = in_open;
   in_open           = NULL;
   if (run)
      run();
   return filestream_open_atomic(path);
}

#define path_is_valid test_path_is_valid
#define rtime_localtime test_localtime
#define strftime test_strftime
#define filestream_write_file_atomic test_write
#define filestream_write_file_atomic_synced test_write_synced
#define filestream_atomic_in_place test_in_place
#define filestream_rename test_rename
#define filestream_read_file test_read_file
#define filestream_read test_copy_read
#define filestream_get_size test_copy_size
#define filestream_sync test_sync
#define retro_vfs_dir_sync_impl test_dir_sync
#define dir_paths_new test_dir_paths_new
#define filestream_open_atomic test_open_atomic
#if defined(SAVE_BACKUPS_PATH_MAX) && !defined(_WIN32)
/* Win32's limit as from a run folder no deeper than RUN_UNITS: main()
 * adds what this one has past that, so the lanes pass from any folder.
 * Windows itself keeps the real limit. */
#define RUN_UNITS 124
static long path_max = SAVE_BACKUPS_PATH_MAX;
#undef SAVE_BACKUPS_PATH_MAX
#define SAVE_BACKUPS_PATH_MAX path_max
#endif
#ifdef SAVE_BACKUPS_TEST_IOS
#define TARGET_OS_IPHONE 1
#endif
#include "../../../save_backups.c"
#undef path_is_valid
#undef rtime_localtime
#undef strftime
#undef filestream_write_file_atomic
#undef filestream_write_file_atomic_synced
#undef filestream_atomic_in_place
#undef filestream_rename
#undef filestream_read_file
#undef filestream_read
#undef filestream_get_size
#undef filestream_sync
#undef retro_vfs_dir_sync_impl
#undef dir_paths_new
#undef filestream_open_atomic

#define ROOT "save_backups_test_files"

static int failures;

#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* This device's tag as @t, or with NULL none, as at start-up */
static void use_device(const char *t)
{
   retro_atomic_store_release_int(&save_backups_device,
         t ? save_backups_tag_pack(t) : 0);
   save_backups_device_kept = false;
}

static void set_date(int year, int mon, int day, int hour, int minute,
      int sec)
{
   memset(&test_tm, 0, sizeof(test_tm));
   test_tm.tm_year = year - 1900;
   test_tm.tm_mon  = mon - 1;
   test_tm.tm_mday = day;
   test_tm.tm_hour = hour;
   test_tm.tm_min  = minute;
   test_tm.tm_sec  = sec;
}

static void set_time(int hour, int minute, int sec)
{
   set_date(2026, 11, 3, hour, minute, sec);
}

/* Equal but for which slash separates folders. */
static bool same_path(const char *a, const char *b)
{
   for (; *a && *b; a++, b++)
      if (*a != *b && !(PATH_CHAR_IS_SLASH(*a) && PATH_CHAR_IS_SLASH(*b)))
         return false;
   return !*a && !*b;
}

/* A notice for @file, a copy (@own) or recovery file of @path, names
 * the folder @file is in. */
static bool place_names(const char *path, const char *file, bool own)
{
   static char d[PATH_MAX_LENGTH], f[PATH_MAX_LENGTH];
   size_t n;
   fill_pathname_basedir(f, file, sizeof(f));
   n = strlen(f);
   while (n > 1 && PATH_CHAR_IS_SLASH(f[n - 1]))
      f[--n] = '\0';
   return save_backups_place_dir(d, sizeof(d), path,
         save_backups_place_of(file), own) && same_path(d, f);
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

static size_t count_files(const char *dir)
{
   size_t n;
   struct dir_listing *l = dir_paths_new(dir, NULL, false, true, false, false);
   n = l ? l->size : 0;
   if (l)
      dir_listing_free(l);
   return n;
}

#ifdef SAVE_BACKUPS_PATH_MAX
/* UTF-16 units in @s */
static long units(const char *s)
{
   long n = 0;
   for (; *s; s++)
      if (((unsigned char)*s & 0xC0) != 0x80)
         n += (unsigned char)*s >= 0xF0 ? 2 : 1;
   return n;
}

/* UTF-16 units in @path's full path, the run folder's included */
static long full_units(const char *path)
{
   static char s[PATH_MAX_LENGTH];
   strlcpy(s, path, sizeof(s));
   if (!path_is_absolute(s))
      CHECK(path_resolve_realpath(s, sizeof(s), false));
   return units(s);
}
#endif

/* The most bytes of an ASCII game a copy into @dir keeps with this core
 * and extension: the name's 199 less 62 for the separators, the time,
 * room for a number, and the longest reason, and where a copy's path has a limit,
 * no more than is left after the folder and ".tmp"; below 0 when not
 * even an empty game fits. */
static long game_limit(const char *dir, const char *core, const char *ext)
{
   long fixed = 62 + (long)(strlen(core) + strlen(ext));
   long n     = 199 - fixed;
#ifdef SAVE_BACKUPS_PATH_MAX
   long room  = SAVE_BACKUPS_PATH_MAX - 4 - (full_units(dir) + 1) - fixed;
   if (room < n)
      n = room;
#endif
   return n;
}

/* Whether a long ASCII game in @dir is cut by the path, so its cut
 * ends with the mark. */
static bool path_cuts(const char *dir, const char *core, const char *ext)
{
   return game_limit(dir, core, ext)
      < 137 - (long)(strlen(core) + strlen(ext));
}

/* Ends long ASCII @game where a copy into @dir cuts it. */
static void cut_game(char *game, const char *dir, const char *core,
      const char *ext)
{
   long n = game_limit(dir, core, ext);
   if (path_cuts(dir, core, ext))
      game[n - 1] = '~';
   game[n] = '\0';
}

static bool holds(const char *path, const char *text)
{
   return filestream_matches_buf(path, text, strlen(text));
}

static void put(const char *path, const char *text)
{
   char dir[PATH_MAX_LENGTH];
   fill_pathname_basedir(dir, path, sizeof(dir));
   path_mkdir(dir);
   CHECK(filestream_write_file(path, text, (int64_t)strlen(text)));
}

static void roots(void)
{
   save_backups_set_roots(ROOT "/saves", ROOT "/states", ROOT "/roms",
         ROOT "/system", ROOT "/config", ROOT "/appdata", "Snes9x");
}

static void backup_folders(void)
{
   char s[PATH_MAX_LENGTH];
   roots();
   CHECK(save_backups_dir(s, sizeof(s), ROOT "/saves/Snes9x/Game.srm"));
   CHECK(same_path(s, ROOT "/saves/backups/Snes9x"));
   save_backups_dir(s, sizeof(s), ROOT "/saves/Game.srm");
   CHECK(same_path(s, ROOT "/saves/backups"));
   save_backups_dir(s, sizeof(s), ROOT "/states/Snes9x/Game.state.auto");
   CHECK(same_path(s, ROOT "/states/backups/Snes9x"));
   save_backups_dir(s, sizeof(s), ROOT "/roms/Game.srm");
   CHECK(same_path(s, ROOT "/roms/backups"));
   save_backups_dir(s, sizeof(s), ROOT "/system/pcsx2/memcards/Mcd001.ps2");
   CHECK(same_path(s, ROOT "/saves/backups/system/pcsx2/memcards"));
   save_backups_dir(s, sizeof(s), ROOT "/override/x/Game.srm");
   CHECK(same_path(s, ROOT "/override/x/backups"));
   /* a name that only starts like a root is not under it */
   save_backups_dir(s, sizeof(s), ROOT "/saves2/Game.srm");
   CHECK(same_path(s, ROOT "/saves2/backups"));
   /* nor is one that climbs out of it again: cloud sync would take its
    * copies for saves */
   save_backups_dir(s, sizeof(s), ROOT "/saves/../Game.srm");
   CHECK(same_path(s, ROOT "/saves/../backups"));
   save_backups_dir(s, sizeof(s), ROOT "/saves/../Snes9x/Game.srm");
   CHECK(same_path(s, ROOT "/saves/../Snes9x/backups"));
   save_backups_dir(s, sizeof(s), ROOT "/states/../Game.state");
   CHECK(same_path(s, ROOT "/states/../backups"));
   save_backups_dir(s, sizeof(s), ROOT "/saves/..x/Vol..2/Game..srm");
   CHECK(same_path(s, ROOT "/saves/backups/..x/Vol..2"));
   CHECK(!save_backups_dir(s, sizeof(s), ""));

   /* the most specific root wins */
   save_backups_set_roots(ROOT "/saves", ROOT "/saves/states", ROOT "/roms",
         ROOT "/system", NULL, NULL, "Snes9x");
   save_backups_dir(s, sizeof(s), ROOT "/saves/states/Game.state");
   CHECK(same_path(s, ROOT "/saves/states/backups"));

   /* no save folder: saves are in the content folder */
   save_backups_set_roots("", ROOT "/states", ROOT "/roms",
         ROOT "/system", NULL, NULL, "Snes9x");
   save_backups_dir(s, sizeof(s), ROOT "/roms/Game.srm");
   CHECK(same_path(s, ROOT "/roms/backups"));
   save_backups_dir(s, sizeof(s), ROOT "/system/x.bin");
   CHECK(same_path(s, ROOT "/roms/backups/system"));
}

/* A system file with no save folder: its copies stay beside it. */
static void backup_system_fallback(void)
{
   save_backups_set_roots(NULL, ROOT "/fstates", NULL, ROOT "/fsystem",
         NULL, NULL, "Snes9x");
   set_time(18, 0, 0);
   put(ROOT "/fsystem/pcsx2/Mcd001.ps2", "card");
   CHECK(save_backups_copy_file_at(ROOT "/fsystem/pcsx2/Mcd001.ps2",
         SAVE_BACKUP_CUT, true, NULL, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/fsystem/pcsx2/backups/"
         "Mcd001 - 2026-11-03 18-00-00 - 0001-kqmz - Snes9x - cut.ps2", "card"));
   CHECK(count_files(ROOT "/fsystem/pcsx2/backups") == 1);
}

static void backup_names(void)
{
   size_t i, n;
   long cut, keep;
   bool mark;
   struct save_backup_name p;
   char game[400];
   static char path[PATH_MAX_LENGTH], dir[PATH_MAX_LENGTH];
   struct dir_listing *l;
   const char *zelda =
         "Zelda - Part 2 - 2026-11-03 10-00-00 - Snes9x - core-changed.mcd";
   roots();
   set_time(10, 0, 0);

   CHECK(save_backups_copy_image(ROOT "/saves/Snes9x/Game.srm",
         SAVE_BACKUP_UNREADABLE, "a", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/saves/backups/Snes9x/"
         "Game - 2026-11-03 10-00-00 - 0001-kqmz - Snes9x - unreadable.srm", "a"));
   CHECK(save_backups_copy_image(ROOT "/states/Game.state.auto",
         SAVE_BACKUP_NOT_LOADED, "b", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/states/backups/"
         "Game - 2026-11-03 10-00-00 - 0001-kqmz - Snes9x - not-loaded.state.auto", "b"));
   CHECK(save_backups_copy_image(ROOT "/states/Game.state3.auto",
         SAVE_BACKUP_NOT_LOADED, "c", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/states/backups/"
         "Game - 2026-11-03 10-00-00 - 0001-kqmz - Snes9x - not-loaded.state3.auto", "c"));
   CHECK(save_backups_copy_image(ROOT "/saves/Zelda - Part 2.mcd",
         SAVE_BACKUP_CORE_CHANGED, "d", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/saves/backups/"
         "Zelda - Part 2 - 2026-11-03 10-00-00 - 0001-kqmz - Snes9x - core-changed.mcd", "d"));
   CHECK(save_backups_copy_to(ROOT "/saves/backups", ROOT "/saves/Game.srm",
         "- Mega: Drive - Plus", SAVE_BACKUP_CUT, "e", 1, true) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/saves/backups/"
         "Game - 2026-11-03 10-00-00 - 0001-kqmz - _ Mega_ Drive-Plus - cut.srm", "e"));
   save_backups_set_roots(ROOT "/saves", NULL, NULL, NULL, NULL, NULL, NULL);
   CHECK(save_backups_copy_image(ROOT "/saves/Game.srm",
         SAVE_BACKUP_BLANKED, "f", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/saves/backups/"
         "Game - 2026-11-03 10-00-00 - 0002-kqmz - unknown - blanked.srm", "f"));
   roots();

   /* every name read back */
   l = dir_paths_new(ROOT "/saves/backups", NULL, false, true, false, false);
   CHECK(l && l->size == 3);
   for (i = 0; l && i < l->size; i++)
      CHECK(save_backups_parse(path_basename(l->entries[i].name), &p));
   if (l)
      dir_listing_free(l);
   CHECK(save_backups_parse(zelda, &p));
   CHECK(p.game_len == 14 && p.number == 1);
   CHECK(!strcmp(p.time, "2026-11-03 10-00-00"));
   CHECK(p.core_len == 6 && !strncmp(zelda + p.core_off, "Snes9x", 6));
   CHECK(p.reason == SAVE_BACKUP_CORE_CHANGED);
   CHECK(!strcmp(zelda + p.ext_off, ".mcd"));
   CHECK(save_backups_parse(
         "Game - 2026-11-03 10-00-00-12 - Snes9x - deleted", &p));
   CHECK(p.number == 12 && p.reason == SAVE_BACKUP_DELETED && p.ext_off == 48);
   CHECK(save_backups_parse(
         "G - 2026-11-03 10-00-00 - cloud-sync - replaced.state.auto", &p));
   CHECK(p.reason == SAVE_BACKUP_REPLACED);
   CHECK(!save_backups_parse("Game.srm", &p));
   CHECK(!save_backups_parse("Game - 2026-11-03 10-00-00 - Snes9x - cut.srm.tmp", &p));
   CHECK(!save_backups_parse("Game - 2026-11-03 10-00-00 - Snes9x - cut.srm.prev", &p));
   CHECK(!save_backups_parse("Game - 2026-11-03 10-00-00 - Snes9x - Cut.srm", &p));
   CHECK(!save_backups_parse("Game - 2026-11-03 10-00-00 - Snes9x - cuts.srm", &p));
   CHECK(!save_backups_parse("Game - 2026-11-3 10-00-00 - Snes9x - cut.srm", &p));
   CHECK(!save_backups_parse("Game - 2026-11-03 10-00-00-1 - Snes9x - cut.srm", &p));
   CHECK(!save_backups_parse("Game - 2026-11-03 10-00-00-02 - Snes9x - cut.srm", &p));
   CHECK(!save_backups_parse("Game - 2026-11-03 10-00-00x - Snes9x - cut.srm", &p));
   CHECK(!save_backups_parse(" - Snes9x - cut.srm", &p));

   /* a long game is cut at a character, and only the game */
   game[0] = 'a';
   for (i = 0; i < 149; i++)
   {
      game[1 + 2 * i] = (char)0xC3;
      game[2 + 2 * i] = (char)0xA9;
   }
   strcpy(game + 299, "z.srm");
   fill_pathname_join(path, ROOT "/saves", game, sizeof(path));
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_UNREADABLE, "g", 1, true, NULL)
         == SAVE_BACKUP_MADE);
   set_time(10, 0, 1);
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_BEFORE_STATE_LOAD, "h", 1, true, NULL)
         == SAVE_BACKUP_MADE);
   /* 'a' and 63 two-byte characters, or what fits beside the mark */
   cut  = game_limit(ROOT "/saves/backups", "Snes9x", ".srm");
   mark = cut < 64;
   cut  = mark ? 2 * cut - 2 : 127;
   l   = dir_paths_new(ROOT "/saves/backups", NULL, false, true, false, false);
   n   = 0;
   for (i = 0; l && i < l->size; i++)
   {
      const char *name = path_basename(l->entries[i].name);
      if (name[0] != 'a')
         continue;
      n++;
      CHECK(strlen(name) < 200);
      CHECK(save_backups_parse(name, &p));
      CHECK(p.game_len == (size_t)cut);
      CHECK(!memcmp(name, game, p.game_len - mark));
      CHECK(!mark || name[p.game_len - 1] == '~');
      CHECK(((unsigned char)name[p.game_len - 1 - mark] & 0xC0) == 0x80);
      CHECK(!strcmp(name + p.ext_off, ".srm"));
   }
   CHECK(n == 2);
   if (l)
      dir_listing_free(l);

   /* the cut keeps trailing spaces and dots, before any mark */
   keep = game_limit(ROOT "/override/backups", "Snes9x", ".srm")
      - path_cuts(ROOT "/override/backups", "Snes9x", ".srm");
   memset(game, 'b', (size_t)keep - 2);
   memcpy(game + keep - 2, " .", 2);
   memset(game + keep, 'c', 100);
   strcpy(game + keep + 100, ".srm");
   fill_pathname_join(path, ROOT "/override", game, sizeof(path));
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "i", 1, true, NULL)
         == SAVE_BACKUP_MADE);
   cut_game(game, ROOT "/override/backups", "Snes9x", ".srm");
   snprintf(dir, sizeof(dir), ROOT "/override/backups/%s"
         " - 2026-11-03 10-00-01 - 0001-kqmz - Snes9x - cut.srm", game);
   CHECK(holds(dir, "i"));

   /* and steps back at most 3 bytes, so a cut game is within 3 bytes
    * of its limit (127 here) */
   memset(game, 'y', 123);
   strcpy(game + 123, " \xF0\x9F\x98\x80 tail");
   CHECK(save_backups_game_len(game, strlen(game), 6, 4) == 124);
   memset(game, 'd', 121);
   memset(game + 121, 0x80, 10);
   CHECK(save_backups_game_len(game, 131, 6, 4) == 124);
}

/* Every character the core field changes. */
static void backup_core_chars(void)
{
   size_t i;
   struct save_backup_name p;
   struct dir_listing *l;
   set_time(17, 0, 0);
   CHECK(save_backups_copy_to(ROOT "/chars", ROOT "/chars/Game.srm",
         "a<b>c\"d/e\\f|g?h*i\001j\037k", SAVE_BACKUP_CUT, "1", 1, true)
         == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/chars/"
         "Game - 2026-11-03 17-00-00 - 0001-kqmz - a_b_c_d_e_f_g_h_i_j_k - cut.srm", "1"));
   CHECK(save_backups_copy_to(ROOT "/chars", ROOT "/chars/Game.srm",
         "", SAVE_BACKUP_CUT, "2", 1, true) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/chars/"
         "Game - 2026-11-03 17-00-00 - 0002-kqmz - unknown - cut.srm", "2"));
   /* no " - " left by the cleanup itself either */
   CHECK(save_backups_copy_to(ROOT "/chars", ROOT "/chars/Game.srm",
         "a  -  b", SAVE_BACKUP_CUT, "3", 1, true) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/chars/"
         "Game - 2026-11-03 17-00-00 - 0003-kqmz - a-b - cut.srm", "3"));
   CHECK(save_backups_copy_to(ROOT "/chars", ROOT "/chars/Game.srm",
         "c   -   d", SAVE_BACKUP_CUT, "4", 1, true) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/chars/"
         "Game - 2026-11-03 17-00-00 - 0004-kqmz - c-d - cut.srm", "4"));
   l = dir_paths_new(ROOT "/chars", NULL, false, true, false, false);
   CHECK(l && l->size == 4);
   for (i = 0; l && i < l->size; i++)
      CHECK(save_backups_parse(path_basename(l->entries[i].name), &p));
   if (l)
      dir_listing_free(l);
}

static void backup_collisions(void)
{
   char dir[] = ROOT "/collide/backups";
   save_backups_set_roots(ROOT "/collide", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   set_time(11, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/collide/Game.srm",
         SAVE_BACKUP_CUT, "1", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(save_backups_copy_image(ROOT "/collide/Game.srm",
         SAVE_BACKUP_CUT, "2", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(save_backups_copy_image(ROOT "/collide/Game.srm",
         SAVE_BACKUP_CUT, "3", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(count_files(dir) == 3);
   CHECK(holds(ROOT "/collide/backups/Game - 2026-11-03 11-00-00 - 0001-kqmz - Snes9x - cut.srm", "1"));
   CHECK(holds(ROOT "/collide/backups/Game - 2026-11-03 11-00-00 - 0002-kqmz - Snes9x - cut.srm", "2"));
   CHECK(holds(ROOT "/collide/backups/Game - 2026-11-03 11-00-00 - 0003-kqmz - Snes9x - cut.srm", "3"));
   /* one count per file, whatever the reason */
   CHECK(save_backups_copy_image(ROOT "/collide/Game.srm",
         SAVE_BACKUP_UNREADABLE, "4", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/collide/backups/Game - 2026-11-03 11-00-00 - 0004-kqmz - Snes9x - unreadable.srm", "4"));
   /* a name of another case, one file where case is not told apart,
    * is not written over */
   put(ROOT "/collide/backups/game - 2026-11-03 11-00-00 - 0005-kqmz - Snes9x - cut.srm", "x");
   CHECK(save_backups_copy_image(ROOT "/collide/Game.srm",
         SAVE_BACKUP_CUT, "5", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/collide/backups/game - 2026-11-03 11-00-00 - 0005-kqmz - Snes9x - cut.srm", "x"));
   CHECK(   holds(ROOT "/collide/backups/Game - 2026-11-03 11-00-00 - 0005-kqmz - Snes9x - cut.srm", "5")
         || holds(ROOT "/collide/backups/Game - 2026-11-03 11-00-00 - 0006-kqmz - Snes9x - cut.srm", "5"));
   CHECK(count_files(dir) == 6);
   /* nor the names of copies still being written (the next number is
    * 6 or 7, by how the case went) */
   set_time(11, 0, 1);
   put(ROOT "/collide/backups/Game - 2026-11-03 11-00-01 - 0006-kqmz - Snes9x - cut.srm.tmp", "w");
   put(ROOT "/collide/backups/Game - 2026-11-03 11-00-01 - 0007-kqmz - Snes9x - cut.srm.tmp", "w");
   CHECK(save_backups_copy_image(ROOT "/collide/Game.srm",
         SAVE_BACKUP_CUT, "7", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/collide/backups/Game - 2026-11-03 11-00-01 - 0008-kqmz - Snes9x - cut.srm", "7"));
   CHECK(holds(ROOT "/collide/backups/Game - 2026-11-03 11-00-01 - 0007-kqmz - Snes9x - cut.srm.tmp", "w"));
   CHECK(!path_is_valid(ROOT "/collide/backups/Game - 2026-11-03 11-00-01 - 0007-kqmz - Snes9x - cut.srm"));
}

static void backup_identical_skip(void)
{
   char dir[] = ROOT "/same/backups";
   save_backups_set_roots(ROOT "/same", NULL, NULL, NULL, NULL, NULL, "Snes9x");
   set_time(12, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/same/Game.srm",
         SAVE_BACKUP_CUT, "AAA", 3, true, NULL) == SAVE_BACKUP_MADE);
   set_time(12, 0, 1);
   CHECK(save_backups_copy_image(ROOT "/same/Game.srm",
         SAVE_BACKUP_UNREADABLE, "AAA", 3, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(count_files(dir) == 1);
   CHECK(save_backups_copy_image(ROOT "/same/Game.srm",
         SAVE_BACKUP_UNREADABLE, "BBB", 3, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(count_files(dir) == 2);
   /* only the newest copy counts */
   set_time(12, 0, 2);
   CHECK(save_backups_copy_image(ROOT "/same/Game.srm",
         SAVE_BACKUP_UNREADABLE, "AAA", 3, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(count_files(dir) == 3);

   /* the file's own bytes */
   put(ROOT "/same/File.srm", "file");
   CHECK(save_backups_copy_file_at(ROOT "/same/File.srm", SAVE_BACKUP_CUT,
         true, NULL, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/same/backups/File - 2026-11-03 12-00-02 - 0001-kqmz - Snes9x - cut.srm", "file"));
   CHECK(save_backups_copy_file_at(ROOT "/same/File.srm", SAVE_BACKUP_CUT,
         true, NULL, NULL) == SAVE_BACKUP_MADE);
   CHECK(count_files(dir) == 4);
   CHECK(save_backups_copy_file_at(ROOT "/same/Missing.srm", SAVE_BACKUP_CUT,
         true, NULL, NULL) == SAVE_BACKUP_NO_FILE);
   CHECK(count_files(dir) == 4);
}

/* One folder for every core: an identical copy is skipped only onto
 * the same core's newest. */
static void identical_skip_same_core(void)
{
   unsigned seq;
   char dir[] = ROOT "/shared/backups";
   save_backups_set_roots(ROOT "/shared", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   set_time(14, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/shared/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "blank", 5, true, NULL)
         == SAVE_BACKUP_MADE);
   save_backups_set_roots(ROOT "/shared", NULL, NULL, NULL, NULL, NULL,
         "bsnes");
   set_time(14, 0, 1);
   seq = 0;
   CHECK(save_backups_copy_image(ROOT "/shared/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "blank", 5, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq == 2 && count_files(dir) == 2);
   CHECK(holds(ROOT "/shared/backups/"
         "Game - 2026-11-03 14-00-01 - 0002-kqmz - bsnes - before-state-load.srm",
         "blank"));
   set_time(14, 0, 2);
   seq = 0;
   CHECK(save_backups_copy_image(ROOT "/shared/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "blank", 5, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq == 2 && count_files(dir) == 2);
}

static void backup_retention(void)
{
   unsigned k;
   char text[8];
   char dir[] = ROOT "/keep/backups";
   const char *never[] = {
      ROOT "/keep/backups/Game - 2000-01-01 00-00-00 - Snes9x - unreadable.srm",
      ROOT "/keep/backups/Game - 2000-01-01 00-00-00 - Snes9x.srm",
      ROOT "/keep/backups/Game - notes.srm",
      ROOT "/keep/backups/Other - 2000-01-01 00-00-00 - Snes9x - before-state-load.srm",
      ROOT "/keep/backups/game - 2000-01-01 00-00-00 - Snes9x - before-state-load.srm",
      ROOT "/keep/backups/Game - 2000-01-01 00-00-00 - Snes9x - before-state-load.sav",
      ROOT "/keep/backups/Game - 2000-01-01 00-00-00 - Snes9x - before-state-load.srm.tmp",
      ROOT "/keep/backups/Game - 2000-01-01 00-00-00 - Snes9x - unsaved.srm"
   };
   save_backups_set_roots(ROOT "/keep", NULL, NULL, NULL, NULL, NULL, "Snes9x");
   for (k = 0; k < sizeof(never) / sizeof(never[0]); k++)
      put(never[k], "never");
   for (k = 0; k < 12; k++)
   {
      set_time(13, 0, (int)k);
      snprintf(text, sizeof(text), "b%u", k);
      CHECK(save_backups_copy_image(ROOT "/keep/Game.srm",
            SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true, NULL)
            == SAVE_BACKUP_MADE);
      snprintf(text, sizeof(text), "c%u", k);
      CHECK(save_backups_copy_image(ROOT "/keep/Game.srm",
            SAVE_BACKUP_CHANGED_ELSEWHERE, text, strlen(text), true, NULL)
            == SAVE_BACKUP_MADE);
   }
   for (k = 0; k < 3; k++)
   {
      set_time(13, 1, (int)k);
      snprintf(text, sizeof(text), "u%u", k);
      CHECK(save_backups_copy_image(ROOT "/keep/Game.srm",
            SAVE_BACKUP_UNREADABLE, text, strlen(text), true, NULL) == SAVE_BACKUP_MADE);
   }
   CHECK(count_files(dir) == 10 + 12 + 3 + 8);
   for (k = 0; k < sizeof(never) / sizeof(never[0]); k++)
      CHECK(holds(never[k], "never"));
   CHECK(!path_is_valid(ROOT "/keep/backups/Game - 2026-11-03 13-00-00 - 0001-kqmz - Snes9x - before-state-load.srm"));
   CHECK(!path_is_valid(ROOT "/keep/backups/Game - 2026-11-03 13-00-01 - 0003-kqmz - Snes9x - before-state-load.srm"));
   CHECK(holds(ROOT "/keep/backups/Game - 2026-11-03 13-00-02 - 0005-kqmz - Snes9x - before-state-load.srm", "b2"));
   CHECK(holds(ROOT "/keep/backups/Game - 2026-11-03 13-00-07 - 0015-kqmz - Snes9x - before-state-load.srm", "b7"));
   /* changed-elsewhere is a one-off reason */
   CHECK(holds(ROOT "/keep/backups/Game - 2026-11-03 13-00-00 - 0002-kqmz - Snes9x - changed-elsewhere.srm", "c0"));
   CHECK(holds(ROOT "/keep/backups/Game - 2026-11-03 13-00-06 - 0014-kqmz - Snes9x - changed-elsewhere.srm", "c6"));
   CHECK(holds(ROOT "/keep/backups/Game - 2026-11-03 13-00-07 - 0016-kqmz - Snes9x - changed-elsewhere.srm", "c7"));

   /* the copy just made is kept even when its clock reads older */
   set_time(9, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/keep/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "old", 3, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/keep/backups/Game - 2026-11-03 09-00-00 - 0028-kqmz - Snes9x - before-state-load.srm", "old"));
   CHECK(!path_is_valid(ROOT "/keep/backups/Game - 2026-11-03 13-00-02 - 0005-kqmz - Snes9x - before-state-load.srm"));
   CHECK(holds(ROOT "/keep/backups/Game - 2026-11-03 13-00-07 - 0015-kqmz - Snes9x - before-state-load.srm", "b7"));
   CHECK(count_files(dir) == 10 + 12 + 3 + 8);
}

/* not-loaded keeps the newest copies of an automatic state, every copy
 * of a save file */
static void backup_retention_not_loaded(void)
{
   unsigned k;
   char text[8];
   char dir[] = ROOT "/notloaded/backups";
   save_backups_set_roots(ROOT "/notloaded", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   for (k = 0; k < 12; k++)
   {
      set_time(14, 0, (int)k);
      snprintf(text, sizeof(text), "a%u", k);
      put(ROOT "/notloaded/Game.state.auto", text);
      CHECK(save_backups_move_to(dir, ROOT "/notloaded/Game.state.auto",
            NULL, SAVE_BACKUP_NOT_LOADED, NULL) == SAVE_BACKUP_MADE);
      snprintf(text, sizeof(text), "s%u", k);
      CHECK(save_backups_copy_to(dir, ROOT "/notloaded/Game.srm", NULL,
            SAVE_BACKUP_NOT_LOADED, text, strlen(text), false)
            == SAVE_BACKUP_MADE);
   }
   CHECK(count_files(dir) == 10 + 12);
   CHECK(!path_is_valid(ROOT "/notloaded/backups/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - not-loaded.state.auto"));
   CHECK(!path_is_valid(ROOT "/notloaded/backups/Game - 2026-11-03 14-00-01 - 0002-kqmz - Snes9x - not-loaded.state.auto"));
   CHECK(holds(ROOT "/notloaded/backups/Game - 2026-11-03 14-00-02 - 0003-kqmz - Snes9x - not-loaded.state.auto", "a2"));
   CHECK(holds(ROOT "/notloaded/backups/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - not-loaded.srm", "s0"));
}

/* previous-session keeps the newest 10 copies */
static void backup_retention_previous_session(void)
{
   unsigned k;
   char text[8];
   struct save_backup_name name;
   char dir[] = ROOT "/prevsession/backups";
   save_backups_set_roots(ROOT "/prevsession", NULL, NULL, NULL, NULL,
         NULL, "Snes9x");
   for (k = 0; k < 12; k++)
   {
      set_time(15, 0, (int)k);
      snprintf(text, sizeof(text), "p%u", k);
      CHECK(save_backups_copy_to(dir, ROOT "/prevsession/Game.state.auto",
            NULL, SAVE_BACKUP_PREVIOUS_SESSION, text, strlen(text), false)
            == SAVE_BACKUP_MADE);
   }
   CHECK(count_files(dir) == 10);
   CHECK(!path_is_valid(ROOT "/prevsession/backups/Game - 2026-11-03 15-00-01 - 0002-kqmz - Snes9x - previous-session.state.auto"));
   CHECK(holds(ROOT "/prevsession/backups/Game - 2026-11-03 15-00-02 - 0003-kqmz - Snes9x - previous-session.state.auto", "p2"));
   CHECK(save_backups_parse("Game - 2026-11-03 15-00-02 - 0003-kqmz - Snes9x - previous-session.state.auto", &name)
         && name.reason == SAVE_BACKUP_PREVIOUS_SESSION);
}

/* A name its caller writes at once */
static enum save_backup_result name_copy(char *s, size_t len,
      const char *dir, const char *path, const char *core,
      enum save_backup_reason reason)
{
   int claim;
   enum save_backup_result result = save_backups_name_copy(s, len, dir, path,
         core, reason, &claim);
   save_backups_unclaim(claim);
   return result;
}

/* A not-loaded automatic state held beside itself while a task copies
 * it: the held names, naming the copy, its retention, and the temps of
 * copies that never finished. */
static void backup_held(void)
{
   unsigned k;
   static char s[PATH_MAX_LENGTH], first[PATH_MAX_LENGTH];
   struct string_list *copies;
   char text[8];
   char dir[] = ROOT "/holding/backups";
   const char *autop = ROOT "/holding/Game.state.auto";
   const char *temps[] = {
      ROOT "/holding/backups/Game - 2026-11-03 16-00-00 - Snes9x - not-loaded.state.auto.tmp",
      ROOT "/holding/backups/Game - 2026-11-03 16-00-00 - 0002-kqmz - Other - not-loaded.state.auto.tmp"
   };
   const char *others[] = {
      ROOT "/holding/backups/Game - 2026-11-03 16-00-00 - Snes9x - before-state-load.state.auto.tmp",
      ROOT "/holding/backups/Other - 2026-11-03 16-00-00 - Snes9x - not-loaded.state.auto.tmp",
      ROOT "/holding/backups/Game - 2026-11-03 16-00-00 - Snes9x - not-loaded.srm.tmp",
      ROOT "/holding/backups/Game.state.auto.tmp"
   };

   CHECK(save_backups_held_name(s, sizeof(s), autop, 1)
         && same_path(s, ROOT "/holding/Game.state.auto.not-loaded.prev"));
   CHECK(save_backups_held_name(s, sizeof(s), autop, 2)
         && same_path(s, ROOT "/holding/Game.state.auto.not-loaded.2.prev"));
   CHECK(save_backups_held_name(s, sizeof(s), autop, 9)
         && same_path(s, ROOT "/holding/Game.state.auto.not-loaded.9.prev"));
   CHECK(!save_backups_held_name(s, sizeof(s), autop, 0));
   CHECK(!save_backups_held_name(s, sizeof(s), autop, 10));
   CHECK(!save_backups_held_name(s, strlen(autop) + 16, autop, 1));

   save_backups_set_roots(ROOT "/holding", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   CHECK(!save_backups_held(autop));
   put(ROOT "/holding/Game.state.auto.prev", "aside");
   CHECK(!save_backups_held(autop));
   put(ROOT "/holding/Game.state.auto.not-loaded.3.prev", "h3");
   CHECK(save_backups_held(autop));
   put(ROOT "/holding/Game.srm.not-loaded.prev", "srm");
   CHECK(!save_backups_held(ROOT "/holding/Game.srm"));

   /* naming writes nothing */
   set_time(15, 0, 0);
   CHECK(name_copy(first, sizeof(first), dir, autop, "Snes9x", SAVE_BACKUP_NOT_LOADED) == SAVE_BACKUP_MADE);
   CHECK(same_path(first, ROOT "/holding/backups/Game - 2026-11-03 15-00-00 - 0001-kqmz - Snes9x - not-loaded.state.auto"));
   CHECK(count_files(dir) == 0);
   CHECK((copies = save_backups_delete_temps(dir, autop, "Snes9x",
         SAVE_BACKUP_NOT_LOADED)) && !copies->size);
   string_list_free(copies);
   put(first, "c0");
   CHECK(name_copy(s, sizeof(s), dir, autop, "Snes9x", SAVE_BACKUP_NOT_LOADED) == SAVE_BACKUP_MADE);
   CHECK(same_path(s, ROOT "/holding/backups/Game - 2026-11-03 15-00-00 - 0002-kqmz - Snes9x - not-loaded.state.auto"));
   CHECK(count_files(dir) == 1);

   /* the copy made counts and stays, even when its clock reads older */
   for (k = 1; k < 10; k++)
   {
      set_time(15, 1, (int)k);
      snprintf(text, sizeof(text), "c%u", k);
      CHECK(name_copy(s, sizeof(s), dir, autop, "Snes9x", SAVE_BACKUP_NOT_LOADED) == SAVE_BACKUP_MADE);
      put(s, text);
   }
   set_time(9, 0, 0);
   CHECK(name_copy(s, sizeof(s), dir, autop, "Snes9x", SAVE_BACKUP_NOT_LOADED) == SAVE_BACKUP_MADE);
   put(s, "made");
   save_backups_retain_made(dir, autop, "Snes9x", SAVE_BACKUP_NOT_LOADED, s,
         NULL);
   CHECK(count_files(dir) == 10 && holds(s, "made"));
   CHECK(!path_is_valid(first));
   CHECK(holds(ROOT "/holding/backups/Game - 2026-11-03 15-01-01 - 0002-kqmz - Snes9x - not-loaded.state.auto", "c1"));
   /* listed newest first, by number, this reason only */
   put(ROOT "/holding/backups/Game - 2026-11-03 16-00-00 - Snes9x - before-state-load.state.auto", "b");
   CHECK((copies = save_backups_delete_temps(dir, autop, "Snes9x",
         SAVE_BACKUP_NOT_LOADED)) && copies->size == 10);
   CHECK(copies && same_path(copies->elems[0].data, s));
   for (k = 0; copies && k < 9; k++)
   {
      snprintf(text, sizeof(text), "c%u", 9 - k);
      CHECK(holds(copies->elems[k + 1].data, text));
   }
   string_list_free(copies);
   filestream_delete(ROOT "/holding/backups/Game - 2026-11-03 16-00-00 - Snes9x - before-state-load.state.auto");
   /* held names are no copies */
   CHECK(holds(ROOT "/holding/Game.state.auto.not-loaded.3.prev", "h3"));
   /* the only copy */
   CHECK(name_copy(s, sizeof(s), dir, ROOT "/holding/Solo.state.auto", "Snes9x",
         SAVE_BACKUP_NOT_LOADED) == SAVE_BACKUP_MADE);
   put(s, "solo");
   save_backups_retain_made(dir, ROOT "/holding/Solo.state.auto", "Snes9x",
         SAVE_BACKUP_NOT_LOADED, s, NULL);
   CHECK(holds(s, "solo") && count_files(dir) == 11);

   /* this file's not-loaded temps go, of whichever core */
   for (k = 0; k < sizeof(temps) / sizeof(temps[0]); k++)
      put(temps[k], "t");
   for (k = 0; k < sizeof(others) / sizeof(others[0]); k++)
      put(others[k], "t");
   string_list_free(save_backups_delete_temps(dir, autop, "Snes9x",
         SAVE_BACKUP_NOT_LOADED));
   for (k = 0; k < sizeof(temps) / sizeof(temps[0]); k++)
      CHECK(!path_is_valid(temps[k]));
   for (k = 0; k < sizeof(others) / sizeof(others[0]); k++)
      CHECK(holds(others[k], "t"));
   CHECK(count_files(dir) == 11 + 4);

   /* nor the name of a copy in flight */
   set_time(15, 2, 0);
   put(ROOT "/holding/backups/Game - 2026-11-03 15-02-00 - 0012-kqmz - Snes9x - not-loaded.state.auto.tmp", "w");
   CHECK(name_copy(s, sizeof(s), dir, autop, "Snes9x", SAVE_BACKUP_NOT_LOADED) == SAVE_BACKUP_MADE);
   CHECK(same_path(s, ROOT "/holding/backups/Game - 2026-11-03 15-02-00 - 0013-kqmz - Snes9x - not-loaded.state.auto"));
}

/* Two names cut to one: a copy may be either file's, so neither's are
 * pruned. */
static void backup_retention_cut(void)
{
   unsigned k;
   char text[8], game[160], path[256], name[320];
   save_backups_set_roots(ROOT "/cut", NULL, NULL, NULL, NULL, NULL, "Snes9x");
   memset(game, 'x', 150);
   strcpy(game + 150, "A.srm");
   snprintf(path, sizeof(path), ROOT "/cut/%s", game);
   for (k = 0; k < 3; k++)
   {
      set_time(16, 0, (int)k);
      snprintf(text, sizeof(text), "a%u", k);
      CHECK(save_backups_copy_image(path, SAVE_BACKUP_BEFORE_STATE_LOAD,
            text, strlen(text), true, NULL) == SAVE_BACKUP_MADE);
   }
   game[150] = 'B';
   snprintf(path, sizeof(path), ROOT "/cut/%s", game);
   for (k = 0; k < 12; k++)
   {
      set_time(16, 1, (int)k);
      snprintf(text, sizeof(text), "b%u", k);
      CHECK(save_backups_copy_image(path, SAVE_BACKUP_BEFORE_STATE_LOAD,
            text, strlen(text), true, NULL) == SAVE_BACKUP_MADE);
   }
   CHECK(count_files(ROOT "/cut/backups") == 3 + 12);
   cut_game(game, ROOT "/cut/backups", "Snes9x", ".srm");
   for (k = 0; k < 3; k++)
   {
      snprintf(name, sizeof(name), ROOT "/cut/backups/%s"
            " - 2026-11-03 16-00-%02u - %04u-kqmz - Snes9x - before-state-load.srm",
            game, k, k + 1);
      snprintf(text, sizeof(text), "a%u", k);
      CHECK(holds(name, text));
   }
}

/* How many files in @dir hold text starting with @tag. */
static size_t count_tagged(const char *dir, char tag)
{
   size_t i, n = 0;
   struct dir_listing *l = dir_paths_new(dir, NULL, false, true, false, false);
   for (i = 0; l && i < l->size; i++)
   {
      void *buf   = NULL;
      int64_t len = 0;
      if (     filestream_read_file(l->entries[i].name, &buf, &len)
            && len && *(const char*)buf == tag)
         n++;
      free(buf);
   }
   if (l)
      dir_listing_free(l);
   return n;
}

/* @count before-state-load copies of @name into @dir, made at minute
 * @minute, holding "<tag><k>". */
static void make_copies(const char *dir, const char *name, const char *core,
      char tag, unsigned count, int minute)
{
   unsigned k;
   char text[16], path[256];
   snprintf(path, sizeof(path), "%s/%s", dir, name);
   for (k = 0; k < count; k++)
   {
      set_time(20, minute, (int)k);
      snprintf(text, sizeof(text), "%c%u", tag, k);
      CHECK(save_backups_copy_to(dir, path, core,
            SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true)
            == SAVE_BACKUP_MADE);
   }
}

/* Another device's newest copy never stands for this one's: an
 * identical copy is made beside it, and a held number keeps only this
 * device's copy. */
static void skip_other_device(void)
{
   unsigned k, seq, first;
   char text[8];
   char dir[]  = ROOT "/otherdev/backups";
   char dir2[] = ROOT "/otherdev2/backups";
   save_backups_set_roots(ROOT "/otherdev", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   put(ROOT "/otherdev/backups/"
         "Game - 2026-11-03 15-59-00 - 0001-abcd - Snes9x - before-state-load.srm",
         "same");
   set_time(16, 0, 0);
   seq = 0;
   CHECK(save_backups_copy_image(ROOT "/otherdev/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "same", 4, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq == 2 && count_files(dir) == 2);
   CHECK(holds(ROOT "/otherdev/backups/"
         "Game - 2026-11-03 16-00-00 - 0002-kqmz - Snes9x - before-state-load.srm",
         "same"));
   save_backups_set_roots(ROOT "/otherdev2", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   seq = 0;
   CHECK(save_backups_copy_image(ROOT "/otherdev2/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "first", 5, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq == 1);
   first = seq;
   put(ROOT "/otherdev2/backups/"
         "Game - 2026-11-03 15-59-01 - 0001-abcd - Snes9x - before-state-load.srm",
         "x");
   for (k = 0; k < 12; k++)
   {
      set_time(16, 1, (int)k);
      snprintf(text, sizeof(text), "b%u", k);
      seq = first;
      CHECK(save_backups_copy_image(ROOT "/otherdev2/Game.srm",
            SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true, &seq)
            == SAVE_BACKUP_MADE);
   }
   CHECK(count_files(dir2) == 11 && count_tagged(dir2, 'b') == 10);
   CHECK(count_tagged(dir2, 'x') == 0 && count_tagged(dir2, 'f') == 1);
}

/* A long file's copies are never pruned by a shorter file whose name
 * its cut starts with; pruning needs a game more than 3 bytes under
 * its copy's own limit. */
static void backup_retention_long(void)
{
   char a[200], c[200], core[48];
   long n;

   strcpy(a, "Mario");
   memset(a + 5, ' ', 140);
   strcpy(a + 145, "x.srm");
   make_copies(ROOT "/long1", a, "Snes9x", 'a', 3, 0);
   make_copies(ROOT "/long1", "Mario.srm", "Snes9x", 'c', 12, 1);
   CHECK(count_tagged(ROOT "/long1", 'a') == 3);
   CHECK(count_tagged(ROOT "/long1", 'c') == 10);

   n = game_limit(ROOT "/long2", "Snes9x", ".srm");
   memset(a, 'y', (size_t)n - 4);
   strcpy(a + n - 4, " \xF0\x9F\x98\x80 tail.srm");
   memset(c, 'y', (size_t)n - 4);
   strcpy(c + n - 4, ".srm");
   make_copies(ROOT "/long2", a, "Snes9x", 'a', 3, 0);
   make_copies(ROOT "/long2", c, "Snes9x", 'c', 12, 1);
   CHECK(count_tagged(ROOT "/long2", 'a') == 3);
   CHECK(count_tagged(ROOT "/long2", 'c') == 10);

   /* 3 under the name's limit is what a cut can leave: never pruned.
    * Whole at the path's limit, it has no mark: pruned. */
   n = game_limit(ROOT "/long3", "Snes9x", ".srm");
   memset(c, 'w', (size_t)n - 3);
   strcpy(c + n - 3, ".srm");
   make_copies(ROOT "/long3", c, "Snes9x", 'c', 12, 1);
   CHECK(count_tagged(ROOT "/long3", 'c')
         == (path_cuts(ROOT "/long3", "Snes9x", ".srm") ? 10 : 12));

   /* a 40-byte core cuts shorter (at 89 by the name's limit) */
   memset(core, 'k', 40);
   core[40] = '\0';
   n = game_limit(ROOT "/long4", core, ".srm");
   memset(a, 'v', 120);
   strcpy(a + 120, ".srm");
   memset(c, 'v', (size_t)n);
   strcpy(c + n, ".srm");
   make_copies(ROOT "/long4", a, core, 'a', 3, 0);
   make_copies(ROOT "/long4", c, "Snes9x", 'c', 12, 1);
   CHECK(count_tagged(ROOT "/long4", 'a') == 3);
   CHECK(count_tagged(ROOT "/long4", 'c') == 10);
   /* nor the other way: a cut file prunes nothing */
   make_copies(ROOT "/long4", c, "Snes9x", 'c', 12, 2);
   make_copies(ROOT "/long4", a, core, 'a', 1, 3);
   CHECK(count_tagged(ROOT "/long4", 'a') == 4);
   CHECK(count_tagged(ROOT "/long4", 'c') == 10);
}

/* Copies cut to fit a folder elsewhere, then synced here: their marked
 * game never counts, even for a file named exactly that. */
static void backup_retention_mark(void)
{
   unsigned k;
   char name[128];
   for (k = 0; k < 12; k++)
   {
      snprintf(name, sizeof(name), ROOT "/mark/Mario~"
            " - 2000-01-01 00-00-%02u - Snes9x - before-state-load.srm", k);
      put(name, "a");
   }
   make_copies(ROOT "/mark", "Mario~.srm", "Snes9x", 'c', 12, 0);
   CHECK(count_tagged(ROOT "/mark", 'a') == 12);
   CHECK(count_tagged(ROOT "/mark", 'c') == 12);
}

/* A session's first before-state-load copy, its number held by the
 * caller, outlives retention; a copy with no number never stands for
 * it. */
static void retention_keeps_first_of_session(void)
{
   unsigned k, seq, first;
   char text[8];
   char dir[] = ROOT "/first/backups";
   const char *first_name = ROOT "/first/backups/"
         "Game - 2026-11-03 08-00-00 - 0001-kqmz - Snes9x - before-state-load.srm";
   save_backups_set_roots(ROOT "/first", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   put(ROOT "/first/backups/"
         "Game - 2000-01-01 00-00-00 - Snes9x - changed-elsewhere.srm",
         "first");
   set_time(8, 0, 0);
   seq = 0;
   CHECK(save_backups_copy_image(ROOT "/first/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "first", 5, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq == 1 && holds(first_name, "first"));
   first = seq;
   /* a numbered copy holds it: that one, nothing written */
   seq   = 0;
   CHECK(save_backups_copy_image(ROOT "/first/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "first", 5, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq == first && count_files(dir) == 2);
   for (k = 0; k < 12; k++)
   {
      set_time(8, 1, (int)k);
      snprintf(text, sizeof(text), "b%u", k);
      seq = first;
      CHECK(save_backups_copy_image(ROOT "/first/Game.srm",
            SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true, &seq)
            == SAVE_BACKUP_MADE);
      CHECK(seq == k + 2);
   }
   CHECK(holds(first_name, "first"));
   CHECK(count_tagged(dir, 'b') == 10);
   CHECK(!path_is_valid(ROOT "/first/backups/Game - 2026-11-03 08-01-01 - 0003-kqmz - Snes9x - before-state-load.srm"));
   CHECK(holds(ROOT "/first/backups/Game - 2026-11-03 08-01-02 - 0004-kqmz - Snes9x - before-state-load.srm", "b2"));
   /* held by no one, it is an ordinary copy */
   set_time(8, 2, 0);
   CHECK(save_backups_copy_image(ROOT "/first/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "next", 4, true, NULL)
         == SAVE_BACKUP_MADE);
   CHECK(!path_is_valid(first_name));
   CHECK(count_tagged(dir, 'b') == 9);
   /* With the unnumbered changed-elsewhere copy, a one-off */
   CHECK(count_files(dir) == 11);
}

/* A clock set back: the numbers keep the newest copies. */
static void retention_clock_back(void)
{
   unsigned k;
   char text[8];
   char dir[] = ROOT "/clock/backups";
   save_backups_set_roots(ROOT "/clock", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   for (k = 0; k < 5; k++)
   {
      set_time(13, 30, (int)k);
      snprintf(text, sizeof(text), "a%u", k);
      CHECK(save_backups_copy_image(ROOT "/clock/Game.srm",
            SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true, NULL)
            == SAVE_BACKUP_MADE);
   }
   for (k = 0; k < 10; k++)
   {
      set_time(7, 0, (int)k);
      snprintf(text, sizeof(text), "z%u", k);
      CHECK(save_backups_copy_image(ROOT "/clock/Game.srm",
            SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true, NULL)
            == SAVE_BACKUP_MADE);
   }
   CHECK(count_tagged(dir, 'a') == 0);
   CHECK(count_tagged(dir, 'z') == 10);
   CHECK(holds(ROOT "/clock/backups/Game - 2026-11-03 07-00-00 - 0006-kqmz - Snes9x - before-state-load.srm", "z0"));
}

/* Copies renamed to have no number sort before any numbered one, by
 * their time and "-<n>" among themselves, so they are pruned first;
 * numbering starts at 1 beside them. */
static void retention_mixed_names(void)
{
   unsigned k;
   char text[8], name[160];
   char dir[] = ROOT "/mixed/backups";
   struct save_backup_name a, b;
   save_backups_set_roots(ROOT "/mixed", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   for (k = 0; k < 5; k++)
   {
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 23-00-0%u"
            " - Snes9x - before-state-load.srm", dir, k);
      snprintf(text, sizeof(text), "o%u", k);
      put(name, text);
   }
   put(ROOT "/mixed/backups/Game - 2026-11-03 23-00-00-2 - Snes9x - before-state-load.srm", "p");
   for (k = 0; k < 6; k++)
   {
      set_time(6, 0, (int)k);
      snprintf(text, sizeof(text), "n%u", k);
      CHECK(save_backups_copy_image(ROOT "/mixed/Game.srm",
            SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true, NULL)
            == SAVE_BACKUP_MADE);
   }
   CHECK(holds(ROOT "/mixed/backups/Game - 2026-11-03 06-00-00 - 0001-kqmz - Snes9x - before-state-load.srm", "n0"));
   CHECK(count_tagged(dir, 'n') == 6);
   CHECK(!path_is_valid(ROOT "/mixed/backups/Game - 2026-11-03 23-00-00 - Snes9x - before-state-load.srm"));
   CHECK(!path_is_valid(ROOT "/mixed/backups/Game - 2026-11-03 23-00-00-2 - Snes9x - before-state-load.srm"));
   CHECK(holds(ROOT "/mixed/backups/Game - 2026-11-03 23-00-01 - Snes9x - before-state-load.srm", "o1"));
   CHECK(count_files(dir) == 10);

   CHECK(save_backups_parse("G - 2026-11-03 23-00-00-2 - S - cut.srm", &a));
   CHECK(save_backups_parse("G - 2000-01-01 00-00-00 - 0001-kqmz - S - cut.srm", &b));
   CHECK(save_backups_cmp(&a, &b) < 0 && save_backups_cmp(&b, &a) > 0);
   /* one device: by number; two: by time, then number, then device */
   CHECK(save_backups_parse("G - 2026-11-03 23-00-00 - 0001-kqmz - S - cut.srm", &a));
   CHECK(save_backups_cmp(&b, &a) < 0 && save_backups_cmp(&a, &b) > 0);
   CHECK(save_backups_parse("G - 2000-01-01 00-00-00 - 0002-kqmz - S - cut.srm", &b));
   strcpy(b.eff, a.time);
   CHECK(save_backups_cmp(&a, &b) < 0);
   CHECK(save_backups_parse("G - 2000-01-01 00-00-00 - 0002-abcd - S - cut.srm", &b));
   CHECK(save_backups_cmp(&b, &a) < 0 && save_backups_cmp(&a, &b) > 0);
   CHECK(save_backups_parse("G - 2026-11-03 23-00-00 - 0001-abcd - S - cut.srm", &b));
   CHECK(save_backups_cmp(&b, &a) < 0 && save_backups_cmp(&a, &b) > 0);
}

/* The roots at ROOT/ret, emptied: Game.srm's copies go in RET. */
#define RET ROOT "/ret/backups"

static void ret_roots(void)
{
   rm_tree(ROOT "/ret");
   save_backups_set_roots(ROOT "/ret", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
}

/* Game.srm's copy numbered @seq, made at 10-00-<seq>, into @s */
static void ret_put(char *s, size_t len, unsigned seq, const char *reason,
      const char *text)
{
   snprintf(s, len, RET "/Game - 2026-11-03 10-00-%02u - %04u-kqmz"
         " - Snes9x - %s.srm", seq, seq, reason);
   put(s, text);
}

/* Game.srm's copies 1 to 12, before-state-load and mid-save by turns */
static void ret_timeline(void)
{
   unsigned k;
   char s[PATH_MAX_LENGTH];
   for (k = 1; k <= 12; k++)
      ret_put(s, sizeof(s), k, (k & 1) ? "before-state-load" : "mid-save",
            "t");
}

/* A before-state-load copy of Game.srm made at 11-00-@sec */
static void ret_make(int sec, const char *text)
{
   set_time(11, 0, sec);
   CHECK(save_backups_copy_image(ROOT "/ret/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true, NULL)
         == SAVE_BACKUP_MADE);
}

/* How many files in @dir are named "... - <reason>.srm" */
static size_t count_reason(const char *dir, const char *reason)
{
   size_t i, n = 0;
   char end[32];
   struct dir_listing *l = dir_paths_new(dir, NULL, false, true, false, false);
   snprintf(end, sizeof(end), " - %s.srm", reason);
   for (i = 0; l && i < l->size; i++)
      if (string_ends_with(l->entries[i].name, end))
         n++;
   if (l)
      dir_listing_free(l);
   return n;
}

/* How many files in @dir are named "... - <reason>.state.auto" */
static size_t count_state_reason(const char *dir, const char *reason)
{
   size_t i, n = 0;
   char end[40];
   struct dir_listing *l = dir_paths_new(dir, NULL, false, true, false, false);
   snprintf(end, sizeof(end), " - %s.state.auto", reason);
   for (i = 0; l && i < l->size; i++)
      if (string_ends_with(l->entries[i].name, end))
         n++;
   if (l)
      dir_listing_free(l);
   return n;
}

/* How many files in @dir are named "<game> - ..." */
static size_t count_game(const char *dir, const char *game)
{
   size_t i, n = 0;
   char start[64];
   struct dir_listing *l = dir_paths_new(dir, NULL, false, true, false, false);
   snprintf(start, sizeof(start), "%s - ", game);
   for (i = 0; l && i < l->size; i++)
      if (string_starts_with(
               path_basename_nocompression(l->entries[i].name), start))
         n++;
   if (l)
      dir_listing_free(l);
   return n;
}

static bool all_valid(const char *const *paths, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
      if (!path_is_valid(paths[i]))
         return false;
   return true;
}

static bool none_valid(const char *const *paths, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
      if (path_is_valid(paths[i]))
         return false;
   return true;
}

/* Until the setter runs: Keep Newest SAVE_BACKUPS_KEEP. */
static void retention_default(void)
{
   unsigned k;
   char text[8];
   ret_roots();
   for (k = 0; k < 12; k++)
   {
      snprintf(text, sizeof(text), "b%u", k);
      ret_make((int)k, text);
   }
   CHECK(count_files(RET) == SAVE_BACKUPS_KEEP);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Keep Newest counts a save's repeating reasons as one timeline. */
static void retention_keep_newest_timeline(void)
{
   const char *oldest[] = {
      RET "/Game - 2026-11-03 10-00-01 - 0001-kqmz - Snes9x - before-state-load.srm",
      RET "/Game - 2026-11-03 10-00-02 - 0002-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-11-03 10-00-03 - 0003-kqmz - Snes9x - before-state-load.srm"
   };
   ret_roots();
   ret_timeline();
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 10, 0);
   ret_make(0, "made");
   CHECK(count_files(RET) == 10);
   CHECK(none_valid(oldest, 3));
   CHECK(holds(RET "/Game - 2026-11-03 10-00-04 - 0004-kqmz - Snes9x - mid-save.srm", "t"));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

static void retention_keep_everything(void)
{
   const char *oldest[] = {
      RET "/Game - 2026-11-03 10-00-01 - 0001-kqmz - Snes9x - before-state-load.srm",
      RET "/Game - 2026-11-03 10-00-02 - 0002-kqmz - Snes9x - mid-save.srm"
   };
   ret_roots();
   ret_timeline();
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_ALL, 10, 0);
   ret_make(0, "made");
   CHECK(count_files(RET) == 13);
   CHECK(all_valid(oldest, 2));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* The one-off reasons are in no timeline. */
static void retention_one_off_never(void)
{
   unsigned k;
   const char *one_off[] = {
      RET "/Game - 2026-11-03 09-00-00 - 0001-kqmz - Snes9x - unreadable.srm",
      RET "/Game - 2026-11-03 09-00-01 - 0002-kqmz - Snes9x - cut.srm",
      RET "/Game - 2026-11-03 09-00-02 - 0003-kqmz - Snes9x - core-changed.srm",
      RET "/Game - 2026-11-03 09-00-03 - 0004-kqmz - Snes9x - other-content.srm",
      RET "/Game - 2026-11-03 09-00-04 - 0005-kqmz - Snes9x - blanked.srm",
      RET "/Game - 2026-11-03 09-00-05 - 0006-kqmz - Snes9x - unsaved.srm",
      RET "/Game - 2026-11-03 09-00-06 - 0007-kqmz - Snes9x - not-loaded.srm"
   };
   const char *timeline[] = {
      RET "/Game - 2026-11-03 09-00-07 - 0008-kqmz - Snes9x - before-state-load.srm",
      RET "/Game - 2026-11-03 09-00-08 - 0009-kqmz - Snes9x - previous-session.srm"
   };
   ret_roots();
   for (k = 0; k < 7; k++)
      put(one_off[k], "never");
   for (k = 0; k < 2; k++)
      put(timeline[k], "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   ret_make(0, "made");
   for (k = 0; k < 7; k++)
      CHECK(holds(one_off[k], "never"));
   CHECK(none_valid(timeline, 2));
   CHECK(count_files(RET) == 8);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Outside the timeline: the held copy, a copy near its name's limit, a
 * cut-marked game's copy and another game's. */
static void retention_exemptions(void)
{
   unsigned k, seq;
   char core[127], near_limit[PATH_MAX_LENGTH];
   const char *exempt[4];
   const char *pruned[] = {
      RET "/Game - 2026-11-03 10-00-03 - 0003-kqmz - Snes9x - before-state-load.srm",
      RET "/Game - 2026-11-03 10-00-04 - 0004-kqmz - Snes9x - mid-save.srm"
   };
   /* 126 bytes leave a 4-byte game no room, in 42 UTF-16 units */
   for (k = 0; k < 42; k++)
      memcpy(core + 3 * k, "\xE3\x81\x82", 3);
   core[126] = '\0';
   snprintf(near_limit, sizeof(near_limit), RET "/Game - 2026-11-03 10-00-02"
         " - 0002-kqmz - %s - before-state-load.srm", core);
   exempt[0] = RET "/Game - 2026-11-03 10-00-01 - 0001-kqmz - Snes9x - before-state-load.srm";
   exempt[1] = near_limit;
   exempt[2] = RET "/Mark~ - 2026-11-03 10-00-05 - 0001-kqmz - Snes9x - before-state-load.srm";
   exempt[3] = RET "/Other - 2026-11-03 10-00-06 - 0001-kqmz - Snes9x - before-state-load.srm";
   ret_roots();
   for (k = 0; k < 4; k++)
      put(exempt[k], "never");
   for (k = 0; k < 2; k++)
      put(pruned[k], "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   set_time(11, 0, 0);
   seq = 1;
   CHECK(save_backups_copy_image(ROOT "/ret/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "made", 4, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(save_backups_copy_image(ROOT "/ret/Mark~.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "made", 4, true, NULL)
         == SAVE_BACKUP_MADE);
   for (k = 0; k < 4; k++)
      CHECK(holds(exempt[k], "never"));
   CHECK(none_valid(pruned, 2));
   CHECK(count_game(RET, "Game") == 3 && count_game(RET, "Mark~") == 2);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Cloud sync's own copies: the newest SAVE_BACKUPS_KEEP of each reason,
 * whatever the mode. */
static void retention_cloud_sync_fixed(void)
{
   unsigned k, half;
   char text[8];
   char dir[] = RET "/" SAVE_BACKUPS_CORE_CLOUD_SYNC "/saves";
   ret_roots();
   for (half = 0; half < 2; half++)
   {
      save_backups_set_retention(
            half ? SAVE_BACKUPS_RETAIN_THIN : SAVE_BACKUPS_RETAIN_ALL, 1, 0);
      for (k = 0; k < 12; k++)
      {
         set_time(12 + (int)half, 0, (int)k);
         snprintf(text, sizeof(text), "r%u", k);
         put(ROOT "/ret/Game.srm", text);
         CHECK(save_backups_move_to(dir, ROOT "/ret/Game.srm",
               SAVE_BACKUPS_CORE_CLOUD_SYNC, SAVE_BACKUP_REPLACED, NULL)
               == SAVE_BACKUP_MADE);
         snprintf(text, sizeof(text), "d%u", k);
         put(ROOT "/ret/Game.srm", text);
         CHECK(save_backups_move_to(dir, ROOT "/ret/Game.srm",
               SAVE_BACKUPS_CORE_CLOUD_SYNC, SAVE_BACKUP_DELETED, NULL)
               == SAVE_BACKUP_MADE);
      }
      CHECK(  count_reason(dir, "replaced") == 10
            && count_reason(dir, "deleted") == 10);
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* With @due, the copy that goes is handed back, still there. */
static void retention_due(void)
{
   unsigned k;
   char text[8], s[PATH_MAX_LENGTH];
   struct string_list *due = NULL;
   char dir[] = RET "/" SAVE_BACKUPS_CORE_CLOUD_SYNC "/saves";
   ret_roots();
   for (k = 0; k <= 10; k++)
   {
      set_time(12, 0, (int)k);
      snprintf(text, sizeof(text), "r%u", k);
      put(ROOT "/ret/Game.srm", text);
      if (k < 10)
         CHECK(save_backups_move_to(dir, ROOT "/ret/Game.srm",
               SAVE_BACKUPS_CORE_CLOUD_SYNC, SAVE_BACKUP_REPLACED, NULL)
               == SAVE_BACKUP_MADE);
   }
   CHECK(save_backups_move_begin(dir, ROOT "/ret/Game.srm",
         SAVE_BACKUPS_CORE_CLOUD_SYNC, SAVE_BACKUP_REPLACED, s, sizeof(s),
         &due, NULL, NULL) == SAVE_BACKUP_MADE);
   CHECK(due && due->size == 1 && path_is_valid(due->elems[0].data)
         && holds(due->elems[0].data, "r0"));
   CHECK(count_files(dir) == 11);
   if (due)
      string_list_free(due);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* A changed setting applies from the next copy made; keep is at
 * least 1. */
static void retention_setter_applies(void)
{
   unsigned k;
   char s[PATH_MAX_LENGTH];
   ret_roots();
   for (k = 1; k <= 5; k++)
      ret_put(s, sizeof(s), k, (k & 1) ? "before-state-load" : "mid-save",
            "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_ALL, 3, 0);
   ret_make(0, "a");
   CHECK(count_files(RET) == 6);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 3, 0);
   CHECK(count_files(RET) == 6);
   ret_make(1, "b");
   CHECK(count_files(RET) == 3);
   CHECK(holds(RET "/Game - 2026-11-03 10-00-05 - 0005-kqmz - Snes9x - before-state-load.srm", "t"));
   CHECK(holds(RET "/Game - 2026-11-03 11-00-01 - 0007-kqmz - Snes9x - before-state-load.srm", "b"));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 0, 0);
   ret_make(2, "c");
   CHECK(count_files(RET) == 1);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* A mode past Thin Over Time leaves the policy as it was */
static void retention_setter_rejects(void)
{
   unsigned k, mode;
   static const char *const planted[] = {
      RET "/Game - 2026-11-03 10-58-00 - 0001-kqmz - Snes9x - before-state-load.srm",
      RET "/Game - 2026-11-03 10-58-30 - 0002-kqmz - Snes9x - before-state-load.srm",
      RET "/Game - 2026-11-03 10-59-00 - 0003-kqmz - Snes9x - before-state-load.srm"
   };
   for (mode = SAVE_BACKUPS_RETAIN_THIN + 1; mode <= 7; mode++)
   {
      ret_roots();
      for (k = 0; k < 3; k++)
         put(planted[k], "t");
      save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 2, 0);
      save_backups_set_retention((enum save_backups_retention)mode, 3, 0);
      ret_make(0, "a");
      CHECK(count_files(RET) == 2);
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* A changed-elsewhere copy is a one-off: newer copies of the repeating
 * reasons never thin it. */
static void retention_changed_elsewhere_kept(void)
{
   unsigned k, mode;
   for (mode = 0; mode < 2; mode++)
   {
      ret_roots();
      save_backups_set_retention(mode ? SAVE_BACKUPS_RETAIN_THIN
            : SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
      set_time(11, 0, 1);
      CHECK(save_backups_copy_image(ROOT "/ret/Game.srm",
            SAVE_BACKUP_CHANGED_ELSEWHERE, "elsewhere", 9, true, NULL)
            == SAVE_BACKUP_MADE);
      ret_make(2, "b");
      for (k = 3; k < 5; k++)
      {
         set_time(11, 0, (int)k);
         CHECK(save_backups_copy_image(ROOT "/ret/Game.srm",
               SAVE_BACKUP_MID_SAVE, "c", 1, true, NULL)
               == SAVE_BACKUP_MADE);
      }
      CHECK(count_reason(RET, "changed-elsewhere") == 1);
      /* Thinned, the bucket's oldest stays */
      CHECK(count_reason(RET, "before-state-load") == mode);
      CHECK(count_reason(RET, "mid-save") == 1);
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* The auto state Use This Save sets aside (replaced) is kept under
 * Keep Newest 1 and Thin Over Time; its timeline is still pruned */
static void retention_used_state_kept(void)
{
   unsigned mode, k;
   char text[8];
   char dir[] = ROOT "/usedstate/backups";
   save_backups_set_roots(ROOT "/usedstate", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   for (mode = 0; mode < 2; mode++)
   {
      save_backups_set_retention(mode ? SAVE_BACKUPS_RETAIN_THIN
            : SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
      set_time(15 + (int)mode, 0, 0);
      put(ROOT "/usedstate/Game.state.auto", mode ? "old1" : "old0");
      CHECK(save_backups_move_to(dir, ROOT "/usedstate/Game.state.auto",
            NULL, SAVE_BACKUP_REPLACED, NULL) == SAVE_BACKUP_MADE);
      for (k = 1; k < 4; k++)
      {
         set_time(15 + (int)mode, 0, (int)k);
         snprintf(text, sizeof(text), "a%u", k);
         put(ROOT "/usedstate/Game.state.auto", text);
         CHECK(save_backups_move_to(dir, ROOT "/usedstate/Game.state.auto",
               NULL, SAVE_BACKUP_NOT_LOADED, NULL) == SAVE_BACKUP_MADE);
      }
      CHECK(count_state_reason(dir, "replaced") == mode + 1);
      if (!mode)
         CHECK(count_state_reason(dir, "not-loaded") == 1);
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* The save Use This Save replaces is kept as its auto state is: a
 * state load's copy in the same bucket, the session's first, never
 * thins it */
static void retention_used_save_kept(void)
{
   unsigned mode, seq;
   struct save_backups_places p;
   const char *game = ROOT "/usedsave/Game.srm";
   char dir[]       = ROOT "/usedsave/backups";
   save_backups_set_roots(ROOT "/usedsave", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   for (mode = 0; mode < 2; mode++)
   {
      save_backups_set_retention(mode ? SAVE_BACKUPS_RETAIN_THIN
            : SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
      put(game, mode ? "old1" : "old0");
      set_time(15 + (int)mode, 0, 5);
      CHECK(save_backups_places_of(game, &p));
      CHECK(save_backups_copy_image_places(game, &p, SAVE_BACKUP_REPLACED,
            mode ? "old1" : "old0", 4, true) == SAVE_BACKUP_MADE);
      save_backups_places_free(&p);
      put(game, mode ? "used1" : "used0");
      set_time(15 + (int)mode, 0, 20);
      seq = 0;
      CHECK(save_backups_copy_file_at(game, SAVE_BACKUP_BEFORE_STATE_LOAD,
            true, &seq, NULL) == SAVE_BACKUP_MADE);
      CHECK(count_reason(dir, "replaced") == mode + 1);
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* A copy of Game.srm holding @text, made at 2026-@mon-@day
 * @hour-@minute-@sec */
static void thin_make(int mon, int day, int hour, int minute, int sec,
      const char *text)
{
   set_date(2026, mon, day, hour, minute, sec);
   CHECK(save_backups_copy_image(ROOT "/ret/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true, NULL)
         == SAVE_BACKUP_MADE);
}

/* Civil seconds of a name's time, over month, leap day and year ends */
static void retention_secs(void)
{
   CHECK(save_backups_secs("1970-01-01 00-00-00") == 0);
   CHECK(save_backups_secs("2026-03-01 00-00-00")
         - save_backups_secs("2026-02-28 23-59-59") == 1);
   CHECK(save_backups_secs("2028-03-01 00-00-00")
         - save_backups_secs("2028-02-28 00-00-00") == 2 * 86400);
   CHECK(save_backups_secs("2027-01-01 00-00-00")
         - save_backups_secs("2026-12-31 23-59-59") == 1);
}

/* Per bucket the newest: 30 s under an hour, an hour under a day, a
 * day under 30 days, then a week from Thursday. Under an hour the
 * oldest too. */
static void retention_thin_buckets(void)
{
   unsigned k;
   const char *kept[] = {
      RET "/Game - 2026-11-03 12-59-50 - 0014-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-11-03 12-59-40 - 0012-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-11-03 12-59-29 - 0011-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-11-03 12-00-01 - 0010-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-11-03 12-00-00 - 0009-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-11-03 11-30-00 - 0008-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-11-02 13-00-01 - 0006-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-11-02 13-00-00 - 0005-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-10-04 13-00-00 - 0003-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-09-30 13-00-00 - 0001-kqmz - Snes9x - mid-save.srm"
   };
   const char *removed[] = {
      RET "/Game - 2026-11-03 12-59-45 - 0013-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-11-03 11-00-00 - 0007-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-11-02 01-00-00 - 0004-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-10-04 12-00-00 - 0002-kqmz - Snes9x - mid-save.srm"
   };
   ret_roots();
   for (k = 0; k < 10; k++)
      put(kept[k], "t");
   for (k = 0; k < 4; k++)
      put(removed[k], "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP, 0);
   thin_make(11, 3, 13, 0, 0, "made");
   CHECK(all_valid(kept, 10) && none_valid(removed, 4));
   CHECK(count_files(RET) == 11);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* State loads seconds apart: the first one's copy, the progress made
 * until then, stays beside the newest; an hour later only its hour's
 * newest does. */
static void retention_thin_burst(void)
{
   const char *first = RET "/Game - 2026-11-03 13-00-01 - 0001-kqmz - Snes9x - before-state-load.srm";
   const char *last  = RET "/Game - 2026-11-03 13-00-09 - 0003-kqmz - Snes9x - before-state-load.srm";
   ret_roots();
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP, 0);
   thin_make(11, 3, 13, 0, 1, "progress");
   thin_make(11, 3, 13, 0, 5, "a");
   CHECK(count_files(RET) == 2 && holds(first, "progress"));
   thin_make(11, 3, 13, 0, 9, "b");
   CHECK(count_files(RET) == 2 && holds(first, "progress") && holds(last, "b"));
   thin_make(11, 3, 14, 30, 0, "c");
   CHECK(count_files(RET) == 2 && holds(last, "b"));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Past the maximum age a copy goes, but never one named before the
 * floor. */
static void retention_thin_max_age(void)
{
   const char *kept[] = {
      RET "/Game - 1970-01-02 00-00-00 - 0001-kqmz - Snes9x - mid-save.srm",
      RET "/Game - 2026-09-30 13-00-00 - 0003-kqmz - Snes9x - mid-save.srm"
   };
   const char *old = RET "/Game - 2026-08-01 13-00-00 - 0002-kqmz - Snes9x - mid-save.srm";
   ret_roots();
   put(kept[0], "t");
   put(kept[1], "t");
   put(old, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP, 40);
   thin_make(11, 3, 13, 0, 0, "made");
   CHECK(all_valid(kept, 2) && !path_is_valid(old));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* A session dated 1970, before the clock was set, then the real date:
 * the 1970 names are before the floor. */
static void retention_clock_1970(void)
{
   unsigned k;
   static char old[20][128];
   const char *olds[20];
   ret_roots();
   for (k = 0; k < 20; k++)
   {
      snprintf(old[k], sizeof(old[k]), RET "/Game - 1970-01-01 00-00-%02u"
            " - %04u-kqmz - Snes9x - mid-save.srm", k, k + 1);
      olds[k] = old[k];
      put(old[k], "t");
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP, 0);
   thin_make(11, 3, 13, 0, 0, "a");
   thin_make(11, 3, 13, 0, 30, "b");
   CHECK(count_files(RET) == 22);
   CHECK(all_valid(olds, 20));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* A clock stuck or set back thins nothing, nor does one behind a name
 * dated later. */
static void retention_clock_stuck(void)
{
   ret_roots();
   put(RET "/Game - 2026-11-03 12-59-40 - 0001-kqmz - Snes9x - mid-save.srm", "t");
   put(RET "/Game - 2026-11-03 12-59-50 - 0002-kqmz - Snes9x - mid-save.srm", "t");
   put(RET "/Game - 2026-11-03 13-00-00 - 0003-kqmz - Snes9x - mid-save.srm", "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP, 0);
   thin_make(11, 3, 13, 0, 0, "a");
   CHECK(count_files(RET) == 3 + 1);
   thin_make(11, 3, 12, 0, 0, "b");
   CHECK(count_files(RET) == 4 + 1);
   put(RET "/Game - 2027-01-01 00-00-00 - 0006-kqmz - Snes9x - mid-save.srm", "t");
   thin_make(11, 3, 14, 0, 0, "c");
   CHECK(count_files(RET) == 6 + 1);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Daylight saving's hour back reads as a clock set back; past the
 * newest name, thinning goes on. */
static void retention_dst_fall_back(void)
{
   const char *early = RET "/Game - 2026-11-01 01-50-00 - 0001-kqmz - Snes9x - mid-save.srm";
   const char *mid   = RET "/Game - 2026-11-01 01-50-05 - 0002-kqmz - Snes9x - mid-save.srm";
   const char *late  = RET "/Game - 2026-11-01 01-50-10 - 0003-kqmz - Snes9x - mid-save.srm";
   const char *back  = RET "/Game - 2026-11-01 01-10-00 - 0004-kqmz - Snes9x - before-state-load.srm";
   ret_roots();
   put(early, "t");
   put(mid, "t");
   put(late, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP, 0);
   thin_make(11, 1, 1, 10, 0, "a");
   CHECK(path_is_valid(early) && path_is_valid(mid) && path_is_valid(late)
         && holds(back, "a"));
   thin_make(11, 1, 2, 30, 0, "b");
   CHECK(path_is_valid(early) && !path_is_valid(mid) && path_is_valid(late)
         && path_is_valid(back));
   CHECK(count_files(RET) == 4);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Copies made in one second: the newest and the oldest by number stay,
 * whichever order the folder lists them in. */
static void retention_same_second(void)
{
   unsigned pass;
   const char *s5 = RET "/Game - 2026-11-03 12-59-50 - 0005-kqmz - Snes9x - mid-save.srm";
   const char *s6 = RET "/Game - 2026-11-03 12-59-50 - 0006-kqmz - Snes9x - mid-save.srm";
   const char *s7 = RET "/Game - 2026-11-03 12-59-50 - 0007-kqmz - Snes9x - mid-save.srm";
   for (pass = 0; pass < 2; pass++)
   {
      ret_roots();
      put(s5, "t");
      put(s6, "t");
      put(s7, "t");
      save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP,
            0);
      list_reversed = pass == 1;
      thin_make(11, 3, 13, 0, 0, "made");
      list_reversed = false;
      CHECK(path_is_valid(s5) && !path_is_valid(s6) && path_is_valid(s7));
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Newest in our copies' buckets, the held copy and a name that may be
 * a longer name's cut are in no timeline: neither holds a bucket nor
 * goes. */
static void retention_thin_exempt(void)
{
   unsigned k, seq;
   char core[127], near_20[PATH_MAX_LENGTH];
   const char *ours_10 = RET "/Game - 2026-11-03 12-59-10 - 0001-kqmz - Snes9x - mid-save.srm";
   const char *ours_40 = RET "/Game - 2026-11-03 12-59-40 - 0003-kqmz - Snes9x - mid-save.srm";
   const char *held_50 = RET "/Game - 2026-11-03 12-59-50 - 0004-kqmz - Snes9x - mid-save.srm";
   /* Near its name's limit, as in retention_exemptions */
   for (k = 0; k < 42; k++)
      memcpy(core + 3 * k, "\xE3\x81\x82", 3);
   core[126] = '\0';
   snprintf(near_20, sizeof(near_20), RET "/Game - 2026-11-03 12-59-20"
         " - 0002-kqmz - %s - mid-save.srm", core);
   ret_roots();
   put(ours_10, "t");
   put(near_20, "t");
   put(ours_40, "t");
   put(held_50, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP, 0);
   set_time(13, 0, 0);
   seq = 4;
   CHECK(save_backups_copy_image(ROOT "/ret/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "made", 4, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(  path_is_valid(ours_40) && path_is_valid(held_50)
         && path_is_valid(ours_10) && path_is_valid(near_20));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Weeks run Thursday to Wednesday */
static void retention_thin_week_thursday(void)
{
   const char *wed = RET "/Game - 2026-09-23 23-59-59 - 0001-kqmz - Snes9x - mid-save.srm";
   const char *thu = RET "/Game - 2026-09-24 00-00-00 - 0002-kqmz - Snes9x - mid-save.srm";
   const char *end = RET "/Game - 2026-09-30 23-59-59 - 0003-kqmz - Snes9x - mid-save.srm";
   ret_roots();
   put(wed, "t");
   put(thu, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP, 0);
   thin_make(11, 3, 13, 0, 0, "a");
   CHECK(path_is_valid(wed) && path_is_valid(thu));
   ret_roots();
   put(thu, "t");
   put(end, "t");
   thin_make(11, 3, 13, 0, 0, "b");
   CHECK(!path_is_valid(thu) && path_is_valid(end));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Thin Over Time hands what it prunes to a caller's deferred list, the
 * file left on disk */
static void retention_thin_due(void)
{
   char s[PATH_MAX_LENGTH];
   struct string_list *due = NULL;
   const char *a = RET "/Game - 2026-11-03 12-59-40 - 0001-kqmz - Snes9x - mid-save.srm";
   const char *b = RET "/Game - 2026-11-03 12-59-45 - 0002-kqmz - Snes9x - mid-save.srm";
   const char *c = RET "/Game - 2026-11-03 12-59-50 - 0003-kqmz - Snes9x - mid-save.srm";
   ret_roots();
   put(a, "t");
   put(b, "t");
   put(c, "t");
   put(ROOT "/ret/Game.srm", "g");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP, 0);
   set_time(13, 0, 0);
   CHECK(save_backups_move_begin(RET, ROOT "/ret/Game.srm", NULL,
         SAVE_BACKUP_MID_SAVE, s, sizeof(s), &due, NULL, NULL)
         == SAVE_BACKUP_MADE);
   CHECK(due && due->size == 1 && same_path(due->elems[0].data, b));
   CHECK(path_is_valid(a) && path_is_valid(b) && path_is_valid(c));
   if (due)
      string_list_free(due);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

#define REC ROOT "/rr/cfg/recovery"

static void rr_roots(void)
{
   rm_tree(ROOT "/rr");
   save_backups_set_roots(ROOT "/rr", NULL, NULL, NULL, ROOT "/rr/cfg",
         NULL, "Snes9x");
}

/* @game's recovery file numbered @seq, named at 2026-11-03
 * 10-00-<seq>, into @s */
static void rr_put(char *s, size_t len, const char *game, unsigned seq,
      const char *text)
{
   snprintf(s, len, REC "/%s - 2026-11-03 10-00-%02u - %04u-kqmz"
         " - Snes9x - unsaved.srm", game, seq, seq);
   put(s, text);
}

/* As rr_put(), named at @time */
static void rr_put_at(char *s, size_t len, const char *time, unsigned seq,
      const char *text)
{
   snprintf(s, len, REC "/Game - %s - %04u-kqmz - Snes9x - unsaved.srm",
         time, seq);
   put(s, text);
}

/* A prune predicate: every file but the one named @data */
static bool rr_prune(const char *file, void *data)
{
   return !data || !string_is_equal(path_basename_nocompression(file),
         path_basename_nocompression((const char*)data));
}

/* A recovery file of Game.srm made in REC at 11-00-00, pruning there
 * what rr_prune() takes but @refused */
static void rr_make(const char *text, const char *refused)
{
   char s[PATH_MAX_LENGTH];
   set_time(11, 0, 0);
   CHECK(save_backups_recover_mine(s, sizeof(s), ROOT "/rr/Game.srm", text,
         strlen(text), false, false, NULL, NULL, rr_prune, NULL, (void*)refused));
}

/* A file made in a recovery folder prunes its save's there; another
 * game's stay. */
static void retention_recovery_newest(void)
{
   unsigned k;
   static char game[4][PATH_MAX_LENGTH];
   char s[PATH_MAX_LENGTH];
   rr_roots();
   for (k = 0; k < 4; k++)
      rr_put(game[k], sizeof(game[k]), "Game", k + 1, "t");
   rr_put(s, sizeof(s), "Other", 1, "t");
   rr_put(s, sizeof(s), "Other", 2, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 2, 0);
   rr_make("made", NULL);
   CHECK(count_game(REC, "Game") == 2 && count_game(REC, "Other") == 2);
   CHECK(path_is_valid(game[3]));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* A file the predicate refuses is in no timeline */
static void retention_recovery_refused(void)
{
   char a[PATH_MAX_LENGTH], b[PATH_MAX_LENGTH], c[PATH_MAX_LENGTH];
   rr_roots();
   rr_put(a, sizeof(a), "Game", 1, "t");
   rr_put(b, sizeof(b), "Game", 2, "t");
   rr_put(c, sizeof(c), "Game", 3, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   rr_make("made", a);
   CHECK(path_is_valid(a) && !path_is_valid(b) && !path_is_valid(c));
   CHECK(count_game(REC, "Game") == 2);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

static unsigned rr_told_made, rr_told_gone;
static char rr_told_name[PATH_MAX_LENGTH];

/* A save_backups_told_t: counts the files made and those pruned, once
 * gone */
static void rr_told(const char *file, bool made, void *data)
{
   (void)data;
   if (made)
   {
      rr_told_made++;
      strlcpy(rr_told_name, file, sizeof(rr_told_name));
   }
   else if (!path_is_valid(file))
      rr_told_gone++;
}

/* The caller hears of the file made and of each pruned */
static void retention_recovery_told(void)
{
   char a[PATH_MAX_LENGTH], b[PATH_MAX_LENGTH], s[PATH_MAX_LENGTH];
   rr_roots();
   rr_put(a, sizeof(a), "Game", 1, "t");
   rr_put(b, sizeof(b), "Game", 2, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   rr_told_made = rr_told_gone = 0;
   set_time(11, 0, 0);
   CHECK(save_backups_recover_mine(s, sizeof(s), ROOT "/rr/Game.srm", "made",
         4, false, false, NULL, NULL, rr_prune, rr_told, NULL));
   CHECK(rr_told_made == 1 && string_is_equal(rr_told_name, s));
   CHECK(rr_told_gone == 2 && !path_is_valid(a) && !path_is_valid(b));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Without a predicate no recovery file is pruned */
static void retention_recovery_no_predicate(void)
{
   unsigned k;
   char s[PATH_MAX_LENGTH];
   rr_roots();
   for (k = 1; k <= 3; k++)
      rr_put(s, sizeof(s), "Game", k, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   set_time(11, 0, 0);
   CHECK(save_backups_recover_away(s, sizeof(s), ROOT "/rr/Game.srm", "a",
         1, false));
   CHECK(save_backups_recover_new(s, sizeof(s), ROOT "/rr/Game.srm", "b", 1,
         false));
   CHECK(save_backups_recover_mine(s, sizeof(s), ROOT "/rr/Game.srm", "c", 1,
         false, false, NULL, NULL, NULL, NULL, NULL));
   CHECK(count_game(REC, "Game") == 6);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* The newest recovery file newer than the save stays: counted under
 * Keep Newest; under Thin Over Time kept in a newer one's bucket, and
 * holding its own. A refused file has the newest time, so the newest
 * a write may reuse is not the guard. */
static void retention_recovery_guard(void)
{
   unsigned pass;
   static char guarded[PATH_MAX_LENGTH], refused[PATH_MAX_LENGTH];
   static char older[PATH_MAX_LENGTH], s[PATH_MAX_LENGTH];
   int64_t t = (int64_t)time(NULL) + 1000;
   rr_roots();
   put(ROOT "/rr/Game.srm", "save");
   CHECK(path_set_mtime(ROOT "/rr/Game.srm", t));
   rr_put(guarded, sizeof(guarded), "Game", 1, "g");
   CHECK(path_set_mtime(guarded, t + 100));
   rr_put(refused, sizeof(refused), "Game", 2, "r");
   CHECK(path_set_mtime(refused, t + 200));
   rr_put(s, sizeof(s), "Game", 3, "t");
   rr_put(s, sizeof(s), "Game", 4, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   rr_make("made", refused);
   CHECK(path_is_valid(guarded) && count_game(REC, "Game") == 3);
   for (pass = 0; pass < 2; pass++)
   {
      rr_roots();
      put(ROOT "/rr/Game.srm", "save");
      CHECK(path_set_mtime(ROOT "/rr/Game.srm", t));
      rr_put_at(older, sizeof(older), "2026-10-29 08-00-00", 1, "t");
      rr_put_at(guarded, sizeof(guarded), "2026-10-29 09-00-00", 2, "g");
      CHECK(path_set_mtime(guarded, t + 100));
      rr_put_at(refused, sizeof(refused), "2026-10-20 08-00-00", 3, "r");
      CHECK(path_set_mtime(refused, t + 200));
      /* A newer one holds the day */
      if (!pass)
         rr_put_at(s, sizeof(s), "2026-10-29 10-00-00", 4, "t");
      save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP,
            10);
      rr_make("made", refused);
      CHECK(path_is_valid(guarded) && !path_is_valid(older));
      CHECK(count_game(REC, "Game") == (pass ? 3u : 4u));
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* The newest file a write may take again stays, though older than the
 * save */
static void retention_recovery_reuse_kept(void)
{
   char newest[PATH_MAX_LENGTH], s[PATH_MAX_LENGTH];
   int64_t t = (int64_t)time(NULL) + 1000;
   rr_roots();
   put(ROOT "/rr/Game.srm", "save");
   CHECK(path_set_mtime(ROOT "/rr/Game.srm", t));
   rr_put(newest, sizeof(newest), "Game", 1, "n");
   CHECK(path_set_mtime(newest, t - 500));
   rr_put(s, sizeof(s), "Game", 2, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   rr_make("made", NULL);
   CHECK(path_is_valid(newest) && !path_is_valid(s));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

static unsigned rr_calls;
static unsigned rr_calls_max;

/* rr_prune() for the first rr_calls_max calls, then refusing all, as
 * once another maker is counted */
static bool rr_prune_counted(const char *file, void *data)
{
   return ++rr_calls <= rr_calls_max && rr_prune(file, data);
}

/* One reading of the predicate per file decides both what may go and
 * the guard: a maker counted after it changes neither. */
static void retention_recovery_one_reading(void)
{
   static char guarded[PATH_MAX_LENGTH], refused[PATH_MAX_LENGTH];
   static char a[PATH_MAX_LENGTH], b[PATH_MAX_LENGTH], s[PATH_MAX_LENGTH];
   int64_t t = (int64_t)time(NULL) + 1000;
   rr_roots();
   put(ROOT "/rr/Game.srm", "save");
   CHECK(path_set_mtime(ROOT "/rr/Game.srm", t));
   rr_put(guarded, sizeof(guarded), "Game", 1, "g");
   CHECK(path_set_mtime(guarded, t + 100));
   rr_put(refused, sizeof(refused), "Game", 2, "r");
   CHECK(path_set_mtime(refused, t + 200));
   rr_put(a, sizeof(a), "Game", 3, "t");
   rr_put(b, sizeof(b), "Game", 4, "t");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   rr_calls     = 0;
   rr_calls_max = 4;
   set_time(11, 0, 0);
   CHECK(save_backups_recover_mine(s, sizeof(s), ROOT "/rr/Game.srm", "made",
         4, false, false, NULL, NULL, rr_prune_counted, NULL, refused));
   CHECK(rr_calls == 4);
   CHECK(path_is_valid(guarded) && path_is_valid(refused));
   CHECK(!path_is_valid(a) && !path_is_valid(b));
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* With the save missing or empty the newest recovery file stays past
 * the maximum age; older ones go. */
static void retention_guard_missing_save(void)
{
   unsigned pass;
   static char guarded[PATH_MAX_LENGTH], refused[PATH_MAX_LENGTH];
   static char a[PATH_MAX_LENGTH], b[PATH_MAX_LENGTH];
   int64_t t = (int64_t)time(NULL) + 1000;
   for (pass = 0; pass < 2; pass++)
   {
      rr_roots();
      /* Empty, and newer than the guard: as old as a missing one */
      if (pass)
      {
         put(ROOT "/rr/Game.srm", "");
         CHECK(path_set_mtime(ROOT "/rr/Game.srm", t + 150));
      }
      rr_put_at(guarded, sizeof(guarded), "2026-10-29 10-00-00", 1, "g");
      CHECK(path_set_mtime(guarded, t + 100));
      rr_put_at(refused, sizeof(refused), "2026-10-29 10-00-01", 2, "r");
      CHECK(path_set_mtime(refused, t + 200));
      rr_put_at(a, sizeof(a), "2026-10-29 10-00-02", 3, "t");
      rr_put_at(b, sizeof(b), "2026-10-29 10-00-03", 4, "t");
      save_backups_set_retention(SAVE_BACKUPS_RETAIN_THIN, SAVE_BACKUPS_KEEP,
            1);
      rr_make("made", refused);
      CHECK(path_is_valid(guarded) && !path_is_valid(a) && !path_is_valid(b));
      CHECK(count_game(REC, "Game") == 3);
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* A recovery file made beside the save prunes none there */
static void retention_beside_unsaved_never(void)
{
   const char *older = ROOT "/rr/backups/Game - 2026-11-03 10-00-01 - 0001-kqmz - Snes9x - unsaved.srm";
   char s[PATH_MAX_LENGTH];
   rr_roots();
   put(older, "never");
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   set_time(11, 0, 0);
   CHECK(save_backups_recover_mine(s, sizeof(s), ROOT "/rr/Game.srm", "b", 1,
         false, true, NULL, NULL, rr_prune, NULL, NULL));
   CHECK(holds(older, "never") && count_game(ROOT "/rr/backups", "Game") == 2);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Keep Newest 1 at each maker: the older file of the made one's
 * timeline goes, in a recovery folder only with a predicate. */
static void retention_call_sites(void)
{
   unsigned k;
   bool existing;
   enum save_backups_place place;
   static char older[PATH_MAX_LENGTH], s[PATH_MAX_LENGTH];
   const char *game = ROOT "/ret/Game.srm";
   const char *rr   = ROOT "/rr/Game.srm";
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   for (k = 0; k < 6; k++)
   {
      ret_roots();
      ret_put(older, sizeof(older), 1, "before-state-load", "t");
      put(game, "g");
      set_time(11, 0, 0);
      switch (k)
      {
         case 0:
            CHECK(save_backups_copy_image(game, SAVE_BACKUP_BEFORE_STATE_LOAD,
                  "m", 1, true, NULL) == SAVE_BACKUP_MADE);
            break;
         case 1:
            CHECK(save_backups_copy_image_at(game,
                  SAVE_BACKUP_BEFORE_STATE_LOAD, "m", 1, true, NULL, &place)
                  == SAVE_BACKUP_MADE);
            break;
         case 2:
            CHECK(save_backups_copy_file_at(game,
                  SAVE_BACKUP_BEFORE_STATE_LOAD, true, NULL, &place)
                  == SAVE_BACKUP_MADE);
            break;
         case 3:
            CHECK(save_backups_copy_to(RET, game, NULL,
                  SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0, true)
                  == SAVE_BACKUP_MADE);
            break;
         case 4:
            CHECK(save_backups_move_to(RET, game, NULL, SAVE_BACKUP_MID_SAVE,
                  NULL) == SAVE_BACKUP_MADE);
            break;
         default:
            /* As task_save.c's copy job: named, written, then retained */
            CHECK(name_copy(s, sizeof(s), RET, game, NULL,
                  SAVE_BACKUP_BEFORE_STATE_LOAD) == SAVE_BACKUP_MADE);
            put(s, "m");
            CHECK(save_backups_retain_made(RET, game, NULL,
                  SAVE_BACKUP_BEFORE_STATE_LOAD, s, NULL));
            break;
      }
      CHECK(!path_is_valid(older));
   }
   for (k = 0; k < 4; k++)
   {
      rr_roots();
      rr_put(older, sizeof(older), "Game", 1, "t");
      set_time(11, 0, 0);
      switch (k)
      {
         case 0:
            CHECK(save_backups_recover_away(s, sizeof(s), rr, "m", 1, false));
            break;
         case 1:
            CHECK(save_backups_recover_new(s, sizeof(s), rr, "m", 1, false));
            break;
         case 2:
            CHECK(save_backups_recover_found(s, sizeof(s), rr, "m", 1, false,
                  &existing, NULL, NULL, rr_prune, NULL, NULL));
            break;
         default:
            CHECK(save_backups_recover_mine(s, sizeof(s), rr, "m", 1, false,
                  false, NULL, NULL, rr_prune, NULL, NULL));
            break;
      }
      CHECK(path_is_valid(older) == (k < 2));
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Two devices' copies in one folder (a sync tool): one that was
 * offline numbered its newer copies lower; they are kept. */
static void retention_two_devices(void)
{
   unsigned k;
   char name[160];
   char dir[] = ROOT "/two/backups";
   save_backups_set_roots(ROOT "/two", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   for (k = 1; k <= 9; k++)
   {
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 10-00-0%u"
            " - %04u-abcd - Snes9x - before-state-load.srm", dir, k, k);
      put(name, "a");
   }
   for (k = 4; k <= 9; k++)
   {
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 11-00-0%u"
            " - %04u-kqmz - Snes9x - before-state-load.srm", dir, k, k);
      put(name, "b");
   }
   set_time(12, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/two/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "n", 1, true, NULL)
         == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/two/backups/Game - 2026-11-03 12-00-00"
         " - 0010-kqmz - Snes9x - before-state-load.srm", "n"));
   CHECK(count_tagged(dir, 'b') == 6 && count_tagged(dir, 'a') == 3);
   CHECK(holds(ROOT "/two/backups/Game - 2026-11-03 10-00-07"
         " - 0007-abcd - Snes9x - before-state-load.srm", "a"));
}

/* This device's clock set back between its #5 and #6, another's #7
 * made in between: by each device's latest time, #7 is the oldest,
 * in whatever order the folder lists them. */
static void retention_cycle(void)
{
   unsigned k, pass;
   char name[160], dir[64];
   for (pass = 0; pass < 2; pass++)
   {
      snprintf(dir, sizeof(dir), ROOT "/cycle%u/backups", pass);
      for (k = 1; k <= 7; k++)
      {
         snprintf(name, sizeof(name), "%s/Game - 2026-11-03 12-00-0%u"
               " - %04u-cccc - Snes9x - before-state-load.srm", dir, k, k);
         put(name, "c");
      }
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 10-00-00"
            " - 0005-kqmz - Snes9x - before-state-load.srm", dir);
      put(name, "a5");
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 09-10-00"
            " - 0006-kqmz - Snes9x - before-state-load.srm", dir);
      put(name, "a6");
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 09-30-00"
            " - 0007-abcd - Snes9x - before-state-load.srm", dir);
      put(name, "b7");
      snprintf(name, sizeof(name), ROOT "/cycle%u", pass);
      save_backups_set_roots(name, NULL, NULL, NULL, NULL, NULL, "Snes9x");
      snprintf(name, sizeof(name), ROOT "/cycle%u/Game.srm", pass);
      set_time(13, 0, 0);
      list_reversed = pass == 1;
      CHECK(save_backups_copy_image(name, SAVE_BACKUP_BEFORE_STATE_LOAD,
            "n", 1, true, NULL) == SAVE_BACKUP_MADE);
      list_reversed = false;
      CHECK(count_files(dir) == 10);
      CHECK(count_tagged(dir, 'b') == 0 && count_tagged(dir, 'c') == 7);
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 09-10-00"
            " - 0006-kqmz - Snes9x - before-state-load.srm", dir);
      CHECK(holds(name, "a6"));
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 13-00-00"
            " - 0008-kqmz - Snes9x - before-state-load.srm", dir);
      CHECK(holds(name, "n"));
   }
}

/* retention_cycle with this device's latest time in a copy of another
 * reason: its #6 is held up to its cut #5's time all the same, so the
 * other device's #7 is the oldest. */
static void retention_cycle_reasons(void)
{
   unsigned k;
   char name[160];
   char dir[] = ROOT "/cyclecut/backups";
   for (k = 1; k <= 8; k++)
   {
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 12-00-0%u"
            " - %04u-cccc - Snes9x - before-state-load.srm", dir, k, k);
      put(name, "c");
   }
   snprintf(name, sizeof(name), "%s/Game - 2026-11-03 10-00-00"
         " - 0005-kqmz - Snes9x - cut.srm", dir);
   put(name, "a5");
   snprintf(name, sizeof(name), "%s/Game - 2026-11-03 09-30-00"
         " - 0007-abcd - Snes9x - before-state-load.srm", dir);
   put(name, "b7");
   snprintf(name, sizeof(name), "%s/Game - 2026-11-03 09-10-00"
         " - 0006-kqmz - Snes9x - before-state-load.srm", dir);
   put(name, "a6");
   save_backups_set_roots(ROOT "/cyclecut", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   set_time(13, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/cyclecut/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "n", 1, true, NULL)
         == SAVE_BACKUP_MADE);
   CHECK(count_files(dir) == 11);
   CHECK(count_tagged(dir, 'b') == 0 && count_tagged(dir, 'c') == 8);
   CHECK(holds(name, "a6"));
   CHECK(holds(ROOT "/cyclecut/backups/Game - 2026-11-03 13-00-00"
         " - 0009-kqmz - Snes9x - before-state-load.srm", "n"));
}

/* Two devices may give a copy the same number: two names, and the
 * next copy numbers past both. */
static void same_number_two_devices(void)
{
   char dir[] = ROOT "/samenum/backups";
   save_backups_set_roots(ROOT "/samenum", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   put(ROOT "/samenum/backups/Game - 2026-11-03 14-00-00"
         " - 0001-abcd - Snes9x - cut.srm", "o");
   use_device("kqmz");
   set_time(14, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/samenum/Game.srm", SAVE_BACKUP_CUT,
         "1", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/samenum/backups/Game - 2026-11-03 14-00-00"
         " - 0002-kqmz - Snes9x - cut.srm", "1"));
   put(ROOT "/samenum/backups/Game - 2026-11-03 14-00-00"
         " - 0002-abcd - Snes9x - cut.srm", "o");
   CHECK(count_files(dir) == 3);
   CHECK(save_backups_copy_image(ROOT "/samenum/Game.srm", SAVE_BACKUP_CUT,
         "2", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/samenum/backups/Game - 2026-11-03 14-00-00"
         " - 0003-kqmz - Snes9x - cut.srm", "2"));
}

/* A number whose name is taken, here by a copy in flight, goes to the
 * next; 99 taken in a row fail the copy, never written over a file. */
static void backup_taken_number(void)
{
   unsigned k;
   char name[160];
   char dir[] = ROOT "/taken/backups";
   save_backups_set_roots(ROOT "/taken", NULL, NULL, NULL, ROOT "/takencfg",
         ROOT "/takenapp", "Snes9x");
   set_time(5, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/taken/Game.srm", SAVE_BACKUP_CUT,
         "1", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/taken/backups/Game - 2026-11-03 05-00-00 - 0001-kqmz - Snes9x - cut.srm", "1"));
   for (k = 2; k < 100; k++)
   {
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 05-00-00"
            " - %04u-kqmz - Snes9x - cut.srm.tmp", dir, k);
      put(name, "w");
   }
   CHECK(save_backups_copy_image(ROOT "/taken/Game.srm", SAVE_BACKUP_CUT,
         "2", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(holds(ROOT "/taken/backups/Game - 2026-11-03 05-00-00 - 0100-kqmz - Snes9x - cut.srm", "2"));
   for (k = 101; k < 200; k++)
   {
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 05-00-00"
            " - %04u-kqmz - Snes9x - cut.srm.tmp", dir, k);
      put(name, "w");
   }
   CHECK(save_backups_copy_image(ROOT "/taken/Game.srm", SAVE_BACKUP_CUT,
         "3", 1, true, NULL) == SAVE_BACKUP_FAILED);
   CHECK(!path_is_valid(ROOT "/taken/backups/Game - 2026-11-03 05-00-00 - 0200-kqmz - Snes9x - cut.srm"));
   CHECK(count_files(dir) == 2 + 98 + 99);
   CHECK(count_tagged(dir, 'w') == 98 + 99);
   /* out of numbers is not out of room */
   CHECK(!path_is_valid(ROOT "/takencfg/recovery"));
   CHECK(!path_is_valid(ROOT "/takenapp/recovery"));
}

/* Names with no number and numbered ones with a device's tag read back,
 * and what a copy is named reads as made. */
static void backup_parse_tagged(void)
{
   unsigned seq = 0;
   struct save_backup_name p;
   char s[PATH_MAX_LENGTH];
   const char *zelda =
         "Zelda - Part 2 - 2026-11-03 10-00-00 - 0042-kqmz - Snes9x - cut.mcd";
   CHECK(save_backups_parse(zelda, &p));
   CHECK(p.seq == 42 && p.number == 1 && p.game_len == 14);
   CHECK(!strcmp(p.time, "2026-11-03 10-00-00"));
   CHECK(!strcmp(p.eff, p.time) && !strcmp(p.device, "kqmz"));
   CHECK(p.core_len == 6 && !strncmp(zelda + p.core_off, "Snes9x", 6));
   CHECK(p.reason == SAVE_BACKUP_CUT && !strcmp(zelda + p.ext_off, ".mcd"));
   CHECK(save_backups_parse("G - 2026-11-03 10-00-00 - 1-abcd - 42 - cut", &p));
   CHECK(p.seq == 1 && p.core_len == 2 && p.game_len == 1);
   CHECK(!strcmp(p.device, "abcd"));
   CHECK(save_backups_parse("G - 2026-11-03 10-00-00 - 12345-zyxw - S - cut", &p));
   CHECK(p.seq == 12345 && !strcmp(p.device, "zyxw"));
   CHECK(save_backups_parse(
         "G - 2026-11-03 10-00-00 - 999999999-kqmz - S - cut", &p));
   CHECK(p.seq == 999999999u);
   CHECK(!save_backups_parse(
         "G - 2026-11-03 10-00-00 - 1000000000-kqmz - S - cut", &p));
   CHECK(!save_backups_parse(
         "G - 2026-11-03 10-00-00 - 4294967295-kqmz - S - cut", &p));
   /* no number, one whose core is digits */
   CHECK(save_backups_parse("G - 2026-11-03 10-00-00-3 - 42 - cut", &p));
   CHECK(!p.seq && p.number == 3 && p.core_len == 2 && p.game_len == 1);
   CHECK(!p.device[0] && !strcmp(p.eff, p.time));
   CHECK(save_backups_parse("G - 2026-11-03 10-00-00 - S - cut", &p));
   CHECK(!p.seq && p.number == 1 && !p.device[0]);
   /* numbered with no tag, or not a tag */
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 0042 - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 999999999 - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 0042-kqm - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 0042-kqmzz - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 0042-KQMZ - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 0042-kqmi - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 0042-kq1z - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 0042_kqmz - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - -kqmz - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - kqmz - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00-kqmz - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 4294967296-kqmz - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 12345678901-kqmz - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 0000-kqmz - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00 - 00x1-kqmz - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-03 10-00-00-2 - 0001-kqmz - S - cut", &p));
   CHECK(!save_backups_parse("G - 2026-11-3 10-00-00 - 0001-kqmz - S - cut", &p));
   CHECK(!save_backups_parse("2026-11-03 10-00-00 - 0001-kqmz - S - cut", &p));
   CHECK(!save_backups_parse(" - 0001-kqmz - S - cut", &p));

   save_backups_set_roots(ROOT "/parse", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   set_time(10, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/parse/Zelda - Part 2.mcd",
         SAVE_BACKUP_CORE_CHANGED, "z", 1, true, &seq) == SAVE_BACKUP_MADE);
   snprintf(s, sizeof(s), ROOT "/parse/backups/"
         "Zelda - Part 2 - 2026-11-03 10-00-00 - %04u-kqmz - Snes9x"
         " - core-changed.mcd", seq);
   CHECK(seq == 1 && holds(s, "z"));
   CHECK(save_backups_parse(path_basename(s), &p));
   CHECK(p.seq == seq && p.game_len == 14 && !strcmp(p.time, "2026-11-03 10-00-00"));
   CHECK(p.reason == SAVE_BACKUP_CORE_CHANGED && !strcmp(p.device, "kqmz"));
}

/* A long game keeps one cut whatever the number's width, under the
 * name's limit; past the last number, a copy takes it again. */
static void backup_long_numbered(void)
{
   size_t i, n = 0;
   unsigned seq = 0;
   struct save_backup_name p;
   char game[260], path[300], name[PATH_MAX_LENGTH];
   char dir[] = ROOT "/longseq/backups";
   struct dir_listing *l;
   save_backups_set_roots(ROOT "/longseq", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   memset(game, 'L', 210);
   strcpy(game + 210, ".srm");
   snprintf(path, sizeof(path), ROOT "/longseq/%s", game);
   set_time(4, 0, 0);
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "1", 1, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq == 1);
   cut_game(game, dir, "Snes9x", ".srm");
   snprintf(name, sizeof(name), "%s/%s - 2026-11-03 04-00-00 - 99999999-kqmz"
         " - Snes9x - cut.srm", dir, game);
   put(name, "h");
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "2", 1, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq == 100000000u);
   snprintf(name, sizeof(name), "%s/%s - 2026-11-03 04-00-00 - 999999998-kqmz"
         " - Snes9x - cut.srm", dir, game);
   put(name, "h");
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "3", 1, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq > 999999999u);
   set_time(4, 0, 1);
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "4", 1, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq > 999999999u);
   snprintf(name, sizeof(name), "%s/%s - 2026-11-03 04-00-01 - 999999999-kqmz"
         " - Snes9x - cut.srm", dir, game);
   CHECK(holds(name, "4"));
   l = dir_paths_new(dir, NULL, false, true, false, false);
   for (i = 0; l && i < l->size; i++)
   {
      const char *base = path_basename(l->entries[i].name);
      n++;
      CHECK(strlen(base) < SAVE_BACKUPS_NAME_MAX);
      CHECK(save_backups_parse(base, &p));
      CHECK(p.game_len == strlen(game) && !memcmp(base, game, p.game_len));
   }
   CHECK(n == 6);
   if (l)
      dir_listing_free(l);
}

/* A number past the last is no copy's: never pruned, and copies
 * number on from the others. */
static void backup_number_cap(void)
{
   unsigned k, seq;
   char text[8];
   char dir[] = ROOT "/cap/backups";
   const char *odd = ROOT "/cap/backups/"
         "Game - 2026-11-03 03-00-00 - 4294967295-kqmz - Snes9x - before-state-load.srm";
   save_backups_set_roots(ROOT "/cap", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   put(odd, "x");
   for (k = 0; k < 12; k++)
   {
      set_time(3, 1, (int)k);
      snprintf(text, sizeof(text), "c%u", k);
      seq = 0;
      CHECK(save_backups_copy_image(ROOT "/cap/Game.srm",
            SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true, &seq)
            == SAVE_BACKUP_MADE);
      CHECK(seq == k + 1);
   }
   CHECK(holds(odd, "x"));
   CHECK(count_tagged(dir, 'c') == 10);
}

/* Past the last number, copies take it again and their time orders
 * them: the newest are kept, and of them only the session's first
 * beside those. */
static void retention_at_cap(void)
{
   unsigned k, seq, first;
   char text[8], name[160];
   char dir[] = ROOT "/capk/backups";
   save_backups_set_roots(ROOT "/capk", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   for (k = 1; k < 10; k++)
   {
      snprintf(name, sizeof(name), "%s/Game - 2026-11-03 01-00-0%u"
            " - %04u-kqmz - Snes9x - before-state-load.srm", dir, k, k);
      put(name, "o");
   }
   put(ROOT "/capk/backups/Game - 2026-11-03 01-00-30 - 999999999-kqmz"
         " - Snes9x - before-state-load.srm", "r");
   set_time(1, 1, 0);
   seq = 0;
   CHECK(save_backups_copy_image(ROOT "/capk/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "f", 1, true, &seq)
         == SAVE_BACKUP_MADE);
   CHECK(seq > 999999999u && seq <= 0x7FFFFFFFu);
   first = seq;
   for (k = 0; k < 12; k++)
   {
      set_time(1, 2, (int)k);
      snprintf(text, sizeof(text), "n%u", k);
      seq = first;
      CHECK(save_backups_copy_image(ROOT "/capk/Game.srm",
            SAVE_BACKUP_BEFORE_STATE_LOAD, text, strlen(text), true, &seq)
            == SAVE_BACKUP_MADE);
      CHECK(seq > 999999999u && seq != first);
   }
   CHECK(count_files(dir) == 11 && count_tagged(dir, 'n') == 10);
   CHECK(holds(ROOT "/capk/backups/Game - 2026-11-03 01-01-00 - 999999999-kqmz"
         " - Snes9x - before-state-load.srm", "f"));
   CHECK(holds(ROOT "/capk/backups/Game - 2026-11-03 01-02-10 - 999999999-kqmz"
         " - Snes9x - before-state-load.srm", "n10"));
   CHECK(holds(ROOT "/capk/backups/Game - 2026-11-03 01-02-11 - 999999999-kqmz"
         " - Snes9x - before-state-load.srm", "n11"));
   /* held by no one: by time, the oldest at the last number go */
   set_time(1, 3, 0);
   CHECK(save_backups_copy_image(ROOT "/capk/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "z", 1, true, NULL)
         == SAVE_BACKUP_MADE);
   CHECK(count_files(dir) == 10);
   CHECK(count_tagged(dir, 'o') == 0 && count_tagged(dir, 'n') == 9);
   CHECK(holds(ROOT "/capk/backups/Game - 2026-11-03 01-02-11 - 999999999-kqmz"
         " - Snes9x - before-state-load.srm", "n11"));
}

/* A folder there but not listed fails the copy: numbered first, it
 * would be pruned first. */
static void backup_list_failed(void)
{
   char dir[] = ROOT "/nolist/backups";
   save_backups_set_roots(ROOT "/nolist", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   set_time(9, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/nolist/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "a", 1, true, NULL)
         == SAVE_BACKUP_MADE);
   set_time(9, 0, 1);
   list_fails = true;
   CHECK(save_backups_copy_image(ROOT "/nolist/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "b", 1, true, NULL)
         == SAVE_BACKUP_FAILED);
   /* no folder yet: nothing to list */
   CHECK(save_backups_copy_image(ROOT "/nolist/sub/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "c", 1, true, NULL)
         == SAVE_BACKUP_MADE);
   list_fails = false;
   CHECK(count_files(dir) == 1);
   CHECK(holds(ROOT "/nolist/backups/sub/"
         "Game - 2026-11-03 09-00-01 - 0001-kqmz - Snes9x - before-state-load.srm",
         "c"));
}

/* A folder another writer makes while this one lists holds none of
 * this file's copies: the copy is made. */
static void backup_list_made_meanwhile(void)
{
   save_backups_set_roots(ROOT "/meanwhile", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   set_time(9, 0, 0);
   list_makes = true;
   CHECK(save_backups_copy_image(ROOT "/meanwhile/Game.srm",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "a", 1, true, NULL)
         == SAVE_BACKUP_MADE);
   list_makes = false;
   CHECK(holds(ROOT "/meanwhile/backups/"
         "Game - 2026-11-03 09-00-00 - 0001-kqmz - Snes9x - before-state-load.srm",
         "a"));
}

/* A game as long as the limit leaves stays whole: the name keeps room
 * for the widest number and the longest reason, no more. */
static void backup_name_room(void)
{
   char game[200], path[300], name[PATH_MAX_LENGTH];
   long n = game_limit(ROOT "/room/backups", "Snes9x", ".srm");
   save_backups_set_roots(ROOT "/room", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   CHECK(n > 0 && n < (long)sizeof(game));
   if (n <= 0 || n >= (long)sizeof(game))
      return;
   memset(game, 'R', (size_t)n);
   game[n] = '\0';
   snprintf(path, sizeof(path), ROOT "/room/%s.srm", game);
   set_time(2, 0, 0);
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "r", 1, true, NULL)
         == SAVE_BACKUP_MADE);
   snprintf(name, sizeof(name), ROOT "/room/backups/%s - 2026-11-03 02-00-00"
         " - 0001-kqmz - Snes9x - cut.srm", game);
   CHECK(holds(name, "r"));
   CHECK(strlen(path_basename(name)) + 5 + 14 < SAVE_BACKUPS_NAME_MAX);
}

#ifdef SAVE_BACKUPS_PATH_MAX
/* ROOT "/<name>/dd..d", with the d that make the path of a file in it,
 * up to its name, @len UTF-16 units long; false when the run folder is
 * too long for that. */
static bool deep_dir(char *dir, size_t size, const char *name, long len)
{
   long k;
   size_t _len = (size_t)snprintf(dir, size, ROOT "/%s", name);
   k           = len - full_units(dir) - 2;
   if (k < 1 || _len + 1 + (size_t)k >= size)
      return false;
   dir[_len++] = '/';
   memset(dir + _len, 'd', (size_t)k);
   dir[_len + k] = '\0';
   return true;
}

/* @path's own folder in <config>/recovery, named by its CRC-32 */
static void recovery_folder(char *s, size_t len, const char *path)
{
   snprintf(s, len, ROOT "/config/recovery/%08lx", (unsigned long)
         encoding_crc32(0, (const uint8_t*)path, strlen(path)));
}

/* In a deep folder only the game is cut, at a character, to what fits
 * beside the mark: the copy is made and reads back, and its recovery
 * file is found. A file whose whole name is the cut's prefix and
 * another character is not taken for it. */
static void backup_deep(void)
{
   struct save_backup_name p;
   char game[160];
   char *q, *r;
   static char dir[512], path[PATH_MAX_LENGTH];
   static char s[PATH_MAX_LENGTH], t[PATH_MAX_LENGTH], u[PATH_MAX_LENGTH];
   /* 24 units for the game */
   CHECK(deep_dir(dir, sizeof(dir), "deep",
         SAVE_BACKUPS_PATH_MAX - 4 - 72 - 24));
   CHECK(game_limit(dir, "Snes9x", ".srm") == 24);
   set_time(21, 0, 0);
   memcpy(game, "Deep", 4);
   memset(game + 4, 'x', 19);
   strcpy(game + 23, "Q.srm");
   fill_pathname_join(path, dir, game, sizeof(path));
   CHECK(save_backups_copy_to(dir, path, "Snes9x", SAVE_BACKUP_CUT,
         "d1", 2, true) == SAVE_BACKUP_MADE);
   game[24] = '\0';
   snprintf(s, sizeof(s), "%s/%s - 2026-11-03 21-00-00 - 0001-kqmz - Snes9x"
         " - cut.srm", dir, game);
   CHECK(holds(s, "d1"));
   memset(game + 4, 'x', 100);
   strcpy(game + 104, ".srm");
   fill_pathname_join(path, dir, game, sizeof(path));
   CHECK(save_backups_copy_to(dir, path, "Snes9x", SAVE_BACKUP_CUT,
         "d1", 2, true) == SAVE_BACKUP_MADE);
   CHECK(save_backups_copy_to(dir, path, "Snes9x",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "d2", 2, true) == SAVE_BACKUP_MADE);
   strcpy(game + 23, "~");
   snprintf(s, sizeof(s), "%s/%s - 2026-11-03 21-00-00 - 0001-kqmz - Snes9x"
         " - cut.srm", dir, game);
   CHECK(holds(s, "d1"));
   snprintf(s, sizeof(s), "%s/%s - 2026-11-03 21-00-00 - 0002-kqmz - Snes9x"
         " - before-state-load.srm", dir, game);
   CHECK(holds(s, "d2"));
   CHECK(full_units(s) + 4 <= SAVE_BACKUPS_PATH_MAX);
   CHECK(save_backups_parse(path_basename(s), &p));
   CHECK(p.game_len == 24 && p.seq == 2);
   CHECK(p.reason == SAVE_BACKUP_BEFORE_STATE_LOAD);

   /* a 4-byte character is 2 units */
   memset(game, 'e', 22);
   strcpy(game + 22, "\xF0\x9F\x98\x80 tail.srm");
   fill_pathname_join(path, dir, game, sizeof(path));
   CHECK(save_backups_copy_to(dir, path, "Snes9x", SAVE_BACKUP_CUT,
         "d3", 2, true) == SAVE_BACKUP_MADE);
   strcpy(game + 22, "~");
   snprintf(s, sizeof(s), "%s/%s - 2026-11-03 21-00-00 - 0001-kqmz - Snes9x"
         " - cut.srm", dir, game);
   CHECK(holds(s, "d3"));
   memset(game, 'f', 22);
   strcpy(game + 22, "\xF0\x9F\x98\x80.srm");
   fill_pathname_join(path, dir, game, sizeof(path));
   CHECK(save_backups_copy_to(dir, path, "Snes9x", SAVE_BACKUP_CUT,
         "d4", 2, true) == SAVE_BACKUP_MADE);
   game[26] = '\0';
   snprintf(s, sizeof(s), "%s/%s - 2026-11-03 21-00-00 - 0001-kqmz - Snes9x"
         " - cut.srm", dir, game);
   CHECK(holds(s, "d4"));

   save_backups_set_roots(dir, NULL, NULL, NULL, NULL, NULL, "Snes9x");
   memcpy(game, "Deep", 4);
   memset(game + 4, 'r', 100);
   strcpy(game + 104, ".srm");
   fill_pathname_join(path, dir, game, sizeof(path));
   CHECK(save_backups_recover(s, sizeof(s), path, "r1", 2, true));
   CHECK(save_backups_find_mine(t, sizeof(t), path, INT64_MIN, NULL, NULL));
   CHECK(*s && same_path(s, t));
   /* a newer one beside it, whole: the cut's prefix and Q */
   strlcpy(u, s, sizeof(u));
   q = strrchr(u, '~');
   r = strstr(u, " 21-00-00 ");
   CHECK(q && r);
   if (q && r)
   {
      *q   = 'Q';
      r[8] = '1';
      put(u, "r1");
      CHECK(save_backups_find_mine(t, sizeof(t), path, INT64_MIN, NULL,
            NULL));
      CHECK(*s && same_path(s, t));
   }
}

/* The shortest cut game is the mark alone. A copy whose name does not
 * fit even so is not made, and its save's copy stays owed. */
static void backup_no_room(void)
{
   struct save_backup_name p;
   static char dir[512], path[PATH_MAX_LENGTH];
   static char s[PATH_MAX_LENGTH];
   set_time(22, 0, 0);
   CHECK(deep_dir(dir, sizeof(dir), "room0", SAVE_BACKUPS_PATH_MAX - 4 - 72));
   CHECK(game_limit(dir, "Snes9x", ".srm") == 0);
   fill_pathname_join(path, dir, "Game.srm", sizeof(path));
   CHECK(save_backups_copy_to(dir, path, "Snes9x",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "n1", 2, true) == SAVE_BACKUP_MADE);
   snprintf(s, sizeof(s),
         "%s/~ - 2026-11-03 22-00-00 - 0001-kqmz - Snes9x - before-state-load.srm",
         dir);
   CHECK(holds(s, "n1"));
   CHECK(save_backups_parse(path_basename(s), &p) && p.game_len == 1);

   /* past the room kept for the longest reason and a 9-digit number, a
    * shorter one fits */
   CHECK(deep_dir(dir, sizeof(dir), "room16",
         SAVE_BACKUPS_PATH_MAX - 4 - 72 + 16));
   fill_pathname_join(path, dir, "Game.srm", sizeof(path));
   CHECK(save_backups_copy_to(dir, path, "Snes9x", SAVE_BACKUP_CUT,
         "n2", 2, true) == SAVE_BACKUP_MADE);
   snprintf(s, sizeof(s), "%s/~ - 2026-11-03 22-00-00 - 0001-kqmz - Snes9x"
         " - cut.srm", dir);
   CHECK(holds(s, "n2"));
   CHECK(save_backups_copy_to(dir, path, "Snes9x",
         SAVE_BACKUP_BEFORE_STATE_LOAD, "n3", 2, true) == SAVE_BACKUP_FAILED);
   CHECK(count_files(dir) == 1);

   CHECK(deep_dir(dir, sizeof(dir), "noroom", SAVE_BACKUPS_PATH_MAX - 29));
   fill_pathname_join(path, dir, "Game.srm", sizeof(path));
   CHECK(save_backups_copy_to(dir, path, "Snes9x", SAVE_BACKUP_CUT,
         "n4", 2, true) == SAVE_BACKUP_FAILED);
   CHECK(count_files(dir) == 0);

   /* a path and its ".tmp" fit in 259 units, not 260; that name is 54 */
   CHECK(deep_dir(dir, sizeof(dir), "edge", SAVE_BACKUPS_PATH_MAX - 4 - 54));
   fill_pathname_join(path, dir, "Game.srm", sizeof(path));
   CHECK(save_backups_copy_to(dir, path, "Snes9x", SAVE_BACKUP_CUT,
         "n5", 2, true) == SAVE_BACKUP_MADE);
   snprintf(s, sizeof(s), "%s/~ - 2026-11-03 22-00-00 - 0001-kqmz - Snes9x"
         " - cut.srm", dir);
   CHECK(holds(s, "n5"));
   CHECK(full_units(s) + 4 == SAVE_BACKUPS_PATH_MAX);
   CHECK(deep_dir(dir, sizeof(dir), "edge1", SAVE_BACKUPS_PATH_MAX - 4 - 53));
   fill_pathname_join(path, dir, "Game.srm", sizeof(path));
   CHECK(save_backups_copy_to(dir, path, "Snes9x", SAVE_BACKUP_CUT,
         "n6", 2, true) == SAVE_BACKUP_FAILED);
   CHECK(count_files(dir) == 0);
}

/* A save so deep that no copy name fits beside it: its copies go to
 * its own folder in <config>/recovery. A folder that can't be made is
 * not a reason to: recovery_chain. */
static void backup_no_room_recovery_dir(void)
{
   enum save_backups_place place;
   static char dir[512], path[PATH_MAX_LENGTH];
   static char s[PATH_MAX_LENGTH], t[256];
   set_time(22, 0, 0);
   roots();
   CHECK(deep_dir(dir, sizeof(dir), "noroom2", SAVE_BACKUPS_PATH_MAX - 29));
   fill_pathname_join(path, dir, "Game.srm", sizeof(path));
   put(path, "r0");
   CHECK(save_backups_copy_file_at(path, SAVE_BACKUP_BEFORE_STATE_LOAD, true,
         NULL, &place) == SAVE_BACKUP_MADE);
   CHECK(place == SAVE_BACKUPS_PLACE_CONFIG);
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "r1", 2, true, NULL)
         == SAVE_BACKUP_MADE);
   recovery_folder(t, sizeof(t), path);
   snprintf(s, sizeof(s), "%s/Game - 2026-11-03 22-00-00"
         " - 0001-kqmz - Snes9x - before-state-load.srm", t);
   CHECK(holds(s, "r0"));
   CHECK(place_names(path, s, true));
   snprintf(s, sizeof(s), "%s/Game - 2026-11-03 22-00-00"
         " - 0002-kqmz - Snes9x - cut.srm", t);
   CHECK(holds(s, "r1"));
   snprintf(s, sizeof(s), "%s/backups", dir);
   CHECK(count_files(s) == 0);
   CHECK(save_backups_copy_file_at(ROOT "/noroom2/Missing.srm", SAVE_BACKUP_CUT,
         true, NULL, NULL) == SAVE_BACKUP_NO_FILE);
}

/* A copy that fails in a recovery folder leaves no folder behind; a
 * recovery folder that can't be made gives way to the next root's. */
static void backup_no_room_recovery_fallbacks(void)
{
   enum save_backups_place place;
   static char dir[512], path[PATH_MAX_LENGTH];
   static char s[PATH_MAX_LENGTH], t[256], u[256];
   set_time(23, 30, 0);
   roots();
   CHECK(deep_dir(dir, sizeof(dir), "noroom3", SAVE_BACKUPS_PATH_MAX - 29));
   fill_pathname_join(path, dir, "Game.srm", sizeof(path));
   recovery_folder(t, sizeof(t), path);
   snprintf(u, sizeof(u), ROOT "/appdata/recovery/%s", path_basename(t));
   write_fails = true;
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "f", 1, false, NULL)
         == SAVE_BACKUP_FAILED);
   write_fails = false;
   CHECK(!path_is_valid(t) && !path_is_valid(u));

   put(ROOT "/rfile/recovery", "file");
   save_backups_set_roots(ROOT "/saves", ROOT "/states", ROOT "/roms",
         ROOT "/system", ROOT "/rfile", ROOT "/appdata", "Snes9x");
   CHECK(save_backups_recovery_dir(s, sizeof(s), path, NULL,
         SAVE_BACKUP_NOT_LOADED));
   CHECK(same_path(s, u));
   put(path, "a");
   CHECK(save_backups_copy_file_at(path, SAVE_BACKUP_CHANGED_ELSEWHERE, true,
         NULL, &place) == SAVE_BACKUP_MADE);
   CHECK(place == SAVE_BACKUPS_PLACE_APP_DATA);
   CHECK(save_backups_place_dir(s, sizeof(s), path, place, true)
         && same_path(s, u));
   CHECK(count_files(u) == 1);
}

/* Two saves of one name, both too deep for a copy name beside them,
 * each past retention: one's copies never prune the other's. */
static void backup_no_room_own_folder(void)
{
   unsigned k;
   char text[16];
   static char dir[512], a[PATH_MAX_LENGTH], b[PATH_MAX_LENGTH];
   static char s[PATH_MAX_LENGTH], t[PATH_MAX_LENGTH];
   roots();
   CHECK(deep_dir(dir, sizeof(dir), "noroomA", SAVE_BACKUPS_PATH_MAX - 29));
   fill_pathname_join(a, dir, "Game.srm", sizeof(a));
   CHECK(deep_dir(dir, sizeof(dir), "noroomB", SAVE_BACKUPS_PATH_MAX - 29));
   fill_pathname_join(b, dir, "Game.srm", sizeof(b));
   for (k = 0; k < SAVE_BACKUPS_KEEP + 2; k++)
   {
      set_time(23, 0, (int)k);
      snprintf(text, sizeof(text), "a%u", k);
      CHECK(save_backups_copy_image(a, SAVE_BACKUP_BEFORE_STATE_LOAD, text,
            strlen(text), true, NULL) == SAVE_BACKUP_MADE);
   }
   for (k = 0; k < SAVE_BACKUPS_KEEP + 2; k++)
   {
      set_time(23, 1, (int)k);
      snprintf(text, sizeof(text), "b%u", k);
      CHECK(save_backups_copy_image(b, SAVE_BACKUP_BEFORE_STATE_LOAD, text,
            strlen(text), true, NULL) == SAVE_BACKUP_MADE);
   }
   recovery_folder(s, sizeof(s), a);
   recovery_folder(t, sizeof(t), b);
   CHECK(strcmp(s, t));
   CHECK(count_files(s) == SAVE_BACKUPS_KEEP);
   CHECK(count_tagged(s, 'a') == SAVE_BACKUPS_KEEP);
   CHECK(count_files(t) == SAVE_BACKUPS_KEEP);
   CHECK(count_tagged(t, 'b') == SAVE_BACKUPS_KEEP);
}

/* Keep Newest 1 in a save's own recovery folder, no name fitting
 * beside it */
static void retention_call_site_own_folder(void)
{
   static char dir[512], a[PATH_MAX_LENGTH], s[PATH_MAX_LENGTH];
   roots();
   CHECK(deep_dir(dir, sizeof(dir), "noroomC", SAVE_BACKUPS_PATH_MAX - 29));
   fill_pathname_join(a, dir, "Game.srm", sizeof(a));
   set_time(23, 2, 0);
   CHECK(save_backups_copy_image(a, SAVE_BACKUP_BEFORE_STATE_LOAD, "a0", 2,
         true, NULL) == SAVE_BACKUP_MADE);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   set_time(23, 2, 1);
   CHECK(save_backups_copy_image(a, SAVE_BACKUP_BEFORE_STATE_LOAD, "a1", 2,
         true, NULL) == SAVE_BACKUP_MADE);
   recovery_folder(s, sizeof(s), a);
   CHECK(count_files(s) == 1);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
}

/* Copies cut in a deep folder, the folder moved somewhere roomier: a
 * file named exactly their cut game prunes none of them. */
static void backup_moved(void)
{
   size_t _len = 0;
   struct save_backup_name p;
   char game[64];
   static char dir[512];
   struct dir_listing *l;
   CHECK(deep_dir(dir, sizeof(dir), "moved",
         SAVE_BACKUPS_PATH_MAX - 4 - 72 - 24));
   memset(game, 'g', 40);
   strcpy(game + 40, ".srm");
   make_copies(dir, game, "Snes9x", 'a', 12, 0);
   l = dir_paths_new(dir, NULL, false, true, false, false);
   if (     l && l->size
         && save_backups_parse(path_basename(l->entries[0].name), &p)
         && p.game_len < 40)
   {
      _len = p.game_len;
      memcpy(game, path_basename(l->entries[0].name), _len);
   }
   CHECK(_len);
   strcpy(game + _len, ".srm");
   if (l)
      dir_listing_free(l);
   CHECK(!rename(dir, ROOT "/moved2"));
   make_copies(ROOT "/moved2", game, "Snes9x", 'c', 12, 1);
   CHECK(count_tagged(ROOT "/moved2", 'a') == 12);
   CHECK(count_tagged(ROOT "/moved2", 'c') == 12);
}

/* A VFS URL has no path limit; on Windows "/dir" is on a drive. */
static void backup_dir_units(void)
{
   CHECK(save_backups_dir_units("smb://host/share/saves") < 0);
   CHECK(save_backups_dir_units("C://sbt") == 8);
#ifdef _WIN32
   {
      static char s[PATH_MAX_LENGTH];
      strlcpy(s, "/sbt", sizeof(s));
      CHECK(path_resolve_realpath(s, sizeof(s), false));
      CHECK(save_backups_dir_units("/sbt") == units(s) + 1);
   }
#endif
}
#endif

/* A copy or recovery file written in place (smb://, nfs://) that
 * fails is not left behind cut short; the recovery file goes where
 * the next folder takes it. */
static void in_place_write_fails(void)
{
   char s[PATH_MAX_LENGTH];
   const char *path = ROOT "/isaves/Game.srm";
   save_backups_set_roots(ROOT "/isaves", NULL, NULL, NULL,
         ROOT "/iconfig", NULL, "Snes9x");
   set_time(14, 0, 0);
   in_place_dir = ROOT "/isaves";
   write_fails  = true;
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "abcd", 4, true,
         NULL) == SAVE_BACKUP_FAILED);
   CHECK(count_files(ROOT "/isaves/backups") == 0);
   in_place_dir = ROOT "/isaves/backups";
   CHECK(save_backups_recover(s, sizeof(s), path, "r1r1", 4, true));
   write_fails  = false;
   in_place_dir = NULL;
   CHECK(count_files(ROOT "/isaves/backups") == 0);
   CHECK(same_path(s, ROOT "/iconfig/recovery/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - unsaved.srm"));
   CHECK(holds(s, "r1r1"));
   /* Written whole, it stays */
   in_place_dir = ROOT "/isaves";
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "abcd", 4, true,
         NULL) == SAVE_BACKUP_MADE);
   in_place_dir = NULL;
   CHECK(count_files(ROOT "/isaves/backups") == 1);
}

/* A save whose backups folder's name doesn't fit has its copy where
 * one no name fits for goes */
static void backup_dir_too_long(void)
{
   static char path[PATH_MAX_LENGTH], d[PATH_MAX_LENGTH], t[256];
   size_t n = PATH_MAX_LENGTH - 7;
   roots();
   memset(path, 'd', n);
   memcpy(path + n, "/G.srm", 7);
   snprintf(t, sizeof(t), ROOT "/config/recovery/%08lx", (unsigned long)
         encoding_crc32(0, (const uint8_t*)path, strlen(path)));
   CHECK(!save_backups_dir(d, sizeof(d), path));
   CHECK(save_backups_copy_image(path, SAVE_BACKUP_CUT, "f", 1, false,
         NULL) == SAVE_BACKUP_MADE);
   CHECK(count_files(t) == 1);
}

static void recovery_chain(void)
{
   char s[PATH_MAX_LENGTH];
   save_backups_set_roots(ROOT "/rsaves", NULL, NULL, NULL,
         ROOT "/rconfig", ROOT "/rapp", "Snes9x");
   set_time(14, 0, 0);
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves/Game.srm", "r1", 2, true));
   CHECK(same_path(s, ROOT "/rsaves/backups/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - unsaved.srm"));
   /* the same image: that file, nothing written */
   plain_writes = synced_writes = 0;
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves/Game.srm", "r1", 2, true));
   CHECK(same_path(s, ROOT "/rsaves/backups/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - unsaved.srm"));
   CHECK(!plain_writes && !synced_writes);
   CHECK(count_files(ROOT "/rsaves/backups") == 1);
   /* another */
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves/Game.srm", "r5", 2, true));
   CHECK(same_path(s, ROOT "/rsaves/backups/Game - 2026-11-03 14-00-00 - 0002-kqmz - Snes9x - unsaved.srm"));
   CHECK(holds(ROOT "/rsaves/backups/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - unsaved.srm", "r1"));
   CHECK(count_files(ROOT "/rsaves/backups") == 2);
   /* only the newest counts */
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves/Game.srm", "r1", 2, true));
   CHECK(same_path(s, ROOT "/rsaves/backups/Game - 2026-11-03 14-00-00 - 0003-kqmz - Snes9x - unsaved.srm"));
   CHECK(count_files(ROOT "/rsaves/backups") == 3);
   /* of the recovery files: a newer copy is not one */
   CHECK(save_backups_copy_image(ROOT "/rsaves/Game.srm", SAVE_BACKUP_CUT,
         "c9", 2, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves/Game.srm", "r1", 2, true));
   CHECK(same_path(s, ROOT "/rsaves/backups/Game - 2026-11-03 14-00-00 - 0003-kqmz - Snes9x - unsaved.srm"));
   CHECK(count_files(ROOT "/rsaves/backups") == 4);
   /* nor does a newer copy with the bytes make one needless */
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves/Game.srm", "c9", 2, true));
   CHECK(holds(s, "c9"));
   CHECK(count_files(ROOT "/rsaves/backups") == 5);
   CHECK(place_names(ROOT "/rsaves/Game.srm", s, false));

   /* the save folder can't be written: a file where its folder goes */
   put(ROOT "/rsaves2/backups", "file");
   save_backups_set_roots(ROOT "/rsaves2", NULL, NULL, NULL,
         ROOT "/rconfig", ROOT "/rapp", "Snes9x");
   CHECK(save_backups_copy_image(ROOT "/rsaves2/Game.srm",
         SAVE_BACKUP_CUT, "c", 1, true, NULL) == SAVE_BACKUP_FAILED);
   CHECK(count_files(ROOT "/rsaves2") == 1);
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves2/Game.srm", "r2", 2, true));
   CHECK(same_path(s, ROOT "/rconfig/recovery/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - unsaved.srm"));
   CHECK(holds(s, "r2"));
   CHECK(place_names(ROOT "/rsaves2/Game.srm", s, false));
   /* the same rule in the fallback */
   plain_writes = synced_writes = 0;
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves2/Game.srm", "r2", 2, true));
   CHECK(same_path(s, ROOT "/rconfig/recovery/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - unsaved.srm"));
   CHECK(!plain_writes && !synced_writes);
   CHECK(count_files(ROOT "/rconfig/recovery") == 1);

   /* nor the config folder */
   put(ROOT "/rconfig2/recovery", "file");
   save_backups_set_roots(ROOT "/rsaves2", NULL, NULL, NULL,
         ROOT "/rconfig2", ROOT "/rapp", "Snes9x");
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves2/Game.srm", "r3", 2, true));
   CHECK(same_path(s, ROOT "/rapp/recovery/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - unsaved.srm"));
   CHECK(holds(s, "r3"));
   CHECK(place_names(ROOT "/rsaves2/Game.srm", s, false));
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves2/Game.srm", "r3", 2, true));
   CHECK(same_path(s, ROOT "/rapp/recovery/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - unsaved.srm"));
   CHECK(count_files(ROOT "/rapp/recovery") == 1);

   /* and no app data folder (consoles) */
   save_backups_set_roots(ROOT "/rsaves2", NULL, NULL, NULL,
         ROOT "/rconfig2", NULL, "Snes9x");
   CHECK(!save_backups_recover(s, sizeof(s), ROOT "/rsaves2/Game.srm", "r4", 2, true));
   CHECK(!*s);
   CHECK(count_files(ROOT "/rsaves2") == 1);
   CHECK(count_files(ROOT "/rconfig2") == 1);
   CHECK(count_files(ROOT "/rapp/recovery") == 1);

   /* the save folder works again: the newest is still the fallback's */
   put(ROOT "/rsaves3/backups", "file");
   save_backups_set_roots(ROOT "/rsaves3", NULL, NULL, NULL,
         ROOT "/rconfig3", NULL, "Snes9x");
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves3/Game.srm", "r6", 2, true));
   CHECK(same_path(s, ROOT "/rconfig3/recovery/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - unsaved.srm"));
   CHECK(filestream_delete(ROOT "/rsaves3/backups") == 0);
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/rsaves3/Game.srm", "r6", 2, true));
   CHECK(same_path(s, ROOT "/rconfig3/recovery/Game - 2026-11-03 14-00-00 - 0001-kqmz - Snes9x - unsaved.srm"));
   CHECK(!path_is_valid(ROOT "/rsaves3/backups"));
}

/* Times in whole seconds tie: the numbers in the names decide. */
static void recovery_newest_tie(void)
{
   static char made[8][PATH_MAX_LENGTH];
   char s[PATH_MAX_LENGTH];
   char name[PATH_MAX_LENGTH];
   char image[2];
   int64_t t = 0;
   unsigned i;
   save_backups_set_roots(ROOT "/tie", NULL, NULL, NULL, NULL, NULL, "Snes9x");
   set_time(14, 30, 0);
   image[1] = '\0';
   for (i = 0; i < 8; i++)
   {
      image[0] = (char)('a' + i);
      CHECK(save_backups_recover(s, sizeof(s), ROOT "/tie/Game.srm",
            image, 1, false));
      if (!i)
         CHECK(path_get_mtime(s, &t));
      CHECK(path_set_mtime(s, t));
   }
   for (i = 8; i-- > 1;)
   {
      CHECK(save_backups_find_mine(s, sizeof(s), ROOT "/tie/Game.srm",
            INT64_MIN, NULL, NULL));
      snprintf(name, sizeof(name),
            ROOT "/tie/backups/Game - 2026-11-03 14-30-00 - %04u-kqmz - Snes9x - unsaved.srm",
            i + 1);
      CHECK(same_path(s, name));
      CHECK(filestream_delete(s) == 0);
   }
   /* the times decide first, however the folder lists its files */
   save_backups_set_roots(ROOT "/tie2", NULL, NULL, NULL, NULL, NULL, "Snes9x");
   for (i = 0; i < 8; i++)
   {
      image[0] = (char)('a' + i);
      CHECK(save_backups_recover(made[i], sizeof(made[i]),
            ROOT "/tie2/Game.srm", image, 1, false));
   }
   for (i = 0; i < 8; i++)
   {
      CHECK(path_set_mtime(made[i], t + 100 + i));
      CHECK(save_backups_find_mine(s, sizeof(s), ROOT "/tie2/Game.srm",
            INT64_MIN, NULL, NULL));
      CHECK(same_path(s, made[i]));
   }
   /* not newer than @mtime on a tie */
   CHECK(!save_backups_find_mine(s, sizeof(s), ROOT "/tie2/Game.srm",
         t + 107, NULL, NULL));
}

/* Each writer's sync flag reaches the write it asks for. */
static void backup_sync(void)
{
   char s[PATH_MAX_LENGTH];
   save_backups_set_roots(ROOT "/sync", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   set_time(15, 0, 0);
   plain_writes = synced_writes = 0;
   CHECK(save_backups_copy_image(ROOT "/sync/Game.srm", SAVE_BACKUP_CUT,
         "1", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(synced_writes == 1 && plain_writes == 0);
   CHECK(save_backups_copy_image(ROOT "/sync/Game.srm", SAVE_BACKUP_CUT,
         "2", 1, false, NULL) == SAVE_BACKUP_MADE);
   CHECK(synced_writes == 1 && plain_writes == 1);
   put(ROOT "/sync/File.srm", "f1");
   CHECK(save_backups_copy_file_at(ROOT "/sync/File.srm", SAVE_BACKUP_CUT,
         true, NULL, NULL) == SAVE_BACKUP_MADE);
   CHECK(synced_writes == 2 && plain_writes == 1);
   put(ROOT "/sync/File.srm", "f2");
   CHECK(save_backups_copy_file_at(ROOT "/sync/File.srm", SAVE_BACKUP_CUT,
         false, NULL, NULL) == SAVE_BACKUP_MADE);
   CHECK(synced_writes == 2 && plain_writes == 2);
   CHECK(save_backups_copy_to(ROOT "/sync/backups/cloud-sync",
         ROOT "/sync/Game.srm", SAVE_BACKUPS_CORE_CLOUD_SYNC,
         SAVE_BACKUP_REPLACED, "3", 1, true) == SAVE_BACKUP_MADE);
   CHECK(synced_writes == 3 && plain_writes == 2);
   CHECK(save_backups_copy_to(ROOT "/sync/backups/cloud-sync",
         ROOT "/sync/Game.srm", SAVE_BACKUPS_CORE_CLOUD_SYNC,
         SAVE_BACKUP_DELETED, "4", 1, false) == SAVE_BACKUP_MADE);
   CHECK(synced_writes == 3 && plain_writes == 3);
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/sync/Game.srm",
         "r", 1, true));
   CHECK(synced_writes == 4 && plain_writes == 3);
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/sync/Game.srm",
         "s", 1, false));
   CHECK(synced_writes == 4 && plain_writes == 4);
   /* nothing written for a copy the newest one already holds */
   CHECK(save_backups_copy_image(ROOT "/sync/Game.srm", SAVE_BACKUP_CUT,
         "s", 1, true, NULL) == SAVE_BACKUP_MADE);
   CHECK(synced_writes == 4 && plain_writes == 4);
}

/* A held image may have been written without a sync: a caller that
 * asks for one gets it, its folder too, and a new file when it fails. */
static void recovery_held_sync(void)
{
   char s[PATH_MAX_LENGTH];
   char first[PATH_MAX_LENGTH];
   save_backups_set_roots(ROOT "/held", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   set_time(16, 0, 0);
   plain_writes = synced_writes = file_syncs = dir_syncs = 0;
   CHECK(save_backups_recover(first, sizeof(first), ROOT "/held/Game.srm",
         "h", 1, false));
   CHECK(plain_writes == 1 && !synced_writes && !file_syncs && !dir_syncs);
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/held/Game.srm",
         "h", 1, false));
   CHECK(same_path(s, first));
   CHECK(plain_writes == 1 && !synced_writes && !file_syncs && !dir_syncs);
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/held/Game.srm",
         "h", 1, true));
   CHECK(same_path(s, first));
   CHECK(plain_writes == 1 && !synced_writes && file_syncs == 1);
   CHECK(dir_syncs == 1);
   CHECK(holds(first, "h"));
   sync_fails = true;
   CHECK(save_backups_recover(s, sizeof(s), ROOT "/held/Game.srm",
         "h", 1, true));
   sync_fails = false;
   CHECK(!same_path(s, first));
   CHECK(synced_writes == 1 && file_syncs == 2 && dir_syncs == 1);
   CHECK(count_files(ROOT "/held/backups") == 2);
}

static char second_copy[PATH_MAX_LENGTH];
static const char *second_path;

static void copy_meanwhile(void)
{
   CHECK(save_backups_recover(second_copy, sizeof(second_copy), second_path,
         "second", 6, false));
}

/* A writer naming a copy while another writes one, or looks at the
 * name: each keeps its own name, whatever its case, and a name is free
 * again once written. */
static void names_taken_once(void)
{
   char first[PATH_MAX_LENGTH];
   char third[PATH_MAX_LENGTH];
   save_backups_set_roots(ROOT "/nest", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   set_time(17, 0, 0);
   second_path = ROOT "/nest/Game.srm";
   in_write    = copy_meanwhile;
   CHECK(save_backups_recover(first, sizeof(first), ROOT "/nest/Game.srm",
         "first", 5, false));
   CHECK(!same_path(first, second_copy));
   CHECK(holds(first, "first"));
   CHECK(holds(second_copy, "second"));
   CHECK(count_files(ROOT "/nest/backups") == 2);
   CHECK(save_backups_recover(third, sizeof(third), ROOT "/nest/Game.srm",
         "third", 5, false));
   CHECK(holds(third, "third"));
   CHECK(count_files(ROOT "/nest/backups") == 3);

   second_path = ROOT "/look/Game.srm";
   in_look     = copy_meanwhile;
   CHECK(save_backups_recover(first, sizeof(first), ROOT "/look/Game.srm",
         "first", 5, false));
   CHECK(!in_look);
   CHECK(holds(first, "first"));
   CHECK(holds(second_copy, "second"));
   CHECK(count_files(ROOT "/look/backups") == 2);

   second_path = ROOT "/case/GAME.srm";
   in_write    = copy_meanwhile;
   CHECK(save_backups_recover(first, sizeof(first), ROOT "/case/Game.srm",
         "first", 5, false));
   CHECK(strstr(first, " - 0001-") && !strstr(second_copy, " - 0001-"));
}

static void copy_owed_meanwhile(void)
{
   CHECK(save_backups_copy_to(ROOT "/owed/backups",
         ROOT "/owed/Game.state.auto", NULL, SAVE_BACKUP_NOT_LOADED,
         "second", 6, false) == SAVE_BACKUP_MADE);
}

/* A copy a failed rename owes holds its name until its temporary is
 * there: a writer meanwhile takes another */
static void owed_copy_name_held(void)
{
   save_backups_set_roots(ROOT "/owed", NULL, NULL, NULL, NULL, NULL,
         "Snes9x");
   set_time(17, 30, 0);
   put(ROOT "/owed/Game.state.auto", "first");
   rename_fails = true;
   in_open      = copy_owed_meanwhile;
   CHECK(save_backups_move_to(ROOT "/owed/backups",
         ROOT "/owed/Game.state.auto", NULL, SAVE_BACKUP_NOT_LOADED, NULL)
         == SAVE_BACKUP_MADE);
   rename_fails = false;
   CHECK(!in_open);
   CHECK(!path_is_valid(ROOT "/owed/Game.state.auto"));
   CHECK(count_state_reason(ROOT "/owed/backups", "not-loaded") == 2);
}

/* No copy without its time in its name. */
static void backup_no_time(void)
{
   char s[PATH_MAX_LENGTH];
   save_backups_set_roots(ROOT "/notime", NULL, NULL, NULL,
         ROOT "/notime_config", NULL, "Snes9x");
   set_time(19, 0, 0);
   strftime_fails = true;
   CHECK(save_backups_copy_image(ROOT "/notime/Game.srm", SAVE_BACKUP_CUT,
         "1", 1, true, NULL) == SAVE_BACKUP_FAILED);
   CHECK(!save_backups_recover(s, sizeof(s), ROOT "/notime/Game.srm",
         "r", 1, true));
   CHECK(!*s);
   strftime_fails = false;
   CHECK(!path_is_valid(ROOT "/notime"));
   CHECK(!path_is_valid(ROOT "/notime_config"));
}

static unsigned count_of(const char *path, const char *text)
{
   void *buf    = NULL;
   int64_t len  = 0;
   unsigned n   = 0;
   const char *p;
   if (!filestream_read_file(path, &buf, &len))
      return 0;
   for (p = (const char*)buf; (p = strstr(p, text)); p++)
      n++;
   free(buf);
   return n;
}

/* save_folders.json: one entry per set of roots, its last_seen moved
 * once a day, a note for each fallback (once a day), this device's tag,
 * and no write when nothing changed. */
static void folders_list(void)
{
   const char *list = ROOT "/config/" SAVE_BACKUPS_FOLDERS_FILE;
   CHECK(path_mkdir(ROOT "/config"));
   roots();
   set_time(10, 0, 0);
   plain_writes = synced_writes = 0;
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   CHECK(plain_writes == 1);
   CHECK(count_of(list, "\"saves\": ") == 1);
   CHECK(count_of(list, "{\"device\": \"kqmz\", \"first_seen\": ") == 1);
   CHECK(count_of(list, "\"first_seen\": \"2026-11-03T10:00:00\"") == 2);

   set_time(11, 0, 0);
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   CHECK(plain_writes == 1);

   test_tm.tm_mday = 4;
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   CHECK(plain_writes == 2);
   CHECK(count_of(list, "\"saves\": ") == 1);
   CHECK(count_of(list, "\"first_seen\": \"2026-11-03T10:00:00\"") == 2);
   CHECK(count_of(list, "\"last_seen\": \"2026-11-04T11:00:00\"") == 1);

   save_backups_set_roots(ROOT "/default", ROOT "/states", ROOT "/roms",
         ROOT "/system", ROOT "/config", ROOT "/appdata", "Snes9x");
   CHECK(save_backups_note_folders("/card/saves", ROOT "/default", false,
         true));
   CHECK(save_backups_note_folders("/card/saves", ROOT "/default", false,
         true));
   CHECK(plain_writes == 2);
   CHECK(synced_writes == 1);
   CHECK(count_of(list, "\"saves\": ") == 2);
   CHECK(count_of(list, "\"configured\": \"/card/saves\"") == 1);
   CHECK(count_of(list, "\"used\": ") == 1);
   CHECK(count_of(list, "\"root\": \"saves\"") == 1);
   CHECK(count_of(list, "\"root\"") == 1);
   roots();
}

/* The older roots: each entry's but the current one's, once, none
 * empty; the current root listed earlier too is not one */
static void folders_old_roots(void)
{
   struct string_list *l;
   const char *list = ROOT "/config/" SAVE_BACKUPS_FOLDERS_FILE;
   roots();
   set_time(10, 0, 0);
   put(list, "[\n"
         "  {\"saves\": \"" ROOT "/saves\", \"states\": \"" ROOT "/states\"},\n"
         "  {\"saves\": \"/b\", \"states\": \"/bs\"},\n"
         "  {\"saves\": \"\", \"states\": \"\"},\n"
         "  {\"saves\": \"/b\", \"states\": \"/bs\"},\n"
         "  {\"saves\": \"" ROOT "/saves\", \"states\": \"" ROOT "/states\"}"
         "\n]\n");
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   l = save_backups_old_roots(false);
   CHECK(l && l->size == 1 && string_is_equal(l->elems[0].data, "/b"));
   string_list_free(l);
   l = save_backups_old_roots(true);
   CHECK(l && l->size == 1 && string_is_equal(l->elems[0].data, "/bs"));
   string_list_free(l);
   filestream_delete(list);
}

/* Roots alternating between two sets keep an entry each, the one in
 * use last */
static void folders_alternate(void)
{
   unsigned k;
   struct string_list *l;
   const char *list = ROOT "/config/" SAVE_BACKUPS_FOLDERS_FILE;
   filestream_delete(list);
   set_time(10, 0, 0);
   for (k = 0; k < 5; k++)
   {
      save_backups_set_roots((k & 1) ? ROOT "/other" : ROOT "/saves",
            ROOT "/states", ROOT "/roms", ROOT "/system", ROOT "/config",
            ROOT "/appdata", "Snes9x");
      CHECK(save_backups_note_folders(NULL, NULL, false, false));
   }
   CHECK(count_of(list, "\"saves\": ") == 2);
   l = save_backups_old_roots(false);
   CHECK(l && l->size == 1 && string_is_equal(l->elems[0].data,
         ROOT "/other"));
   if (l)
      string_list_free(l);
   filestream_delete(list);
   roots();
}

/* A save_folders.json that does not read whole is moved aside, never
 * written over: its entries stay, a second one beside the first. */
static void save_folders_corrupt_kept(void)
{
   const char *list = ROOT "/config/" SAVE_BACKUPS_FOLDERS_FILE;
   const char *bad  = "[\n  {\"saves\": \"/old/saves\", "
         "\"states\": \"/old/states\"},\n  {\"saves\": ";
   char aside[PATH_MAX_LENGTH], aside2[PATH_MAX_LENGTH];
   fill_pathname_aside(aside, list, 1, sizeof(aside));
   fill_pathname_aside(aside2, list, 2, sizeof(aside2));
   roots();
   set_time(10, 0, 0);
   put(list, bad);
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   CHECK(holds(aside, bad));
   CHECK(count_of(list, "\"saves\": \"/old/saves\"") == 1);
   CHECK(count_of(list, "\"saves\": ") == 2);
   put(list, bad);
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   CHECK(holds(aside, bad) && holds(aside2, bad));
   CHECK(count_of(list, "\"saves\": ") == 2);
   filestream_delete(aside);
   filestream_delete(aside2);

   /* not moved aside, nothing written; not written, put back */
   put(list, bad);
   rename_fails = true;
   CHECK(!save_backups_note_folders(NULL, NULL, false, false));
   rename_fails = false;
   CHECK(holds(list, bad) && !path_is_valid(aside));
   write_fails = true;
   CHECK(!save_backups_note_folders(NULL, NULL, false, false));
   write_fails = false;
   CHECK(holds(list, bad) && !path_is_valid(aside));
   /* there but not read: kept aside as well */
   read_fails = true;
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   read_fails = false;
   CHECK(holds(aside, bad) && count_of(list, "\"saves\": ") == 1);
   filestream_delete(aside);
}

/* The newest copy's device in @dir */
static void copy_device(char *t, const char *dir)
{
   size_t i;
   unsigned best = 0;
   struct save_backup_name p;
   struct dir_listing *l = dir_paths_new(dir, NULL, false, true, false,
         false);
   t[0] = '\0';
   for (i = 0; l && i < l->size; i++)
      if (     save_backups_parse(path_basename(l->entries[i].name), &p)
            && p.seq > best)
      {
         best = p.seq;
         strlcpy(t, p.device, 5);
      }
   if (l)
      dir_listing_free(l);
}

/* This device's tag: made at the first copy, kept in save_folders.json
 * and read back from it; its rewrites keep it; one there but not read
 * is set aside and another tag kept; one not written is tried again,
 * the copies' tag the same meanwhile. */
static void device_tag(void)
{
   char t[5], u[5], pat[32], aside[PATH_MAX_LENGTH];
   const char *list = ROOT "/dev1/" SAVE_BACKUPS_FOLDERS_FILE;
   const char *bad  = "[\n  {\"device\": ";
   fill_pathname_aside(aside, list, 1, sizeof(aside));
   use_device(NULL);
   save_backups_set_roots(ROOT "/devsaves", NULL, NULL, NULL, ROOT "/dev1",
         NULL, "Snes9x");
   CHECK(!retro_atomic_load_acquire_int(&save_backups_device));
   set_time(15, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/devsaves/Game.srm", SAVE_BACKUP_CUT,
         "1", 1, true, NULL) == SAVE_BACKUP_MADE);
   copy_device(t, ROOT "/devsaves/backups");
   CHECK(strlen(t) == 4 && save_backups_is_tag(t));
   CHECK(path_mkdir(ROOT "/dev1"));
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   snprintf(pat, sizeof(pat), "\"device\": \"%s\"", t);
   CHECK(count_of(list, pat) == 1 && save_backups_device_kept);

   use_device(NULL);
   save_backups_set_roots(ROOT "/devsaves2", NULL, NULL, NULL, ROOT "/dev1",
         NULL, "Snes9x");
   save_backups_device_get(u);
   CHECK(!strcmp(u, t) && save_backups_device_kept);
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   CHECK(count_of(list, pat) == 1 && count_of(list, "\"saves\": ") == 2);

   put(list, bad);
   use_device(NULL);
   save_backups_set_roots(ROOT "/devsaves", NULL, NULL, NULL, ROOT "/dev1",
         NULL, "Snes9x");
   CHECK(!retro_atomic_load_acquire_int(&save_backups_device));
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   CHECK(holds(aside, bad));
   save_backups_device_get(u);
   snprintf(pat, sizeof(pat), "\"device\": \"%s\"", u);
   CHECK(count_of(list, pat) == 1 && save_backups_device_kept);
   filestream_delete(aside);

   filestream_delete(list);
   use_device(NULL);
   save_backups_set_roots(ROOT "/devsaves", NULL, NULL, NULL, ROOT "/dev1",
         NULL, "Snes9x");
   set_time(15, 0, 1);
   CHECK(save_backups_copy_image(ROOT "/devsaves/Game.srm", SAVE_BACKUP_CUT,
         "2", 1, true, NULL) == SAVE_BACKUP_MADE);
   copy_device(t, ROOT "/devsaves/backups");
   write_fails = true;
   CHECK(!save_backups_note_folders(NULL, NULL, false, false));
   write_fails = false;
   CHECK(!path_is_valid(list) && !save_backups_device_kept);
   save_backups_device_get(u);
   CHECK(!strcmp(u, t));
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   snprintf(pat, sizeof(pat), "\"device\": \"%s\"", t);
   CHECK(count_of(list, pat) == 1 && save_backups_device_kept);
   use_device("kqmz");
}

/* save_folders.json's tag, written by another instance, replaces the
 * one made in memory, whether set_roots() or note_folders() reads it:
 * copies carry the file's tag from then on, and the file keeps one. */
static void device_tag_adopted(void)
{
   char t[5];
   void *buf        = NULL;
   int64_t len      = 0;
   const char *list = ROOT "/dev2/" SAVE_BACKUPS_FOLDERS_FILE;
   const char *late = ROOT "/dev3/" SAVE_BACKUPS_FOLDERS_FILE;
   const char *pat  = "\"device\": \"wxyz\"";
   use_device("wxyz");
   save_backups_set_roots(ROOT "/adsaves", NULL, NULL, NULL, ROOT "/dev2",
         NULL, "Snes9x");
   CHECK(path_mkdir(ROOT "/dev2"));
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   CHECK(count_of(list, pat) == 1);

   use_device("abcd");
   save_backups_set_roots(ROOT "/adsaves", NULL, NULL, NULL, ROOT "/dev2",
         NULL, "Snes9x");
   set_time(16, 0, 0);
   CHECK(save_backups_copy_image(ROOT "/adsaves/Game.srm", SAVE_BACKUP_CUT,
         "1", 1, true, NULL) == SAVE_BACKUP_MADE);
   copy_device(t, ROOT "/adsaves/backups");
   CHECK(!strcmp(t, "wxyz"));

   /* Written after set_roots() found none */
   use_device("abcd");
   save_backups_set_roots(ROOT "/adsaves", NULL, NULL, NULL, ROOT "/dev3",
         NULL, "Snes9x");
   CHECK(filestream_read_file(list, &buf, &len));
   put(late, (const char*)buf);
   free(buf);
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   set_time(16, 0, 1);
   CHECK(save_backups_copy_image(ROOT "/adsaves/Game.srm", SAVE_BACKUP_CUT,
         "2", 1, true, NULL) == SAVE_BACKUP_MADE);
   copy_device(t, ROOT "/adsaves/backups");
   CHECK(!strcmp(t, "wxyz"));
   CHECK(count_of(late, pat) == 1 && count_of(late, "\"device\"") == 1);
   use_device("kqmz");
}

static bool file_has(const char *path, const char *text)
{
   return count_of(path, text) > 0;
}

static void copy_complete(void)
{
   const char *src = ROOT "/copy-input.srm";
   const char *dst = ROOT "/copy-backup.srm";
   CHECK(filestream_write_file(src, "new", 3));
   CHECK(filestream_write_file(dst, "previous", 8));
   short_copy_reads = true;
   copy_read_fault = 1;
   CHECK(!save_backups_copy_synced(src, dst));
   CHECK(file_has(src, "new") && file_has(dst, "previous"));
   copy_read_fault = 2;
   size_unknown = true;
   CHECK(!save_backups_copy_synced(src, dst));
   CHECK(file_has(src, "new") && file_has(dst, "previous"));
   copy_read_fault = 0;
   CHECK(save_backups_copy_synced(src, dst) && file_has(dst, "new"));
   size_unknown = false;
   short_copy_reads = false;
   CHECK(filestream_write_file(src, "", 0));
   CHECK(save_backups_copy_synced(src, dst) && path_get_size(dst) == 0);
   filestream_delete(src);
   filestream_delete(dst);
}

/* A fallback note keeps its root kind, one without "root" the save
 * root's; the notes a load read are listed, each once, until the next
 * load; the same note is kept once a day per root kind */
static void note_root_kind(void)
{
   size_t n;
   int64_t len;
   char *p     = NULL;
   char *text  = NULL;
   void *buf   = NULL;
   const struct save_folders_note *notes;
   const char *folders = ROOT "/notes/" SAVE_BACKUPS_FOLDERS_FILE;
   const char *old     = ",\n  {\"configured\": \"/card/saves\", "
         "\"used\": \"" ROOT "/other\", \"time\": \"2026-11-02T10:00:00\"}";
   save_backups_set_roots(ROOT "/saves", ROOT "/states", ROOT "/roms",
         ROOT "/system", ROOT "/notes", ROOT "/appdata", "Snes9x");
   CHECK(path_mkdir(ROOT "/notes"));
   set_time(10, 0, 0);
   CHECK(save_backups_note_folders("/card/states", ROOT "/default", true,
         true));
   CHECK(file_has(folders, "\"root\": \"states\""));
   CHECK(count_of(folders, "\"root\"") == 1);
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   n     = 0;
   notes = save_backups_fallback_notes(&n);
   CHECK(n == 1 && notes[0].states
         && !strcmp(notes[0].used, ROOT "/default")
         && !strcmp(notes[0].configured, "/card/states"));

   /* a note written without "root", twice */
   CHECK(filestream_read_file(folders, &buf, &len));
   CHECK(buf && (p = strstr((char*)buf, "\n]")));
   if (buf && p && (text = (char*)malloc((size_t)len + 2 * strlen(old) + 4)))
   {
      *p = '\0';
      sprintf(text, "%s%s%s\n]\n", (char*)buf, old, old);
      put(folders, text);
   }
   free(text);
   free(buf);
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   n     = 0;
   notes = save_backups_fallback_notes(&n);
   CHECK(n == 2 && notes[0].states && !notes[1].states);
   CHECK(n == 2 && !strcmp(notes[1].used, ROOT "/other")
         && !strcmp(notes[1].configured, "/card/saves"));

   plain_writes = 0;
   CHECK(save_backups_note_folders("/card/states", ROOT "/default", false,
         false));
   CHECK(count_of(folders, "\"root\": \"saves\"") == 1);
   CHECK(count_of(folders, ROOT "/other\"") == 2);
   CHECK(save_backups_note_folders("/card/states", ROOT "/default", true,
         false));
   CHECK(save_backups_note_folders("/card/states", ROOT "/default", true,
         false));
   CHECK(plain_writes == 2);
   CHECK(count_of(folders, "\"root\": \"states\"") == 2);
   n     = 0;
   notes = save_backups_fallback_notes(&n);
   CHECK(n == 3 && !notes[2].states);
   filestream_delete(folders);
   roots();
}

/* The notes whose stand-in is gone are dropped at the next load, which
 * rewrites the file for it once; the others stay */
static void note_dropped_when_gone(void)
{
   size_t n;
   const struct save_folders_note *notes;
   const char *folders = ROOT "/notes/" SAVE_BACKUPS_FOLDERS_FILE;
   save_backups_set_roots(ROOT "/saves", ROOT "/states", ROOT "/roms",
         ROOT "/system", ROOT "/notes", ROOT "/appdata", "Snes9x");
   set_time(10, 0, 0);
   put(folders, "[\n"
         "  {\"device\": \"kqmz\"},\n"
         "  {\"saves\": \"" ROOT "/saves\", \"states\": \"" ROOT "/states\", "
         "\"last_seen\": \"2026-11-03T09:00:00\"},\n"
         "  {\"configured\": \"/card/saves\", \"used\": \"" ROOT "/default\", "
         "\"time\": \"2026-11-02T10:00:00\", \"root\": \"saves\"},\n"
         "  {\"configured\": \"/card/saves\", \"used\": \"" ROOT "/other\", "
         "\"time\": \"2026-11-02T11:00:00\"},\n"
         "  {\"configured\": \"/card/states\", \"used\": \"" ROOT "/default\", "
         "\"time\": \"2026-11-02T12:00:00\", \"root\": \"states\"}\n"
         "]\n");
   plain_writes = 0;
   save_backups_drop_notes(ROOT "/default");
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   CHECK(plain_writes == 1);
   CHECK(!file_has(folders, ROOT "/default\"") && file_has(folders, ROOT "/other"));
   n     = 0;
   notes = save_backups_fallback_notes(&n);
   CHECK(n == 1 && !strcmp(notes[0].used, ROOT "/other"));
   CHECK(save_backups_note_folders(NULL, NULL, false, false));
   CHECK(plain_writes == 1);
   filestream_delete(folders);
   roots();
}

static void record_roots(void)
{
   save_backups_set_roots(ROOT "/s", ROOT "/st", ROOT "/c", ROOT "/sys",
         ROOT "/config", ROOT "/appdata", "Snes9x");
}

/* Whether @save's record file is @want */
static bool rec_is(const char *save, const char *want)
{
   char s[PATH_MAX_LENGTH];
   size_t n = save_backups_record_path(s, sizeof(s), save);
   return n && n == strlen(s) && same_path(s, want);
}

/* The same under @root */
static bool rec_in(const char *root, const char *save, const char *want)
{
   char s[PATH_MAX_LENGTH];
   size_t n = save_backups_record_path_in(s, sizeof(s), root, save);
   return n && n == strlen(s) && same_path(s, want);
}

static bool rec_str_equal(const char *a, const char *b)
{
   return (!a && !b) || (a && b && !strcmp(a, b));
}

static bool rec_equal(const struct save_record *a,
      const struct save_record *b)
{
   size_t i;
   if (     !rec_str_equal(a->save, b->save)
         || !rec_str_equal(a->content_path, b->content_path)
         || !rec_str_equal(a->core_name, b->core_name)
         || !rec_str_equal(a->core_version, b->core_version)
         || !rec_str_equal(a->system, b->system)
         || !rec_str_equal(a->type_id, b->type_id)
         || !rec_str_equal(a->type_format, b->type_format)
         || !rec_str_equal(a->type_cut_format, b->type_cut_format)
         || a->num_declined  != b->num_declined
         || a->content_size  != b->content_size
         || a->type_size     != b->type_size
         || a->type_cut_size != b->type_cut_size
         || a->type_storage  != b->type_storage
         || a->has_crc       != b->has_crc
         || (a->has_crc && a->crc != b->crc)
         || strcmp(a->first_written, b->first_written)
         || strcmp(a->last_written, b->last_written))
      return false;
   for (i = 0; i < a->num_declined; i++)
      if (     !rec_str_equal(a->declined[i].path, b->declined[i].path)
            || a->declined[i].size  != b->declined[i].size
            || a->declined[i].mtime != b->declined[i].mtime)
         return false;
   return true;
}

/* <root>/backups/records/<rel>/<name>.json; the system folder's under
 * the save root's records/system; a file under no root beside itself */
static void record_path_layout(void)
{
   char p[PATH_MAX_LENGTH];
   record_roots();
   CHECK(rec_is(ROOT "/s/Snes9x/Game.srm", ROOT "/s/backups/records/Snes9x/Game.srm.json"));
   CHECK(rec_is(ROOT "/s/Game.rtc",        ROOT "/s/backups/records/Game.rtc.json"));
   CHECK(rec_is(ROOT "/c/Game.srm",        ROOT "/c/backups/records/Game.srm.json"));
   CHECK(rec_is(ROOT "/sys/dc/vmu_a1.bin", ROOT "/s/backups/records/system/dc/vmu_a1.bin.json"));
   CHECK(rec_is(ROOT "/x/Game.srm",        ROOT "/x/backups/records/Game.srm.json"));
   CHECK(rec_is(ROOT "/s/../Game.srm",     ROOT "/s/../backups/records/Game.srm.json"));
   CHECK(rec_in(ROOT "/old", ROOT "/old/Core/Game.srm", ROOT "/old/backups/records/Core/Game.srm.json"));
   CHECK(rec_in(ROOT "/old", ROOT "/old/../Game.srm", ROOT "/old/../backups/records/Game.srm.json"));
   CHECK(save_backups_record_path_in(p, sizeof(p), ROOT "/old", ROOT "/x/Game.srm") == 0);
   roots();
}

static struct save_record_declined rec_declined[2] =
{
   { (char*)ROOT "/other/Game.srm", (int64_t)5000000 * 1000, 1761800000 },
   { (char*)ROOT "/s/Other Core/Game.srm", 8192, 1761900000 }
};

/* A record with every field set */
static void rec_fill(struct save_record *w)
{
   memset(w, 0, sizeof(*w));
   w->save            = (char*)ROOT "/s/Snes9x/Game.srm";
   w->content_path    = (char*)ROOT "/c/Pok\xc3\xa9mon \"1\" \\ x.sfc";
   w->core_name       = (char*)"Snes9x";
   w->core_version    = (char*)"1.62.3";
   w->system          = (char*)"Nintendo - Super Nintendo Entertainment System";
   w->type_id         = (char*)"eeprom";
   w->type_format     = (char*)"eep4k";
   w->type_cut_format = (char*)"eep512";
   w->declined        = rec_declined;
   w->num_declined    = 2;
   w->content_size    = 1048576;
   w->type_size       = 512;
   w->type_cut_size   = 512;
   w->type_storage    = 1;
   w->crc             = 0x1a2b3c4d;
   w->has_crc         = true;
   strlcpy(w->first_written, "2026-11-03T12:00:00", sizeof(w->first_written));
}

/* Every field written and read back; first_written kept, else now */
static void record_round_trip(void)
{
   struct save_record w, r, c;
   const char *rec = ROOT "/s/backups/records/Snes9x/Game.srm.json";
   record_roots();
   rec_fill(&w);
   plain_writes = synced_writes = 0;
   CHECK(save_backups_record_write(rec, &w, "2026-11-03T13:10:00", false));
   CHECK(plain_writes == 1 && synced_writes == 0);
   strlcpy(w.last_written, "2026-11-03T13:10:00", sizeof(w.last_written));
   CHECK(save_backups_record_read(rec, &r) && rec_equal(&r, &w));
   CHECK(r.has_crc && r.crc == 0x1a2b3c4d && r.num_declined == 2 && r.declined[1].mtime == 1761900000);
   CHECK(!strcmp(r.first_written, "2026-11-03T12:00:00") && !strcmp(r.last_written, "2026-11-03T13:10:00"));
   CHECK(file_has(rec, "\"1a2b3c4d\"") && file_has(rec, "\"device\": \"kqmz\"") && !r.other_device);
   CHECK(save_backups_record_copy(&c, &r) && rec_equal(&c, &w) && c.save != r.save);
   save_backups_record_free(&c);
   save_backups_record_free(&r);
   CHECK(!r.save && !r.declined && !r.num_declined);
   /* read by another device */
   use_device("abcd");
   CHECK(save_backups_record_read(rec, &r) && r.other_device && rec_equal(&r, &w));
   save_backups_record_free(&r);
   use_device("kqmz");

   w.first_written[0] = '\0';
   CHECK(save_backups_record_write(rec, &w, "2026-11-03T13:10:00", false));
   CHECK(save_backups_record_read(rec, &r));
   CHECK(!strcmp(r.first_written, "2026-11-03T13:10:00") && !strcmp(r.last_written, "2026-11-03T13:10:00"));
   save_backups_record_free(&r);
   /* no time given: the local time; synced */
   set_time(14, 0, 0);
   CHECK(save_backups_record_write(rec, &w, NULL, true));
   CHECK(plain_writes == 2 && synced_writes == 1);
   CHECK(save_backups_record_read(rec, &r) && !strcmp(r.last_written, "2026-11-03T14:00:00"));
   save_backups_record_free(&r);

   /* no type, nothing declined, no CRC: none written, all read absent */
   memset(&w, 0, sizeof(w));
   w.content_size = w.type_size = w.type_cut_size = -1;
   CHECK(save_backups_record_write(rec, &w, "2026-11-03T13:10:00", false));
   CHECK(!file_has(rec, "\"type\"") && !file_has(rec, "\"declined\"") && !file_has(rec, "\"crc32\""));
   CHECK(save_backups_record_read(rec, &r) && !r.save && !r.has_crc && !r.num_declined);
   CHECK(r.content_size == -1 && r.type_size == -1 && r.type_cut_size == -1);
   save_backups_record_free(&r);
   roots();
}

#if TARGET_OS_IPHONE
/* An update moved the app's folder: a record's paths in it are read as
 * they are now, others as they were */
static void record_app_moved(void)
{
   struct save_record w, r;
   struct save_record_declined d;
   const char *rec = ROOT "/s/backups/records/Game.srm.json";
   record_roots();
   memset(&w, 0, sizeof(w));
   w.content_size = w.type_size = w.type_cut_size = -1;
   w.content_path = (char*)"/app/old/Documents/Game.cue";
   w.declined     = &d;
   w.num_declined = 1;
   d.path         = (char*)"/app/old/Documents/saves/Game.srm";
   d.size         = 8192;
   d.mtime        = 1761800000;
   setenv("HOME", "/app/old", 1);
   CHECK(save_backups_record_write(rec, &w, "2026-11-03T13:10:00", false));
   CHECK(!file_has(rec, "/app/old"));
   setenv("HOME", "/app/new", 1);
   CHECK(save_backups_record_read(rec, &r) && r.num_declined == 1);
   CHECK(rec_str_equal(r.content_path, "/app/new/Documents/Game.cue"));
   CHECK(r.num_declined && rec_str_equal(r.declined[0].path, "/app/new/Documents/saves/Game.srm"));
   save_backups_record_free(&r);
   w.content_path = (char*)"/card/Game.cue";
   CHECK(save_backups_record_write(rec, &w, "2026-11-03T13:10:00", false));
   CHECK(save_backups_record_read(rec, &r) && rec_str_equal(r.content_path, "/card/Game.cue"));
   save_backups_record_free(&r);
   roots();
}
#endif

/* A later version's record, with keys this one does not know, nested
 * among the known ones: those are read, the rest skipped */
static void record_unknown_keys(void)
{
   struct save_record r;
   const char *rec = ROOT "/s/backups/records/Game.srm.json";
   put(rec, "{\"version\": 2, \"save\": \"" ROOT "/s/Game.srm\",\n"
         " \"later\": {\"core\": {\"name\": \"Other\"}, \"size\": 1},\n"
         " \"content\": {\"path\": \"Game.sfc\", \"size\": 1048576,"
         " \"more\": [{\"size\": 5}]},\n"
         " \"also\": [{\"path\": \"x\", \"size\": 1, \"mtime\": 2}, [\"path\"]],\n"
         " \"core\": {\"next\": {\"name\": \"Other\"}, \"name\": \"Snes9x\"}}\n");
   CHECK(save_backups_record_read(rec, &r) && !strcmp(r.core_name, "Snes9x") && r.content_size == 1048576);
   CHECK(r.content_path && !strcmp(r.content_path, "Game.sfc") && !r.core_version && !r.num_declined && !r.other_device);
   save_backups_record_free(&r);
}

/* A record cut short reads as none, nothing kept; so does a missing one */
static void record_unreadable(void)
{
   struct save_record w, r;
   void *buf   = NULL;
   int64_t len = 0;
   char *cut   = NULL;
   const char *rec = ROOT "/s/backups/records/Snes9x/Game.srm.json";
   record_roots();
   rec_fill(&w);
   CHECK(save_backups_record_write(rec, &w, "2026-11-03T13:10:00", false));
   CHECK(filestream_read_file(rec, &buf, &len));
   CHECK(buf && (cut = strstr((char*)buf, "\"core\": {")));
   if (cut)
   {
      cut[STRLEN_CONST("\"core\": {")] = '\0';
      put(rec, (const char*)buf);
      CHECK(!save_backups_record_read(rec, &r) && !r.save);
   }
   free(buf);
   CHECK(!save_backups_record_read(ROOT "/s/backups/records/none.json", &r) && !r.save);
   roots();
}

/* The longest name of a save whose record fits in @records: the name's
 * 199 bytes less ".json", and where a path has a limit, no more than is
 * left after the folder, ".json" and ".tmp" */
static long record_room(const char *records)
{
   long n = 199 - 5;
#ifdef SAVE_BACKUPS_PATH_MAX
   long room = SAVE_BACKUPS_PATH_MAX - 4 - (full_units(records) + 1) - 5;
   if (room < n)
      n = room;
#endif
   return n;
}

/* A save named to the limit has a record; one byte longer, its copies
 * still have a folder, but its record name does not fit */
static void record_path_too_long(void)
{
   char p[PATH_MAX_LENGTH], long_save[PATH_MAX_LENGTH];
   long n      = record_room(ROOT "/s/backups/records");
   size_t _len = STRLEN_CONST(ROOT "/s/");
   record_roots();
   strlcpy(long_save, ROOT "/s/", sizeof(long_save));
   memset(long_save + _len, 'g', (size_t)n - 4);
   strlcpy(long_save + _len + n - 4, ".srm", 5);
   CHECK(save_backups_record_path(p, sizeof(p), long_save) != 0);
   memset(long_save + _len, 'g', (size_t)n - 3);
   strlcpy(long_save + _len + n - 3, ".srm", 5);
   CHECK(save_backups_dir(p, sizeof(p), long_save) != 0);
   CHECK(save_backups_record_path(p, sizeof(p), long_save) == 0);
   roots();
}

/* save_backups_list_at() in @path's own folders */
static bool list_file(const char *path, struct save_backups_entries *copies,
      struct save_backups_entries *unsaved)
{
   struct save_backups_places p;
   bool ok =    save_backups_places_of(path, &p)
             && save_backups_list_at(path, &p, copies, unsaved);
   save_backups_places_free(&p);
   return ok;
}

/* Every copy of a save, beside it and in its own no-room folder, newest
 * first; another save's copies and recovery files are not its */
static void list_file_copies(void)
{
   size_t i;
   int changes;
   struct save_backups_entries copies, unsaved;
   static char rec[PATH_MAX_LENGTH];
   const char *save = ROOT "/ls/Game.srm";
   memset(&copies, 0, sizeof(copies));
   memset(&unsaved, 0, sizeof(unsaved));
   save_backups_set_roots(ROOT "/ls", NULL, NULL, NULL, ROOT "/lscfg",
         ROOT "/lsapp", "Snes9x");
   changes = save_backups_changes();
   put(save, "g1");
   set_time(15, 0, 0);
   CHECK(save_backups_copy_file_at(save, SAVE_BACKUP_CORE_CHANGED, true,
         NULL, NULL) == SAVE_BACKUP_MADE);
   put(save, "g2");
   set_time(15, 0, 1);
   CHECK(save_backups_copy_file_at(save, SAVE_BACKUP_REPLACED, true,
         NULL, NULL) == SAVE_BACKUP_MADE);
   put(save, "g3");
   set_time(15, 0, 2);
   CHECK(save_backups_copy_file_at(save, SAVE_BACKUP_BLANKED, true,
         NULL, NULL) == SAVE_BACKUP_MADE);
   put(ROOT "/ls/Other.srm", "o1");
   CHECK(save_backups_copy_file_at(ROOT "/ls/Other.srm",
         SAVE_BACKUP_CORE_CHANGED, true, NULL, NULL) == SAVE_BACKUP_MADE);
   set_time(15, 0, 3);
   CHECK(save_backups_recovery_folder(rec, sizeof(rec), save, false));
   CHECK(save_backups_copy_to(rec, save, "Snes9x", SAVE_BACKUP_CUT, "c4",
         2, true) == SAVE_BACKUP_MADE);
   CHECK(save_backups_changes() - changes >= 4);

   CHECK(list_file(save, &copies, &unsaved));
   CHECK(copies.num == 4 && unsaved.num == 0);
   for (i = 0; i < copies.num; i++)
   {
      CHECK(!strstr(copies.list[i].path, "Other"));
      CHECK(copies.list[i].size == 2 && copies.list[i].mtime > 0);
      if (i)
         CHECK(strcmp(copies.list[i - 1].name.time,
                  copies.list[i].name.time) > 0);
   }
   if (copies.num == 4)
   {
      CHECK(string_starts_with(copies.list[0].path, rec));
      CHECK(copies.list[0].name.reason == SAVE_BACKUP_CUT);
      CHECK(copies.list[3].name.reason == SAVE_BACKUP_CORE_CHANGED);
   }
   save_backups_entries_free(&copies);
   save_backups_entries_free(&unsaved);
   CHECK(!copies.list && !copies.num && !unsaved.list);
   roots();
}

/* Unsaved: the game's recovery files in the three places, not a legacy
 * name nor another file's */
static void list_file_unsaved(void)
{
   size_t i;
   struct save_backups_entries copies, unsaved;
   static char s[PATH_MAX_LENGTH];
   const char *save = ROOT "/lu/Game.srm";
   memset(&copies, 0, sizeof(copies));
   memset(&unsaved, 0, sizeof(unsaved));
   save_backups_set_roots(ROOT "/lu", NULL, NULL, NULL, ROOT "/lucfg",
         ROOT "/luapp", "Snes9x");
   set_time(15, 10, 0);
   CHECK(save_backups_recover(s, sizeof(s), save, "u1", 2, true));
   CHECK(strstr(s, "backups") != NULL);
   set_time(15, 10, 1);
   CHECK(save_backups_recover_away(s, sizeof(s), save, "u2", 2, true));
   CHECK(strstr(s, "lucfg") != NULL);
   put(ROOT "/luapp/recovery/Game - 2026-11-03 15-10-02 - 0001-kqmz"
         " - Snes9x - unsaved.srm", "u3");
   put(ROOT "/lucfg/recovery/RetroArch-recovery-srm-2026-11-03-15-10-03",
         "l1");
   put(ROOT "/lucfg/recovery/Game - 2026-11-03 15-10-04 - 0001-kqmz"
         " - Snes9x - unsaved.rtc", "r1");

   CHECK(list_file(save, &copies, &unsaved));
   CHECK(unsaved.num == 3 && copies.num == 0);
   for (i = 0; i < unsaved.num; i++)
   {
      const char *name = path_basename(unsaved.list[i].path);
      CHECK(!string_starts_with(name, "RetroArch-recovery"));
      CHECK(!string_ends_with(name, ".rtc"));
      CHECK(unsaved.list[i].name.reason == SAVE_BACKUP_UNSAVED);
      if (i)
         CHECK(strcmp(unsaved.list[i - 1].name.time,
                  unsaved.list[i].name.time) > 0);
   }
   save_backups_entries_free(&copies);
   save_backups_entries_free(&unsaved);
   roots();
}

/* The flat recovery folders cannot tell two saves of one name apart:
 * the file is listed for both */
static void list_file_other_saves(void)
{
   struct save_backups_entries copies, unsaved;
   static char a[PATH_MAX_LENGTH];
   memset(&copies, 0, sizeof(copies));
   memset(&unsaved, 0, sizeof(unsaved));
   save_backups_set_roots(ROOT "/lo", NULL, NULL, NULL, ROOT "/locfg",
         NULL, "Snes9x");
   put(ROOT "/locfg/recovery/Game - 2026-11-03 15-20-00 - 0001-kqmz"
         " - Snes9x - unsaved.srm", "u1");
   CHECK(list_file(ROOT "/lo/a/Game.srm", &copies, &unsaved));
   CHECK(unsaved.num == 1 && copies.num == 0);
   if (unsaved.num)
      strlcpy(a, unsaved.list[0].path, sizeof(a));
   save_backups_entries_free(&unsaved);
   CHECK(list_file(ROOT "/lo/b/Game.srm", &copies, &unsaved));
   CHECK(unsaved.num == 1 && copies.num == 0);
   if (unsaved.num)
      CHECK(string_is_equal(unsaved.list[0].path, a));
   save_backups_entries_free(&copies);
   save_backups_entries_free(&unsaved);
   roots();
}

/* App data the config folder: its recovery folders are listed once */
static void list_file_one_recovery_root(void)
{
   struct save_backups_entries copies, unsaved;
   static char rec[PATH_MAX_LENGTH];
   const char *save = ROOT "/l1/Game.srm";
   memset(&copies, 0, sizeof(copies));
   memset(&unsaved, 0, sizeof(unsaved));
   save_backups_set_roots(ROOT "/l1", NULL, NULL, NULL, ROOT "/l1cfg",
         ROOT "/l1cfg/", "Snes9x");
   set_time(15, 30, 0);
   CHECK(save_backups_recovery_folder(rec, sizeof(rec), save, false));
   CHECK(save_backups_copy_to(rec, save, "Snes9x", SAVE_BACKUP_CUT, "c1",
         2, true) == SAVE_BACKUP_MADE);
   put(ROOT "/l1cfg/recovery/Game - 2026-11-03 15-30-01 - 0001-kqmz"
         " - Snes9x - unsaved.srm", "u1");
   CHECK(list_file(save, &copies, &unsaved));
   CHECK(copies.num == 1 && unsaved.num == 1);
   save_backups_entries_free(&copies);
   save_backups_entries_free(&unsaved);
   roots();
}

int main(void)
{
#ifdef SAVE_BACKUPS_PATH_MAX
   char core[41];
#ifdef RUN_UNITS
   if (full_units(ROOT) > RUN_UNITS)
      path_max += full_units(ROOT) - RUN_UNITS;
#endif
   memset(core, 'k', 40);
   core[40] = '\0';
   /* long4's game has the least room */
   if (game_limit(ROOT "/long4", core, ".srm") < 4)
   {
      puts("FAIL save_backups_test: run folder too long");
      return 1;
   }
#endif
   rm_tree(ROOT);
   CHECK(path_mkdir(ROOT));
   copy_complete();
   /* This device's tag in the names below */
   put(ROOT "/device/" SAVE_BACKUPS_FOLDERS_FILE,
         "[\n  {\"device\": \"kqmz\"}\n]\n");
   save_backups_set_roots(NULL, NULL, NULL, NULL, ROOT "/device", NULL, NULL);
   retention_default();
   backup_folders();
   backup_system_fallback();
   backup_names();
   backup_core_chars();
   backup_collisions();
   backup_identical_skip();
   identical_skip_same_core();
   skip_other_device();
   backup_retention();
   backup_retention_not_loaded();
   backup_retention_previous_session();
   backup_held();
   backup_retention_cut();
   backup_retention_long();
   backup_retention_mark();
   retention_keeps_first_of_session();
   retention_clock_back();
   retention_mixed_names();
   retention_keep_newest_timeline();
   retention_keep_everything();
   retention_one_off_never();
   retention_exemptions();
   retention_cloud_sync_fixed();
   retention_due();
   retention_setter_applies();
   retention_setter_rejects();
   retention_changed_elsewhere_kept();
   retention_used_state_kept();
   retention_used_save_kept();
   retention_secs();
   retention_thin_buckets();
   retention_thin_burst();
   retention_thin_max_age();
   retention_clock_1970();
   retention_clock_stuck();
   retention_dst_fall_back();
   retention_same_second();
   retention_thin_exempt();
   retention_thin_week_thursday();
   retention_thin_due();
   retention_recovery_newest();
   retention_recovery_refused();
   retention_recovery_told();
   retention_recovery_no_predicate();
   retention_recovery_guard();
   retention_recovery_reuse_kept();
   retention_recovery_one_reading();
   retention_guard_missing_save();
   retention_beside_unsaved_never();
   retention_call_sites();
   retention_two_devices();
   retention_cycle();
   retention_cycle_reasons();
   same_number_two_devices();
   backup_taken_number();
   backup_parse_tagged();
   backup_long_numbered();
   backup_number_cap();
   retention_at_cap();
   backup_list_failed();
   backup_list_made_meanwhile();
   backup_name_room();
#ifdef SAVE_BACKUPS_PATH_MAX
   backup_deep();
   backup_no_room();
   backup_no_room_recovery_dir();
   backup_no_room_own_folder();
   retention_call_site_own_folder();
   backup_no_room_recovery_fallbacks();
   backup_moved();
   backup_dir_units();
#endif
   recovery_chain();
   in_place_write_fails();
   backup_dir_too_long();
   recovery_newest_tie();
   backup_sync();
   recovery_held_sync();
   names_taken_once();
   owed_copy_name_held();
   backup_no_time();
   folders_list();
   folders_old_roots();
   folders_alternate();
   save_folders_corrupt_kept();
   device_tag();
   device_tag_adopted();
   note_root_kind();
   note_dropped_when_gone();
   record_path_layout();
   record_round_trip();
#if TARGET_OS_IPHONE
   record_app_moved();
#endif
   record_unknown_keys();
   record_unreadable();
   record_path_too_long();
   list_file_copies();
   list_file_unsaved();
   list_file_other_saves();
   list_file_one_recovery_root();
   save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, NULL);
   rm_tree(ROOT);
   puts(failures ? "FAIL save_backups_test" : "PASS save_backups_test");
   return failures ? 1 : 0;
}
