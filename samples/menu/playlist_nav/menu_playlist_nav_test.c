/* Menu playlist navigation harness.
 *
 * This links the shipping RetroArch objects - every one the real
 * binary has - with only main() replaced.  Nothing is stubbed:
 * menu_displaylist_ctl(), menu_driver_iterate(), the entry list, the
 * refresh gate and the action dispatch are all the real ones.
 *
 * Three field reports came out of the seam between the playlist
 * reader and the menu, and no oracle that stopped at the reader could
 * see any of them:
 *
 *   1. Open a playlist, go back, open a different one, and the FIRST
 *      playlist's entries were listed under the second one's heading.
 *   2. Fixed by dropping the cache as soon as a different playlist is
 *      requested - after which the second playlist came up BLANK and
 *      the screen was stuck, because an empty list is unrecoverable:
 *      generic_menu_entry_action() takes its callbacks from the
 *      selected entry, and gates the rebuild on selection_buf_size.
 *   3. Fixed by always leaving a placeholder - after which the list
 *      populated only when the user pressed something, because
 *      ENTRIES_NEED_REFRESH is consumed only in that same
 *      input-driven function.  menu_driver_iterate() now pumps a
 *      pending read every frame.
 *
 * None of them reproduced on a desktop.  With local stdio a playlist
 * is read inside the first budgeted slice, so the yield path is never
 * taken at all.  Android reaches content outside the app sandbox
 * through SAF, which RetroArch drives through a VFS, and it is slow
 * enough that the read really does stop part way.  The harness
 * installs a VFS that returns short reads through the same seam the
 * frontend uses (filestream_vfs_init), which is what makes the yield
 * path reachable here.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <boolean.h>
#include <retro_timers.h>
#include "../../../menu/menu_rows.h"
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <vfs/vfs_implementation.h>

#include "../../../msg_hash_lbl_str.h"
#include "../../../msg_hash_lbl_str.h"
#include "../../../menu/menu_defines.h"
#include "../../../menu/menu_driver.h"
#include "../../../menu/menu_entries.h"
#include "../../../menu/menu_displaylist.h"
#include "../../../menu/menu_cbs.h"
#include "../../../input/input_driver.h"
#include "../../../playlist.h"
#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../frontend/frontend_driver.h"
#include <time/rtime.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include "../../sample_fixture.h"

static unsigned failures = 0;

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

static char fixture_dir[512];
static char path_n64[640];
static char path_nes[640];
static char path_based[640];
static char path_lvw[640];
static char path_hist[640];

/* ------------------------------------------------------------------ */
/* SAF stand-in: short reads, so a playlist read yields               */
/* ------------------------------------------------------------------ */

/* Small enough that a playlist takes many round trips, which is what
 * makes the read yield the way it does over SAF. */
#define SAF_SHORT_READ 512

static unsigned saf_read_calls;

/* Per-read cost.  Short reads alone reproduce SAF's syscall COUNT
 * but not its latency - a local read is microseconds, where a SAF
 * read is an IPC round trip.  Without the delay the whole playlist
 * still fits inside one budget slice on a desktop and the yield path
 * stays unreachable, which is precisely why none of the three field
 * reports reproduced here. */
#define SAF_READ_LATENCY_US 40

static int64_t saf_read(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len)
{
   saf_read_calls++;
   if (len > SAF_SHORT_READ)
      len = SAF_SHORT_READ;
   retro_sleep_us(SAF_READ_LATENCY_US);
   return retro_vfs_file_read_impl(stream, s, len);
}

static struct retro_vfs_interface saf_vfs;
static struct retro_vfs_interface_info saf_vfs_info;

static void saf_vfs_install(void)
{
   saf_vfs.get_path        = retro_vfs_file_get_path_impl;
   saf_vfs.open            = retro_vfs_file_open_impl;
   saf_vfs.close           = retro_vfs_file_close_impl;
   saf_vfs.size            = retro_vfs_file_size_impl;
   saf_vfs.tell            = retro_vfs_file_tell_impl;
   saf_vfs.seek            = retro_vfs_file_seek_impl;
   saf_vfs.read            = saf_read;   /* the slow bit */
   saf_vfs.write           = retro_vfs_file_write_impl;
   saf_vfs.flush           = retro_vfs_file_flush_impl;
   saf_vfs.remove          = retro_vfs_file_remove_impl;
   saf_vfs.rename          = retro_vfs_file_rename_impl;
   saf_vfs.truncate        = retro_vfs_file_truncate_impl;
   saf_vfs.stat            = retro_vfs_stat_impl;
   saf_vfs.mkdir           = retro_vfs_mkdir_impl;
   saf_vfs.opendir         = retro_vfs_opendir_impl;
   saf_vfs.readdir         = retro_vfs_readdir_impl;
   saf_vfs.dirent_get_name = retro_vfs_dirent_get_name_impl;
   saf_vfs.dirent_is_dir   = retro_vfs_dirent_is_dir_impl;
   saf_vfs.closedir        = retro_vfs_closedir_impl;

   saf_vfs_info.required_interface_version = 3;
   saf_vfs_info.iface                      = &saf_vfs;

   filestream_vfs_init(&saf_vfs_info);
}

/* ------------------------------------------------------------------ */
/* Fixtures                                                           */
/* ------------------------------------------------------------------ */

static bool write_playlist_order(const char *path, const char *content_dir,
      unsigned entries, bool reverse_titles)
{
   unsigned i;
   FILE *f = fopen(path, "wb");
   if (!f)
      return false;
   fprintf(f, "{\n  \"version\": \"1.5\",\n");
   if (reverse_titles)
      fprintf(f, "  \"sort_mode\": %u,\n", (unsigned)PLAYLIST_SORT_MODE_OFF);
   fprintf(f, "  \"items\": [\n");
   for (i = 0; i < entries; i++)
      fprintf(f,
            "    { \"path\": \"%s/game%05u.bin\", \"label\": \"%s %05u\","
            " \"core_path\": \"DETECT\", \"core_name\": \"DETECT\","
            " \"crc32\": \"00000000|crc\", \"db_name\": \"t.lpl\" }%s\n",
            content_dir, i, content_dir + 7, reverse_titles ? entries - i - 1 : i,
            (i + 1 < entries) ? "," : "");
   fprintf(f, "  ]\n}\n");
   fclose(f);
   return true;
}

static bool write_playlist(const char *path, const char *content_dir,
      unsigned entries)
{
   return write_playlist_order(path, content_dir, entries, false);
}

/* As write_playlist, but recording a base_content_directory - the
 * shape of the #19427 attachment. */
static bool write_playlist_with_base(const char *path,
      const char *content_dir, unsigned entries)
{
   unsigned i;
   FILE *f = fopen(path, "wb");
   if (!f)
      return false;
   fprintf(f, "{\n  \"version\": \"1.5\",\n"
              "  \"base_content_directory\": \"%s\",\n"
              "  \"items\": [\n", content_dir);
   for (i = 0; i < entries; i++)
      fprintf(f,
            "    { \"path\": \"%s/game%05u.bin\", \"label\": \"%s %05u\","
            " \"core_path\": \"DETECT\", \"core_name\": \"DETECT\","
            " \"crc32\": \"00000000|crc\", \"db_name\": \"t.lpl\" }%s\n",
            content_dir, i, content_dir + 7, i,
            (i + 1 < entries) ? "," : "");
   fprintf(f, "  ]\n}\n");
   fclose(f);
   return true;
}

/* A saved Explore view, the shape explore_action_saveview_complete()
 * writes.  The Playlists screen lists it from the same directory walk
 * that finds the .lpl files. */
static bool write_view(const char *path)
{
   FILE *f = fopen(path, "wb");
   if (!f)
      return false;
   fprintf(f, "{\n  \"filter_name\": \"metroid\",\n"
              "  \"filter_equal\": {\n    \"genre\": \"Platform\"\n  }\n}\n");
   fclose(f);
   return true;
}
/* ------------------------------------------------------------------ */

static menu_rows_t *selection_buf(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   return menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
}

/* Builds the "Playlists" screen - the list of .lpl files - the way
 * opening that screen does. */
static size_t open_playlists_screen(void)
{
   menu_displaylist_info_t info;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf           = selection_buf();
   menu_rows_t *menu_stack    = MENU_LIST_GET(menu_st->entries.list, 0);
   settings_t *settings       = config_get_ptr();

   if (!buf || !menu_stack)
      return 0;

   menu_entries_clear(buf);
   menu_entries_append(menu_stack, fixture_dir,
         MENU_ENUM_LABEL_PLAYLISTS_TAB_STR,
         MENU_ENUM_LABEL_PLAYLISTS_TAB,
         MENU_SETTING_ACTION, 0, 0, NULL);

   menu_displaylist_info_init(&info);
   info.list          = buf;
   info.path          = strdup(fixture_dir);
   info.label         = strdup(MENU_ENUM_LABEL_PLAYLISTS_TAB_STR);
   info.enum_idx      = MENU_ENUM_LABEL_PLAYLISTS_TAB;
   info.type          = MENU_SETTING_ACTION;
   info.directory_ptr = 0;

   menu_displaylist_ctl(DISPLAYLIST_DATABASE_PLAYLISTS, &info,
         settings);
   menu_displaylist_process(&info);
   menu_displaylist_info_free(&info);

   return buf->size;
}

/* Presses OK on the first entry whose path (or, for entries that
 * carry a file path in the label slot, whose label) contains
 * @needle, through the real dispatcher and whatever action_ok the
 * menu bound to that entry. */
static bool press_ok_at(size_t index)
{
   char entry_path_text[NAME_MAX_LENGTH];
   char entry_value_text[NAME_MAX_LENGTH];
   struct menu_row_view entry;
   menu_rows_t *list = selection_buf();
   if (!list || index >= list->size)
      return false;
   menu_state_get_ptr()->selection_ptr = index;
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = entry_path_text;
   entry.value_buffer = entry_value_text;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED | MENU_ENTRY_FLAG_VALUE_ENABLED;
   menu_entry_get(&entry, 0, index, NULL, true);
   menu_entry_action(&entry, index, MENU_ACTION_OK);
   return true;
}

static bool press_ok_on_match(const char *needle, bool match_label)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf           = selection_buf();
   size_t i;

   if (!buf)
      return false;

   for (i = 0; i < buf->size; i++)
   {
      const char *s = match_label ? buf->list[i].label : buf->list[i].path;
      if (s && strstr(s, needle))
      {
         struct menu_row_view entry;
         struct menu_row_text fields;
         menu_st->selection_ptr = i;
         MENU_ENTRY_INITIALIZE(entry);
         entry.path_buffer = fields.path;
         entry.value_buffer = fields.value;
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

/* Selects the entry whose path ends in @leaf and presses OK on it.
 * This is what a tap on a playlist does. */
static bool select_and_press_ok(const char *leaf)
{
   return press_ok_on_match(leaf, false);
}

/* One frame of the real menu, which is what pumps a pending read. */
static void run_frame(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
         config_get_ptr(), MENU_ACTION_NOOP,
         cpu_features_get_time_usec());
}

/* Frames until a pending read completes.  No input of any kind. */
static unsigned run_until_loaded(void)
{
   unsigned frames = 0;
   /* The read, then the rows a large playlist fills in a time budget
    * a frame: a slow machine is still filling when the read is done */
   while (   (playlist_init_cached_pending()
            || menu_displaylist_staged_pending())
         && frames < 100000)
   {
      run_frame();
      frames++;
   }
   return frames;
}

/* The label of the first listed entry - which playlist is on screen.
 * The fixtures put the system in the label, the way a real playlist's
 * titles identify it. */
static const char *first_label(void)
{
   menu_rows_t *buf = selection_buf();
   if (!buf || !buf->size)
      return NULL;
   return buf->list[0].label ? buf->list[0].label : "";
}

/* ------------------------------------------------------------------ */
/* Lanes - driven the way a user drives the menu                      */
/* ------------------------------------------------------------------ */

/* Report 2: opening a playlist must never leave the list empty.  An
 * empty list is unrecoverable - the rebuild is gated on
 * selection_buf_size and the back action needs a selected entry - so
 * the screen becomes one the user cannot leave. */
static void lane_never_empty(void)
{
   unsigned had = failures;
   size_t n;

   CHECK(open_playlists_screen() > 0, "the Playlists screen was empty");
   CHECK(select_and_press_ok("n64.lpl"), "no n64 entry to press OK on");

   n = selection_buf() ? selection_buf()->size : 0;
   CHECK(n > 0,
         "opening a playlist left %u entries.  An empty list is "
         "unrecoverable: the rebuild is gated on selection_buf_size "
         "and the back action needs a selected entry, so the screen "
         "becomes inescapable", (unsigned)n);

   if (failures == had)
      fprintf(stderr, "[pass] never-empty lane (%u entries)\n",
            (unsigned)n);
}

/* A selection past the end of the list - a list rebuilt shorter
 * before the selection is re-clamped - reads nothing. */
static void lane_entry_past_end(void)
{
   unsigned had     = failures;
   menu_rows_t *buf = selection_buf();
   struct menu_row_view entry;

   CHECK(buf && buf->size > 0, "no entry list to read past");
   if (buf && buf->size > 0)
   {
      MENU_ENTRY_INITIALIZE(entry);
      menu_entry_get(&entry, 0, buf->size, NULL, true);
      CHECK(entry.idx == 0,
            "menu_entry_get filled entry %u of a %u-entry list",
            entry.idx, (unsigned)buf->size);
   }
   if (failures == had)
      fprintf(stderr, "[pass] entry-past-end lane\n");
}

/* Builds @type under @label the way opening that screen does, the
 * label pushed on the stack as the entry that opened it. */
static size_t open_screen(enum menu_displaylist_ctl_state type,
      const char *label, enum msg_hash_enums enum_idx, const char *path)
{
   menu_displaylist_info_t info;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf           = selection_buf();
   menu_rows_t *menu_stack    = MENU_LIST_GET(menu_st->entries.list, 0);

   if (!buf || !menu_stack)
      return 0;
   menu_entries_clear(buf);
   menu_entries_append(menu_stack, path, label, enum_idx,
         MENU_SETTING_ACTION, 0, 0, NULL);
   menu_displaylist_info_init(&info);
   info.list          = buf;
   info.path          = strdup(path);
   info.label         = strdup(label);
   info.enum_idx      = enum_idx;
   info.type          = MENU_SETTING_ACTION;
   info.directory_ptr = 0;
   menu_displaylist_ctl(type, &info, config_get_ptr());
   menu_displaylist_process(&info);
   menu_displaylist_info_free(&info);
   return buf->size;
}

static struct menu_row horizontal_cold_row;

static size_t horizontal_cold_selection(void *data)
{
   (void)data;
   return 1;
}

static size_t horizontal_cold_size(void *data, enum menu_list_type type)
{
   (void)data; (void)type;
   return 0;
}

static void *horizontal_cold_entry(void *data, enum menu_list_type type,
      unsigned index)
{
   (void)data;
   return type == MENU_LIST_HORIZONTAL && index == 0 ? &horizontal_cold_row : NULL;
}

/* A horizontal tab must expose a loading row even before the first
 * cached playlist exists, so ordinary menu frames can refresh it. */
static void lane_horizontal_cold_playlist(void)
{
   struct menu_state *menu = menu_state_get_ptr();
   const menu_ctx_driver_t *saved = menu->driver_ctx;
   menu_ctx_driver_t driver = *saved;
   size_t count;
   driver.ident = "xmb";
   driver.list_get_selection = horizontal_cold_selection;
   driver.list_get_size = horizontal_cold_size;
   driver.list_get_entry = horizontal_cold_entry;
   memset(&horizontal_cold_row, 0, sizeof(horizontal_cold_row));
   horizontal_cold_row.path = (char*)path_basename(path_n64);
   horizontal_cold_row.type = FILE_TYPE_PLAYLIST_COLLECTION;
   playlist_free_cached();
   menu->driver_ctx = &driver;
   count = open_screen(DISPLAYLIST_HORIZONTAL, MENU_ENUM_LABEL_HORIZONTAL_MENU_STR,
         MENU_ENUM_LABEL_HORIZONTAL_MENU, "");
   CHECK(playlist_init_cached_pending(), "horizontal cold load exercises the deferred reader");
   CHECK(count > 0, "first horizontal visit must retain a selectable loading row");
   if (count)
   {
      run_until_loaded();
      CHECK(selection_buf()->size == 1500,
            "horizontal cold load finishes without visiting another tab");
      count = open_screen(DISPLAYLIST_HORIZONTAL, MENU_ENUM_LABEL_HORIZONTAL_MENU_STR,
            MENU_ENUM_LABEL_HORIZONTAL_MENU, "");
      CHECK(count > 0, "warm horizontal visit retains its first batch");
      run_until_loaded();
      CHECK(selection_buf()->size == 1500,
            "warm and first horizontal visits show the same playlist");
   }
   menu->driver_ctx = saved;
   playlist_free_cached();
}

/* What a selection change does: the menu driver records it. */
static void set_selection(size_t i)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_st->selection_ptr     = i;
   if (menu_st->driver_ctx && menu_st->driver_ctx->navigation_set)
      menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
}

/* RGUI remembers a selection per playlist, by the playlist's row in the
 * Playlists screen, in an array of NAME_MAX_LENGTH slots that the
 * History selection follows. A playlist in a row past the last slot is
 * not remembered: it used to write its selection over History's, so
 * picking an entry in it moved where History reopens. */
static void lane_many_playlists_keep_history(void)
{
   unsigned had               = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   char path[700];
   size_t i, n, row = 0;

   for (i = 0; i < NAME_MAX_LENGTH + 8; i++)
   {
      snprintf(path, sizeof(path), "%s/pl%04u.lpl", fixture_dir, (unsigned)i);
      if (!write_playlist(path, "/games/many", 3))
         return;
   }
   settings->uints.menu_remember_selection = MENU_REMEMBER_SELECTION_ALWAYS;

   /* History, remembered on its second entry; the history file is read
    * in the background like any playlist */
   open_screen(DISPLAYLIST_HISTORY,
         MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR,
         MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY, path_hist);
   run_until_loaded();
   CHECK(selection_buf() && selection_buf()->size >= 3,
         "History did not list the fixture's entries");
   set_selection(1);

   /* the playlist in the first row past the last slot: an entry in it */
   n = open_playlists_screen();
   if (n > NAME_MAX_LENGTH)
      row = NAME_MAX_LENGTH;
   CHECK(row && selection_buf()->list[row].path
         && strstr(selection_buf()->list[row].path, ".lpl"),
         "row %u of %u is not a playlist", (unsigned)NAME_MAX_LENGTH,
         (unsigned)n);
   if (!row)
      return;
   set_selection(row);
   CHECK(press_ok_on_match(selection_buf()->list[row].path, false),
         "could not open the playlist at row %u", (unsigned)row);
   run_until_loaded();
   CHECK(selection_buf() && selection_buf()->size >= 3,
         "the playlist at row %u did not open", (unsigned)row);
   set_selection(2);

   /* History reopens where it was */
   open_screen(DISPLAYLIST_HISTORY,
         MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR,
         MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY, path_hist);
   run_until_loaded();
   CHECK(menu_st->selection_ptr == 1,
         "History reopened on entry %u, not 1: the playlist at row %u "
         "wrote its selection over History's",
         (unsigned)menu_st->selection_ptr, (unsigned)row);

   for (i = 0; i < NAME_MAX_LENGTH + 8; i++)
   {
      snprintf(path, sizeof(path), "%s/pl%04u.lpl", fixture_dir, (unsigned)i);
      unlink(path);
   }
   if (failures == had)
      fprintf(stderr, "[pass] many-playlists-keep-history lane\n");
}

/* What the back button does, and the frame that rebuilds the list. */
static void press_back(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t sel                 = menu_st->selection_ptr;
   char entry_path_text[NAME_MAX_LENGTH];
   struct menu_row_view entry;
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = entry_path_text;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, sel, NULL, true);
   menu_entry_action(&entry, sel, MENU_ACTION_CANCEL);
   run_frame();
}

/* The row of @leaf in the list on screen. */
static size_t row_of(const char *leaf)
{
   menu_rows_t *buf = selection_buf();
   size_t i;
   for (i = 0; buf && i < buf->size; i++)
      if (buf->list[i].path && strstr(buf->list[i].path, leaf))
         return i;
   return (size_t)-1;
}

/* Opens @leaf from the Playlists screen on screen, as a tap does. */
static bool open_from_playlists(const char *leaf)
{
   size_t row = row_of(leaf);
   if (row == (size_t)-1)
      return false;
   set_selection(row);
   return press_ok_on_match(leaf, false);
}

/* RGUI restores a playlist's selection from its row's slot. When the
 * row now holds a shorter playlist, the selection lands on its last
 * entry instead of past the end. */
static void lane_restored_selection_clamped(void)
{
   unsigned had               = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   char big[700], small[700];
   size_t row;

   config_get_ptr()->uints.menu_remember_selection = MENU_REMEMBER_SELECTION_ALWAYS;
   snprintf(big,   sizeof(big),   "%s/aa_big.lpl",   fixture_dir);
   snprintf(small, sizeof(small), "%s/ab_small.lpl", fixture_dir);
   if (!write_playlist(big, "/games/big", 1500)
         || !write_playlist(small, "/games/small", 10))
      return;

   open_playlists_screen();
   row = row_of("aa_big.lpl");
   CHECK(open_from_playlists("aa_big.lpl"), "could not open aa_big");
   run_until_loaded();
   CHECK(selection_buf() && selection_buf()->size > 1200, "aa_big did not load");
   set_selection(1200);
   press_back();

   /* the big playlist goes; the small one moves up into its row */
   unlink(big);
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   run_frame();
   CHECK(row_of("ab_small.lpl") == row, "ab_small.lpl is in row %u, not %u",
         (unsigned)row_of("ab_small.lpl"), (unsigned)row);
   CHECK(open_from_playlists("ab_small.lpl"), "could not open ab_small");
   run_until_loaded();
   CHECK(selection_buf() && selection_buf()->size == 10, "ab_small did not load");
   CHECK(menu_st->selection_ptr == 9,
         "the 10-entry playlist opened on entry %lu",
         (unsigned long)menu_st->selection_ptr);
   press_back();

   unlink(small);
   if (failures == had)
      fprintf(stderr, "[pass] restored-selection-clamped lane\n");
}

/* A selection restored while the playlist is still being read - the
 * list a "Loading" placeholder - is kept for the full list.  5000
 * entries take frames to fill on any machine, so the selection is
 * also past the first batch while the rest are filled in. */
static void lane_restored_selection_kept_through_load(void)
{
   unsigned had               = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   char keep[700];

   config_get_ptr()->uints.menu_remember_selection = MENU_REMEMBER_SELECTION_ALWAYS;
   snprintf(keep, sizeof(keep), "%s/ac_keep.lpl", fixture_dir);
   if (!write_playlist(keep, "/games/keep", 5000))
      return;

   open_playlists_screen();
   CHECK(open_from_playlists("ac_keep.lpl"), "could not open ac_keep");
   run_until_loaded();
   set_selection(3000);
   press_back();

   /* another playlist in between, so the next open reads again */
   CHECK(open_from_playlists("n64.lpl"), "could not open n64");
   run_until_loaded();
   press_back();

   CHECK(open_from_playlists("ac_keep.lpl"), "could not reopen ac_keep");
   CHECK(playlist_init_cached_pending(),
         "the reopen did not read in the background, so this lane does "
         "not reach the placeholder it exists for");
   run_until_loaded();
   CHECK(selection_buf() && selection_buf()->size > 3000, "ac_keep did not load");
   CHECK(menu_st->selection_ptr == 3000,
         "ac_keep reopened on entry %lu, not 3000",
         (unsigned long)menu_st->selection_ptr);
   press_back();

   unlink(keep);
   if (failures == had)
      fprintf(stderr, "[pass] restored-selection-kept-through-load lane\n");
}

/* Report 3: a read that yields must finish on frames alone, with no
 * input at all. */
static void lane_frames_alone_finish_the_read(void)
{
   unsigned had = failures;
   unsigned frames;

   CHECK(open_playlists_screen() > 0, "the Playlists screen was empty");
   CHECK(select_and_press_ok("n64.lpl"), "no n64 entry to press OK on");

   frames = run_until_loaded();

   CHECK(frames > 0,
         "the read completed inside the OK press, so this lane is not "
         "exercising the pump it exists for - the VFS is not slow "
         "enough, or the playlist is not big enough");
   CHECK(!playlist_init_cached_pending(),
         "still pending after %u frames - a read that yields never "
         "completes without input", frames);
   CHECK(selection_buf() && selection_buf()->size > 1,
         "after the read completed the list still holds %u entries - "
         "the pump did not rebuild it",
         selection_buf() ? (unsigned)selection_buf()->size : 0);

   if (failures == had)
      fprintf(stderr, "[pass] frames-finish-the-read lane (%u frames)\n",
            frames);
}

/* Report 1: open one playlist, go back, open another - what is on
 * screen must be what was asked for, not the previous playlist's
 * entries.  The reported sequence, pressed rather than simulated. */
static void lane_switch_shows_requested(void)
{
   unsigned had = failures;
   const char *lbl;

   CHECK(open_playlists_screen() > 0, "the Playlists screen was empty");
   CHECK(select_and_press_ok("n64.lpl"), "no n64 entry");
   run_until_loaded();
   lbl = first_label();
   CHECK(lbl && strstr(lbl, "n64"),
         "the N64 playlist listed \"%s\"", lbl ? lbl : "(empty)");

   /* Back to Playlists, then open the other one. */
   CHECK(open_playlists_screen() > 0, "back to Playlists failed");
   CHECK(select_and_press_ok("nes.lpl"), "no nes entry");

   /* Checked HERE, before the read has finished: this is the window
    * the bug lived in.  For however many frames the load takes, the
    * screen must not still be showing the playlist the user just
    * navigated away from - that is what was reported, and waiting
    * for the load to finish before looking would miss it entirely. */
   lbl = first_label();
   CHECK(!lbl || !strstr(lbl, "n64"),
         "while the NES playlist was still loading the list showed "
         "\"%s\" - the previous playlist's entries, which is what "
         "the user sees for the whole of that load", lbl);

   run_until_loaded();

   lbl = first_label();
   CHECK(lbl && strstr(lbl, "nes"),
         "after switching to the NES playlist the list showed \"%s\" "
         "- the previous playlist's entries under the new heading, "
         "and selecting one would launch the wrong system's content",
         lbl ? lbl : "(empty)");

   /* And back again, the way a user cycles between two systems. */
   CHECK(open_playlists_screen() > 0, "back to Playlists failed");
   CHECK(select_and_press_ok("n64.lpl"), "no n64 entry");
   run_until_loaded();
   lbl = first_label();
   CHECK(lbl && strstr(lbl, "n64"),
         "switching back showed \"%s\"", lbl ? lbl : "(empty)");

   if (failures == had)
      fprintf(stderr, "[pass] switch-shows-requested lane\n");
}

/* Issue #19427: a playlist recording a base_content_directory,
 * opened with portable paths off, must load once and STAY loaded.
 * The reuse check compared the recorded base unconditionally, so
 * the rebuild after every completed read freed the playlist just
 * installed and began the read again - the placeholder flashing
 * once per completion.  In the broken state the parse is pending
 * again by the time each completing frame returns, so the read
 * never observably finishes, which the capped runner turns into a
 * failure. */
static void lane_based_playlist_loads_once(void)
{
   unsigned had     = failures;
   unsigned frames  = 0;
   unsigned repends = 0;
   unsigned i;

   CHECK(open_playlists_screen() > 0, "the Playlists screen was empty");
   CHECK(select_and_press_ok("based.lpl"), "no based entry to press OK on");

   CHECK(playlist_init_cached_pending(),
         "the read completed inside the OK press, so this lane is not "
         "exercising the pump it exists for");

   while (playlist_init_cached_pending() && frames < 600)
   {
      run_frame();
      frames++;
   }

   CHECK(!playlist_init_cached_pending(),
         "still pending after %u frames: the rebuild that follows every "
         "completed read is starting the read over - the #19427 restart "
         "cycle", frames);

   /* Stability: in the restart cycle every frame re-begins the read. */
   for (i = 0; i < 30; i++)
   {
      run_frame();
      if (playlist_init_cached_pending())
         repends++;
   }
   CHECK(repends == 0,
         "the read came back %u times after completing - one placeholder "
         "flash each", repends);
   CHECK(selection_buf() && selection_buf()->size > 1,
         "after the read completed the list holds %u entries",
         selection_buf() ? (unsigned)selection_buf()->size : 0);

   if (failures == had)
      fprintf(stderr,
            "[pass] based-playlist-loads-once lane (%u frames, 0 repends)\n",
            frames);
}

/* ------------------------------------------------------------------ */

/* Regression: a saved Explore view pressed on the Playlists screen
 * must push the deferred Explore list carrying the view's .lvw path.
 * These entries are appended under MENU_ENUM_LABEL_GOTO_EXPLORE with
 * the .lvw path in the LABEL slot (explore_get_view_path() reads it
 * back off the stack), so any dispatch that re-resolves the entry by
 * its label string misses every ok_dl_map row and falls through to
 * the archive/file browser - the menu came up showing root drives.
 * Broken for every driver without a sidebar; XMB/Ozone horizontal
 * lists never route through this callback, which is why only they
 * still worked. */
static void lane_saved_view_opens_explore(void)
{
#ifdef HAVE_LIBRETRODB
   unsigned had               = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *menu_stack    = MENU_LIST_GET(menu_st->entries.list, 0);
   struct menu_row *top      = NULL;

   CHECK(open_playlists_screen() > 0, "the Playlists screen was empty");
   CHECK(press_ok_on_match(".lvw", true),
         "no saved-view entry listed - the .lvw fixture was not "
         "picked up, or menu_content_show_explore is off");

   top = &menu_stack->list[menu_stack->size - 1];
   CHECK(top->label && string_is_equal(top->label,
            MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST_STR),
         "pressing a saved Explore view pushed \"%s\" instead of the "
         "deferred Explore list - the dispatcher resolved the entry "
         "by its label string, which for a saved view is the .lvw "
         "path, and fell through to the archive/file browser",
         top->label ? top->label : "(null)");
   CHECK(top->path && string_is_equal(top->path, path_lvw),
         "the pushed list carries \"%s\", not the view's .lvw path - "
         "explore_get_view_path() cannot load the view from it",
         top->path ? top->path : "(null)");
   CHECK(top->type == MENU_EXPLORE_TAB,
         "the pushed list has type %u, not MENU_EXPLORE_TAB - "
         "menu_displaylist_explore() will not treat it as a view",
         top->type);

   /* The plain Explore entry has the canonical label and no live
    * .lvw path; it must still resolve to the same list, and with
    * the label the view-path check downstream excludes. */
   CHECK(open_playlists_screen() > 0, "back to Playlists failed");
   CHECK(press_ok_on_match(MENU_ENUM_LABEL_GOTO_EXPLORE_STR, true),
         "no plain Explore entry to press OK on");
   top = &menu_stack->list[menu_stack->size - 1];
   CHECK(top->label && string_is_equal(top->label,
            MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST_STR),
         "the plain Explore entry pushed \"%s\"",
         top->label ? top->label : "(null)");
   CHECK(top->path && string_is_equal(top->path,
            MENU_ENUM_LABEL_GOTO_EXPLORE_STR),
         "the plain Explore entry pushed path \"%s\" - "
         "explore_get_view_path() would mistake it for a view",
         top->path ? top->path : "(null)");

   if (failures == had)
      fprintf(stderr, "[pass] saved-view-opens-explore lane\n");
#else
   fprintf(stderr,
         "[skip] saved-view-opens-explore lane (no HAVE_LIBRETRODB)\n");
#endif
}

/* ------------------------------------------------------------------ */


/* Searches the list on screen for @term, as typing it into the search
 * box and pressing Enter does, and lets the list rebuild. */
static bool search_for(const char *term)
{
   if (!menu_input_dialog_start_search())
      return false;
   input_driver_keyboard_line_type(term, strlen(term));
   input_keyboard_event(true, RETROK_RETURN, '\r', 0, RETRO_DEVICE_KEYBOARD);
   input_keyboard_event(false, RETROK_RETURN, 0, 0, RETRO_DEVICE_KEYBOARD);
   run_frame();
   run_until_loaded();
   return true;
}

/* The title of the selected entry. */
static const char *selected_title(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf           = selection_buf();
   if (!buf || menu_st->selection_ptr >= buf->size)
      return "";
   return buf->list[menu_st->selection_ptr].path
      ? buf->list[menu_st->selection_ptr].path : "";
}

/* Searches stack: each term narrows the list the last one left.
 * Cancelling a term goes back to the entry that was selected when
 * the term was entered, one level at a time. */
static void lane_search_cancel_restores_selection(unsigned remember)
{
   unsigned had               = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t full, narrowed;
   char before[256], middle[256];

   config_get_ptr()->uints.menu_remember_selection = remember;

   open_playlists_screen();
   CHECK(open_from_playlists("n64.lpl"), "could not open n64.lpl");
   run_until_loaded();
   full = selection_buf() ? selection_buf()->size : 0;
   CHECK(full == 1500, "n64.lpl listed %u entries, not 1500",
         (unsigned)full);
   if (failures != had)
      return;
   /* The entire preview can miss, or its last row can be the only hit.
    * Both must publish exactly one row with the original source index. */
   CHECK(search_for("01499"), "open late-match search");
   CHECK(selection_buf() && selection_buf()->size == 1
         && selection_buf()->list[0].entry_idx == 1499,
         "late match lost after an empty preview");
   press_back();
   run_until_loaded();
   CHECK(search_for("00511"), "open preview boundary search");
   CHECK(selection_buf() && selection_buf()->size == 1
         && selection_buf()->list[0].entry_idx == 511,
         "preview boundary match lost or duplicated");
   press_back();
   run_until_loaded();
   set_selection(1234);
   strlcpy(before, selected_title(), sizeof(before));

   CHECK(search_for("01"), "the search box did not open");
   narrowed = selection_buf() ? selection_buf()->size : 0;
   CHECK(narrowed > 0 && narrowed < full,
         "searching for \"01\" left %u of %u entries",
         (unsigned)narrowed, (unsigned)full);
   CHECK(menu_st->selection_ptr == 0,
         "a new search started on entry %u, not the first",
         (unsigned)menu_st->selection_ptr);
   if (failures != had)
      return;
   set_selection(narrowed / 2);
   strlcpy(middle, selected_title(), sizeof(middle));

   CHECK(search_for("012"), "the search box did not open");
   CHECK(selection_buf() && selection_buf()->size < narrowed,
         "the second term did not narrow the list");

   press_back();
   run_until_loaded();
   CHECK(selection_buf() && selection_buf()->size == narrowed,
         "cancelling the second term listed %u entries, not %u",
         selection_buf() ? (unsigned)selection_buf()->size : 0,
         (unsigned)narrowed);
   CHECK(string_is_equal(selected_title(), middle),
         "cancelling the second term selected \"%s\" (entry %u), not "
         "\"%s\" (entry %u)", selected_title(),
         (unsigned)menu_st->selection_ptr, middle,
         (unsigned)(narrowed / 2));

   press_back();
   run_until_loaded();
   CHECK(selection_buf() && selection_buf()->size == full,
         "cancelling the first term listed %u entries, not %u",
         selection_buf() ? (unsigned)selection_buf()->size : 0,
         (unsigned)full);
   CHECK(string_is_equal(selected_title(), before),
         "cancelling the first term selected \"%s\" (entry %u), not "
         "\"%s\" (entry 1234)", selected_title(),
         (unsigned)menu_st->selection_ptr, before);

   press_back();
   if (failures == had)
      fprintf(stderr, "[pass] search-cancel-restores-selection lane "
            "(remember selection %u)\n", remember);
}


/* A playlist whose entries name a core, for the inline core name. */
static bool write_core_playlist(const char *path, unsigned mode,
      const char *long_label)
{
   FILE *f = fopen(path, "wb");
   if (!f)
      return false;
   fprintf(f, "{\n  \"version\": \"1.5\",\n"
              "  \"label_display_mode\": %u,\n"
              "  \"items\": [\n", mode);
   fprintf(f, "    { \"path\": \"/games/core/a.bin\", \"label\": "
              "\"Title (USA)\", \"core_path\": \"/cores/x_libretro.so\","
              " \"core_name\": \"Core\", \"crc32\": \"00000000|crc\","
              " \"db_name\": \"t.lpl\" },\n");
   fprintf(f, "    { \"path\": \"/games/core/b.bin\", \"label\": \"%s\","
              " \"core_path\": \"/cores/x_libretro.so\","
              " \"core_name\": \"Core\", \"crc32\": \"00000000|crc\","
              " \"db_name\": \"t.lpl\" },\n", long_label);
   fprintf(f, "    { \"crc32\": \"00000000|crc\", \"db_name\": \"t.lpl\" }\n");
   fprintf(f, "  ]\n}\n");
   fclose(f);
   return true;
}

/* The title of the entry for the content at @path - the list keeps
 * the content path in each entry's label, and an entry without
 * content (@path NULL) has the playlist's in its place. The playlist
 * is sorted, so the rows are not in the order it was written in. */
static const char *title_for(const char *path)
{
   menu_rows_t *buf = selection_buf();
   size_t i;
   for (i = 0; buf && i < buf->size; i++)
   {
      const char *label = buf->list[i].label;
      bool content      = label && strstr(label, "/games/core/");
      if (path ? (content && string_is_equal(label, path)) : !content)
         return buf->list[i].path;
   }
   return NULL;
}

static void lane_staged_title_order(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t count = MENU_FILEBROWSER_ROW_BATCH * 3;
   unsigned remember = config_get_ptr()->uints.menu_remember_selection;
   size_t preview_row = 7;
   size_t index = 0;
   char path[700];
   menu_rows_t *list;
   snprintf(path, sizeof(path), "%s/staged_title.lpl", fixture_dir);
   config_get_ptr()->uints.menu_remember_selection = MENU_REMEMBER_SELECTION_ALWAYS;
   CHECK(write_playlist_order(path, "/games/reverse", (unsigned)count, true),
         "cannot write staged title fixture");
   open_playlists_screen();
   CHECK(open_from_playlists("staged_title.lpl"), "cannot open staged title fixture");
   run_until_loaded();
   menu_displaylist_playlist_view_set_title_order(true);
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   run_frame();
   list = selection_buf();
   CHECK(list && list->size == MENU_FILEBROWSER_ROW_BATCH + 1
         && menu_displaylist_staged_pending(), "refresh exposed %u rows",
         (unsigned)(list ? list->size : 0));
   if (list && list->size == MENU_FILEBROWSER_ROW_BATCH + 1)
   {
      set_selection(preview_row);
      index = list->list[preview_row].entry_idx;
      CHECK(index == MENU_FILEBROWSER_ROW_BATCH - preview_row - 1,
            "partial list has wrong title order");
      run_until_loaded();
      list = selection_buf();
      CHECK(list && list->size == count && menu_st->selection_ptr == count - index - 1
            && list->list[menu_st->selection_ptr].entry_idx == index,
            "adoption: size %u, row %u, index %u, wanted index %u",
            (unsigned)(list ? list->size : 0), (unsigned)menu_st->selection_ptr,
            (unsigned)(list && menu_st->selection_ptr < list->size ? list->list[menu_st->selection_ptr].entry_idx : 0), (unsigned)index);
   }
   config_get_ptr()->uints.menu_remember_selection = remember;
   menu_displaylist_playlist_view_set_title_order(false);
   run_until_loaded();
   press_back();
   unlink(path);
}

static void lane_temporary_playlist_sort(void)
{
   const char *titles[] = { "Zulu", "Beta", "Alpha", "beta" };
   char path[700];
   menu_rows_t *list;
   size_t i, selected;
   FILE *f;
   snprintf(path, sizeof(path), "%s/view_order.lpl", fixture_dir);
   f = fopen(path, "wb");
   CHECK(f != NULL, "cannot create view order fixture");
   if (!f)
      return;
   fprintf(f, "{\"version\":\"1.5\",\"sort_mode\":%u,\"items\":[",
         (unsigned)PLAYLIST_SORT_MODE_OFF);
   for (i = 0; i < ARRAY_SIZE(titles); i++)
      fprintf(f, "%s{\"path\":\"/games/%u.rom\",\"label\":\"%s\","
            "\"core_name\":\"DETECT\",\"core_path\":\"DETECT\"}",
            i ? "," : "", (unsigned)i, titles[i]);
   fputs("]}", f);
   fclose(f);
   open_playlists_screen();
   CHECK(open_from_playlists("view_order.lpl"), "could not open view order fixture");
   run_until_loaded();
   list = selection_buf();
   CHECK(list && list->size == ARRAY_SIZE(titles), "missing view order entries");
   if (list && list->size == ARRAY_SIZE(titles))
   {
      const menu_file_list_cbs_t *binding = (const menu_file_list_cbs_t*)
            list->list[0].actiondata;
      CHECK(binding && binding->shared_binding && binding->data.binding_refs == list->size,
            "playlist rows should share one binding");
      for (i = 1; i < list->size; i++)
         CHECK(list->list[i].actiondata == binding, "unexpected private playlist binding");
      {
         const struct playlist_entry *entry = NULL;
         playlist_get_index(playlist_get_cached(), 0, &entry);
         CHECK(entry && list->list[0].label == entry->path,
               "unchanged playlist path should use the load store");
      }
      selected = menu_displaylist_playlist_view_sort(list, 3, true);
      CHECK(list->list[0].entry_idx == 2 && list->list[1].entry_idx == 1
            && list->list[2].entry_idx == 3 && list->list[3].entry_idx == 0,
            "title order or equal-title order is wrong");
      CHECK(selected == 2 && string_is_equal(list->list[selected].label,
               "/games/3.rom"), "equal titles lost the selected game's identity");
      selected = menu_displaylist_playlist_view_sort(list, 0, false);
      CHECK(selected == 2 && string_is_equal(list->list[selected].label,
               "/games/2.rom"), "restoring order selected another game");
      for (i = 0; i < list->size; i++)
         CHECK(list->list[i].entry_idx == i, "playlist order was not restored");
   }
   press_back();
   unlink(path);
}

/* With the core name shown after each title, it follows the label as
 * the playlist's display mode leaves it, a label too long for a title
 * is cut without anything written past it, and an entry with neither
 * content, label nor core comes up as an empty title. */
static void lane_inline_core_name(void)
{
   unsigned had         = failures;
   settings_t *settings = config_get_ptr();
   bool sublabels       = settings->bools.playlist_show_sublabels;
   unsigned inline_core = settings->uints.playlist_show_inline_core_name;
   char plain[700], parens[700], long_label[301];
   const char *t;

   memset(long_label, 'L', 300);
   long_label[300] = '\0';
   snprintf(plain,  sizeof(plain),  "%s/core_plain.lpl",  fixture_dir);
   snprintf(parens, sizeof(parens), "%s/core_parens.lpl", fixture_dir);
   if (   !write_core_playlist(plain, LABEL_DISPLAY_MODE_DEFAULT, long_label)
       || !write_core_playlist(parens, LABEL_DISPLAY_MODE_REMOVE_PARENTHESES,
            long_label))
      return;
   settings->bools.playlist_show_sublabels        = false;
   settings->uints.playlist_show_inline_core_name =
         PLAYLIST_INLINE_CORE_DISPLAY_ALWAYS;

   open_playlists_screen();
   CHECK(open_from_playlists("core_plain.lpl"), "could not open core_plain");
   run_until_loaded();
   t = title_for("/games/core/a.bin");
   CHECK(t && string_is_equal(t, "Title (USA) | Core"),
         "the first title is \"%s\", not \"Title (USA) | Core\"",
         t ? t : "(none)");
   t = title_for("/games/core/b.bin");
   CHECK(t && strlen(t) == NAME_MAX_LENGTH - 1 && !strstr(t, "Core"),
         "a 300-byte label came up as a %u-byte title",
         t ? (unsigned)strlen(t) : 0);
   t = title_for(NULL);
   CHECK(t && !*t, "an entry with nothing to show is titled \"%s\"",
         t ? t : "(none)");
   press_back();

   open_playlists_screen();
   CHECK(open_from_playlists("core_parens.lpl"), "could not open core_parens");
   run_until_loaded();
   t = title_for("/games/core/a.bin");
   CHECK(t && string_is_equal(t, "Title | Core"),
         "with parentheses removed the first title is \"%s\", not "
         "\"Title | Core\"", t ? t : "(none)");
   press_back();

   settings->bools.playlist_show_sublabels        = sublabels;
   settings->uints.playlist_show_inline_core_name = inline_core;
   unlink(plain);
   unlink(parens);
   if (failures == had)
      fprintf(stderr, "[pass] inline-core-name lane\n");
}

/* Content information for a playlist entry that has no path - a
 * playlist line written without one, for a core that needs content:
 * the Path row says Not Available. It used to read the first byte of
 * the NULL path. */
static void lane_info_entry_without_path(void)
{
   unsigned had               = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf;
   playlist_config_t cfg;
   char lpl[700];
   char want[256];
   size_t i, rows;
   bool found                 = false;
   FILE *f;

   snprintf(lpl, sizeof(lpl), "%s/nopath.lpl", fixture_dir);
   if ((f = fopen(lpl, "wb")))
   {
      fprintf(f, "{\n  \"version\": \"1.5\",\n  \"items\": [\n"
                 "    { \"label\": \"No Path\","
                 " \"core_path\": \"/cores/none_libretro.so\","
                 " \"core_name\": \"None\","
                 " \"crc32\": \"00000000|crc\", \"db_name\": \"t.lpl\" }\n"
                 "  ]\n}\n");
      fclose(f);
   }

   memset(&cfg, 0, sizeof(cfg));
   cfg.capacity = 16;
   playlist_config_set_path(&cfg, lpl);
   CHECK(playlist_init_cached(&cfg), "the path-less playlist did not load");
   CHECK(menu_st->driver_data != NULL, "no menu handle");
   if (failures != had)
      return;
   menu_st->driver_data->rpl_entry_selection_ptr = 0;

   rows = open_screen(DISPLAYLIST_INFORMATION,
         msg_hash_to_str(MENU_ENUM_LABEL_INFORMATION),
         MENU_ENUM_LABEL_INFORMATION, "No Path");
   buf  = selection_buf();
   snprintf(want, sizeof(want), "%s: %s",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CONTENT_INFO_PATH),
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE));
   for (i = 0; buf && i < buf->size; i++)
      if (buf->list[i].path && string_is_equal(buf->list[i].path, want))
         found = true;
   CHECK(found, "no '%s' row among the %u rows of the entry's information",
         want, (unsigned)rows);

   playlist_free_cached();
   if (failures == had)
      fprintf(stderr, "[pass] info-entry-without-path lane\n");
}


static bool choose_playlist_view(bool group, unsigned choice)
{
   menu_rows_t *list;
   menu_file_list_cbs_t *cbs;
   menu_action_ok_playlist_view_options(0);
   run_frame();
   list = selection_buf();
   if (!list || list->size != 3)
      return false;
   if (!select_and_press_ok(group ? "Group By" : "Sort By"))
      return false;
   run_frame();
   list = selection_buf();
   if (!list || choice >= list->size)
      return false;
   cbs = (menu_file_list_cbs_t*)list->list[choice].actiondata;
   if (!cbs || !cbs->action_ok)
      return false;
   cbs->action_ok(list->list[choice].path, list->list[choice].label,
         list->list[choice].type, choice, list->list[choice].entry_idx);
   CHECK(!(menu_state_get_ptr()->flags & MENU_ST_FLAG_PREVENT_POPULATE),
         "view choice must update menu depth after leaving Options");
   run_frame();
   run_until_loaded();
   return true;
}


static void lane_xmb_builtin_view(enum menu_displaylist_ctl_state type,
      const char *label, enum msg_hash_enums id, const char *path,
      bool alphabetical, const char *system)
{
   FILE *file;
   menu_rows_t *list;
   size_t prefix = strlen(fixture_dir);
   struct menu_state *menu_st = menu_state_get_ptr();
   CHECK(!strncmp(path, fixture_dir, prefix) && path[prefix] == '/',
         "builtin fixture stays in its temporary directory");
   if (strncmp(path, fixture_dir, prefix) || path[prefix] != '/')
      return;
   file = fopen(path, "wb");
   CHECK(file != NULL, "write builtin view fixture");
   if (!file)
      return;
   fputs("{\"items\":[{\"path\":\"/games/same/z.rom\",\"label\":\"Zulu\"},"
         "{\"path\":\"/games/same/a.rom\",\"label\":\"Alpha\"}]}", file);
   fclose(file);
   playlist_free_cached();
   open_screen(type, label, id, path);
   run_until_loaded();
   list = selection_buf();
   CHECK(list->size == 2 && list->list[0].entry_idx == (alphabetical ? 1u : 0u),
         "%s retains its existing default ordering", system);
   CHECK(choose_playlist_view(true, PLAYLIST_VIEW_GROUP_FOLDER), "group builtin %s", system);
   CHECK(select_and_press_ok("same"), "open builtin folder %s", system);
   run_until_loaded();
   list = selection_buf();
   CHECK(list->size == 2 && list->list[0].entry_idx == (alphabetical ? 1u : 0u),
         "%s group retains its default ordering", system);
   CHECK(string_is_equal(menu_st->thumbnail_path_data->system, system),
         "%s groups retain the builtin thumbnail system", system);
   CHECK(choose_playlist_view(false, PLAYLIST_VIEW_SORT_ORIGINAL), "builtin original order");
   CHECK(selection_buf()->list[0].entry_idx == 0, "builtin original source order");
   CHECK(choose_playlist_view(false, PLAYLIST_VIEW_SORT_DEFAULT), "builtin default order");
   CHECK(selection_buf()->list[0].entry_idx == (alphabetical ? 1u : 0u),
         "builtin Default ordering is preserved inside a group");
   CHECK(choose_playlist_view(true, PLAYLIST_VIEW_GROUP_NONE), "builtin All");
   press_back();
}

static void check_xmb_group_navigation(void)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t *list;
   size_t source, narrowed, filtered_source;
   unsigned term;
   CHECK(press_ok_at(1), "open a non-first group folder");
   run_until_loaded();
   list = selection_buf();
   CHECK(list->size == 600, "non-first group retains its 600 games");
   set_selection(17);
   source = list->list[17].entry_idx;
   CHECK(search_for("00"), "open group search");
   narrowed = selection_buf()->size;
   CHECK(narrowed > 0 && narrowed < 600, "group search filters instead of jumping to a match");
   if (menu_entries_search_get_terms() && narrowed > 1 && narrowed < 600)
   {
      set_selection(1);
      filtered_source = selection_buf()->list[1].entry_idx;
      CHECK(search_for("000"), "open nested group search");
      CHECK(selection_buf()->size > 0 && selection_buf()->size < narrowed,
            "nested search narrows only the current group");
      press_back();
      run_until_loaded();
      list = selection_buf();
      CHECK(list->size == narrowed && list->list[menu->selection_ptr].entry_idx == filtered_source,
            "Back from a nested search restores its selected game");
   }
   for (term = 0; term < MENU_SEARCH_FILTER_MAX_TERMS && menu_entries_search_get_terms(); term++)
   {
      press_back();
      run_until_loaded();
   }
   CHECK(!menu_entries_search_get_terms(), "Back clears the group's search terms");
   list = selection_buf();
   CHECK(list->size == 600 && list->list[menu->selection_ptr].entry_idx == source,
         "leaving search restores the selected game inside its group");
   CHECK(press_ok_at(17), "open a non-first grouped game's actions");
   CHECK(menu->driver_data->rpl_entry_selection_ptr == source,
         "grouped game actions retain the source index after searching");
   press_back();
   run_until_loaded();
   CHECK(selection_buf()->size == 600 && menu->selection_ptr == 17,
         "Back from game actions restores its position in the group");
   press_back();
   run_until_loaded();
   CHECK(selection_buf()->size == 3 && menu->selection_ptr == 1,
         "Back from a group restores the non-first folder");
}

static void check_xmb_group_scroll_and_reload(const char *path)
{
   static const char *names[] = {"Zulu A", "Alpha A", "Mike A", "Zulu B", "Alpha B", "Mike B", "Foreign A", "Foreign B"};
   struct menu_state *menu = menu_state_get_ptr();
   bool scroll = menu->scroll.mode;
   struct menu_row_view entry;
   unsigned i;
   FILE *file = fopen(path, "wb");
   CHECK(file != NULL, "create grouped alphabet fixture");
   if (!file)
      return;
   fputs("{\"view_group_mode\":2,\"view_sort_mode\":2,\"items\":[", file);
   for (i = 0; i < ARRAY_SIZE(names); i++)
      fprintf(file, "%s{\"path\":\"/games/%u.rom\",\"label\":\"%s\",\"core_name\":\"Core %s\"}",
            i ? "," : "", i, names[i], i < 6 ? "One" : "Two");
   fputs("]}", file);
   fclose(file);
   playlist_free_cached();
   open_screen(DISPLAYLIST_PLAYLIST, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR, MSG_UNKNOWN, path);
   run_until_loaded();
   CHECK(select_and_press_ok("Core One"), "open alphabet group");
   run_until_loaded();
   CHECK(selection_buf()->size == 6 && string_is_equal(selected_title(), "Alpha A"),
         "ascending group contains only its own sorted games");
   menu->scroll.mode = MENU_SCROLL_START_LETTER;
   MENU_ENTRY_INITIALIZE(entry);
   menu_entry_action(&entry, menu->selection_ptr, MENU_ACTION_SCROLL_DOWN);
   CHECK(string_is_equal(selected_title(), "Mike A"), "ascending group jumps to the next letter");
   menu_entry_action(&entry, menu->selection_ptr, MENU_ACTION_SCROLL_DOWN);
   CHECK(string_is_equal(selected_title(), "Zulu A"), "ascending group reaches its last letter");
   menu_entry_action(&entry, menu->selection_ptr, MENU_ACTION_SCROLL_UP);
   CHECK(string_is_equal(selected_title(), "Mike A"), "alphabet jump back stays inside the group");
   CHECK(choose_playlist_view(false, PLAYLIST_VIEW_SORT_TITLE_DESCENDING), "reverse grouped alphabet");
   CHECK(string_is_equal(selected_title(), "Zulu B"), "descending group starts at Z");
   menu_entry_action(&entry, menu->selection_ptr, MENU_ACTION_SCROLL_DOWN);
   CHECK(string_is_equal(selected_title(), "Mike B"), "descending group follows its display alphabet");
   menu->scroll.mode = scroll;
   press_back();
   run_until_loaded();
   press_back();
   playlist_free_cached();
   open_screen(DISPLAYLIST_PLAYLIST, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR, MSG_UNKNOWN, path);
   run_until_loaded();
   CHECK(playlist_get_view_group_mode(playlist_get_cached()) == PLAYLIST_VIEW_GROUP_CORE
         && playlist_get_view_sort_mode(playlist_get_cached()) == PLAYLIST_VIEW_SORT_TITLE_DESCENDING,
         "group and sort preferences survive a fresh playlist load");
   CHECK(select_and_press_ok("Core One"), "reopen saved group");
   run_until_loaded();
   CHECK(selection_buf()->size == 6 && selection_buf()->list[0].entry_idx == 3,
         "reloaded group keeps descending display order and source identity");
   CHECK(search_for("Mike"), "search before leaving the current group");
   CHECK(selection_buf()->size == 2, "current group search is active");
   CHECK(choose_playlist_view(true, PLAYLIST_VIEW_GROUP_NONE), "All from a searched group");
   {
      menu_rows_t *stack = MENU_LIST_GET(menu->entries.list, 0);
      bool in_folder = string_is_equal(stack->list[stack->size - 1].label,
            MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_FOLDER_STR);
      CHECK(!in_folder && !menu_entries_search_get_terms() && selection_buf()->size == 8,
            "changing grouping leaves both the folder and its search scope");
      if (in_folder)
      {
         press_back();
         run_until_loaded();
      }
   }
   press_back();
   unlink(path);
}

static bool choose_xmb_layout(unsigned choice)
{
   menu_rows_t *list;
   menu_file_list_cbs_t *cbs;
   menu_action_ok_playlist_view_options(menu_state_get_ptr()->selection_ptr);
   run_frame();
   if (!select_and_press_ok("Edit Layout"))
      return false;
   run_frame();
   list = selection_buf();
   if (!list || list->size != XMB_PLAYLIST_LAYOUT_LAST || choice >= list->size)
      return false;
   CHECK(menu_state_get_ptr()->selection_ptr == config_get_ptr()->uints.xmb_playlist_layout,
         "Edit Layout opens on the current choice");
   cbs = (menu_file_list_cbs_t*)list->list[choice].actiondata;
   if (!cbs || !cbs->action_ok)
      return false;
   cbs->action_ok(list->list[choice].path, list->list[choice].label,
         list->list[choice].type, choice, list->list[choice].entry_idx);
   run_frame();
   run_until_loaded();
   return config_get_ptr()->uints.xmb_playlist_layout == choice;
}

static void lane_xmb_playlist_views(void)
{
   char path[640];
   FILE *file;
   unsigned i, mode;
   struct menu_state *menu_st = menu_state_get_ptr();
   const menu_ctx_driver_t *saved = menu_st->driver_ctx;
   menu_ctx_driver_t driver = *saved;
   bool alphabetical = config_get_ptr()->bools.playlist_sort_alphabetical;
   unsigned remember = config_get_ptr()->uints.menu_remember_selection;
   menu_rows_t *list;
   /* Keep the headless driver's rendering hooks, exercise XMB's shared
    * displaylists and ordinary menu actions. XMB geometry has its own fixture. */
   driver.ident = "xmb";
   /* RGUI's private remembered cursor must not override XMB's view. */
   config_get_ptr()->uints.menu_remember_selection = MENU_REMEMBER_SELECTION_OFF;
   menu_st->driver_ctx = &driver;
   config_get_ptr()->bools.playlist_sort_alphabetical = true;
   snprintf(path, sizeof(path), "%s/xmb_layout.lpl", fixture_dir);
   if (write_core_playlist(path, LABEL_DISPLAY_MODE_DEFAULT, "Second"))
   {
      unsigned original = config_get_ptr()->uints.xmb_playlist_layout;
      bool sublabels = config_get_ptr()->bools.playlist_show_sublabels;
      config_get_ptr()->bools.playlist_show_sublabels = true;
      open_screen(DISPLAYLIST_PLAYLIST, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR,
            MSG_UNKNOWN, path);
      run_until_loaded();
      for (mode = XMB_PLAYLIST_INLINE; mode < XMB_PLAYLIST_LAYOUT_LAST; mode++)
      {
         const char *caption;
         CHECK(choose_xmb_layout(mode), "apply XMB layout %u", mode);
         caption = title_for("/games/core/a.bin");
         CHECK(caption && string_is_equal(caption, mode == XMB_PLAYLIST_INLINE
                  ? "Title (USA)   |   Core" : "Title (USA)"), "layout %u title", mode);
         CHECK(config_get_ptr()->bools.playlist_show_sublabels,
               "XMB changes leave shared playlist settings alone");
      }
      CHECK(choose_xmb_layout(original), "restore XMB default");
      config_get_ptr()->bools.playlist_show_sublabels = sublabels;
      press_back();
      unlink(path);
   }
   snprintf(path, sizeof(path), "%s/xmb_views.lpl", fixture_dir);
   file = fopen(path, "wb");
   CHECK(file != NULL, "create mixed playlist");
   if (!file)
      goto done;
   fputs("{\"default_core_name\":\"Fallback Core\",\"items\":[", file);
   for (i = 0; i < 1800; i++)
      fprintf(file, "%s{\"path\":\"%s%u.rom\",\"label\":\"Game %04u\","
            "\"core_name\":\"%s\",\"db_name\":\"%s\"}", i ? "," : "",
            i % 3 == 0 ? "/games/one/set/" : i % 3 == 1 ? "/games/two/set/" : "single",
            i, 1800 - i, i % 3 == 0 ? "Core A" : i % 3 == 1 ? "Core B" : "DETECT",
            i % 3 == 0 ? "System A.lpl" : i % 3 == 1 ? "System B.lpl" : "");
   fputs("]}", file);
   fclose(file);
   open_screen(DISPLAYLIST_PLAYLIST, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR,
         MSG_UNKNOWN, path);
   run_until_loaded();
   playlist_set_view_sort_mode(playlist_get_cached(), PLAYLIST_VIEW_SORT_TITLE);
   menu_st->selection_ptr = 0;
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   run_frame();
   list = selection_buf();
   CHECK(menu_displaylist_staged_pending() && list->size < 1800,
         "sorted playlist exposes its first batch before staging completes");
   if (list->size && menu_displaylist_staged_pending())
   {
      size_t source = list->list[1].entry_idx;
      menu_st->selection_ptr = 1;
      run_until_loaded();
      list = selection_buf();
      CHECK(list->list[menu_st->selection_ptr].entry_idx == source,
            "staged title sorting retains a game selected below the first row");
   }
   CHECK(choose_playlist_view(false, PLAYLIST_VIEW_SORT_TITLE), "choose ascending");
   CHECK(menu_st->selection_ptr == 0, "ascending load stays at the completed list head");
   list = selection_buf();
   CHECK(list->size == 1800 && list->list[0].entry_idx == 1799,
         "ascending view preserves original source indices");
   CHECK(choose_playlist_view(false, PLAYLIST_VIEW_SORT_ORIGINAL), "choose playlist order");
   CHECK(selection_buf()->list[0].entry_idx == 0, "playlist order overrides global alphabetical preference");
   CHECK(choose_playlist_view(false, PLAYLIST_VIEW_SORT_DEFAULT), "choose existing default");
   CHECK(selection_buf()->list[0].entry_idx == 1799, "Default retains the existing alphabetical preference");
   CHECK(choose_playlist_view(false, PLAYLIST_VIEW_SORT_TITLE_DESCENDING), "choose descending");
   CHECK(selection_buf()->list[0].entry_idx == 0, "descending source identity");
   for (mode = PLAYLIST_VIEW_GROUP_SYSTEM; mode < PLAYLIST_VIEW_GROUP_LAST; mode++)
   {
      CHECK(choose_playlist_view(true, mode), "choose group mode %u", mode);
      list = selection_buf();
      CHECK(list->size == 3, "group mode %u has %u folders", mode, (unsigned)list->size);
      for (i = 0; i < list->size; i++)
         CHECK(list->list[i].type == FILE_TYPE_DIRECTORY, "group is a folder");
      CHECK(select_and_press_ok(mode == PLAYLIST_VIEW_GROUP_CORE ? "Fallback Core"
               : mode == PLAYLIST_VIEW_GROUP_SYSTEM ? "Unknown" : "No Content Folder"),
            "open missing-metadata group %u", mode);
      run_until_loaded();
      list = selection_buf();
      CHECK(list->size == 600, "missing-metadata group retains its entries");
      {
         menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
         CHECK(stack->list[stack->size - 1].type == FILE_TYPE_DIRECTORY,
               "group submenus retain the folder icon identity");
      }
      {
         char title[128] = {0};
         const char *expected = mode == PLAYLIST_VIEW_GROUP_CORE ? "Fallback Core"
               : mode == PLAYLIST_VIEW_GROUP_SYSTEM ? "Unknown" : "No Content Folder";
         menu_entries_get_title(title, sizeof(title));
         CHECK(string_is_equal(title, expected), "group title: '%s', expected '%s'", title, expected);
      }
      for (i = 0; i < list->size; i++)
         CHECK(list->list[i].entry_idx % 3 == 2, "missing-metadata group filter");
      press_back();
      run_until_loaded();
      check_xmb_group_navigation();
      if (mode == PLAYLIST_VIEW_GROUP_FOLDER)
      {
         CHECK(press_ok_on_match("/games/two/set", true), "open folder by full key");
         run_until_loaded();
         list = selection_buf();
         CHECK(list->size == 600, "folder includes only its 600 entries");
         for (i = 0; i < list->size; i++)
            CHECK(list->list[i].entry_idx % 3 == 1,
                  "same basename folders must not merge");
         CHECK(select_and_press_ok("Game"), "open grouped content actions");
         CHECK(menu_st->driver_data->rpl_entry_selection_ptr == 1,
               "grouped action targets original playlist index");
         list = selection_buf();
         CHECK(list->size > 3 && string_is_equal(list->list[0].label, MENU_ENUM_LABEL_RUN_STR)
               && menu_st->selection_ptr == 0
               && list->list[0].entry_idx == menu_st->driver_data->rpl_entry_selection_ptr
               && string_is_equal(list->list[list->size - 3].path, "Sort By")
               && string_is_equal(list->list[list->size - 2].path, "Group By")
               && string_is_equal(list->list[list->size - 1].path, "Edit Layout"),
               "game actions default to Run and keep view controls below content actions");
         press_back();
         run_until_loaded();
         CHECK(choose_playlist_view(false, PLAYLIST_VIEW_SORT_TITLE), "sort inside group");
         list = selection_buf();
         CHECK(list->size == 600 && list->list[0].entry_idx == 1798,
               "sorting keeps the current group filter");
         CHECK(choose_playlist_view(true, PLAYLIST_VIEW_GROUP_NONE), "All from inside group");
         CHECK(selection_buf()->size == 1800, "All returns to root flat playlist");
      }
   }
   press_back();
   open_screen(DISPLAYLIST_PLAYLIST, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR,
         MSG_UNKNOWN, path);
   run_until_loaded();
   list = selection_buf();
   CHECK(list->size == 1800 && list->list[0].entry_idx == 1799,
         "view preferences persist on reload");
   {
      const struct playlist_entry *entry;
      playlist_get_index(playlist_get_cached(), 0, &entry);
      CHECK(entry && string_is_equal(entry->label, "Game 1800"),
            "view changes never rewrite saved game order");
   }
   press_back();
   unlink(path);
   check_xmb_group_scroll_and_reload(path);
   CHECK(write_playlist(path, "/games/head", 1800), "create descending first-row fixture");
   playlist_free_cached();
   open_screen(DISPLAYLIST_PLAYLIST, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR, MSG_UNKNOWN, path);
   run_until_loaded();
   CHECK(choose_playlist_view(false, PLAYLIST_VIEW_SORT_TITLE_DESCENDING), "descending first-row choice");
   list = selection_buf();
   CHECK(menu_st->selection_ptr == 0 && list->size == 1800,
         "Z-A stays at the first row when the full list replaces its preview");
   for (i = 0; i < list->size; i++)
      CHECK(list->list[i].entry_idx == 1799 - i, "Z-A contains every source entry exactly once");
   press_back();
   open_screen(DISPLAYLIST_PLAYLIST, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR, MSG_UNKNOWN, path);
   run_until_loaded();
   CHECK(menu_st->selection_ptr == 0 && selection_buf()->list[0].entry_idx == 1799,
         "a saved Z-A view opens at its actual first entry");
   press_back();
   unlink(path);
   file = fopen(path, "wb");
   CHECK(file != NULL, "create many-folder fixture");
   if (file)
   {
      fputs("{\"view_group_mode\":3,\"items\":[", file);
      for (i = 0; i < 130; i++)
         fprintf(file, "%s{\"path\":\"/games/%u/set/game.rom\",\"label\":\"Game\"}",
               i ? "," : "", i);
      fputs("]}", file);
      fclose(file);
      playlist_free_cached();
      open_screen(DISPLAYLIST_PLAYLIST, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR, MSG_UNKNOWN, path);
      run_until_loaded();
      list = selection_buf();
      CHECK(list->size == 130, "growing group index retains distinct full folder keys");
      for (i = 0; i < list->size; i++)
         CHECK(list->list[i].type == FILE_TYPE_DIRECTORY && list->list[i].entry_idx == i,
               "rehashing keeps every group's original entry");
      press_back();
   }
   unlink(path);
   file = fopen(path, "wb");
   CHECK(file != NULL, "create empty playlist");
   if (file)
   {
      fputs("{\"items\":[]}", file);
      fclose(file);
      playlist_free_cached();
      open_screen(DISPLAYLIST_PLAYLIST, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR, MSG_UNKNOWN, path);
      run_until_loaded();
      CHECK(choose_playlist_view(true, PLAYLIST_VIEW_GROUP_SYSTEM), "empty playlist Group By");
      CHECK(choose_playlist_view(false, PLAYLIST_VIEW_SORT_ORIGINAL), "empty playlist Sort By");
      CHECK(playlist_size(playlist_get_cached()) == 0, "view preferences never create content entries");
      press_back();
   }
   unlink(path);
   lane_xmb_builtin_view(DISPLAYLIST_HISTORY, MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR,
         MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY, config_get_ptr()->paths.path_content_history,
         false, "history");
   lane_xmb_builtin_view(DISPLAYLIST_FAVORITES, MENU_ENUM_LABEL_DEFERRED_FAVORITES_LIST_STR,
         MSG_UNKNOWN, config_get_ptr()->paths.path_content_favorites, true, "favorites");
done:
   menu_st->driver_ctx = saved;
   config_get_ptr()->bools.playlist_sort_alphabetical = alphabetical;
   config_get_ptr()->uints.menu_remember_selection = remember;
}

int main(int argc, char *argv[])
{
   static char cfg_path[640];
   char *rarch_argv[8];
   int rarch_argc = 0;


   if (!sample_fixture_make(fixture_dir, sizeof(fixture_dir), "menu_nav"))
      return 1;

   snprintf(path_n64, sizeof(path_n64), "%s/n64.lpl", fixture_dir);
   snprintf(path_nes, sizeof(path_nes), "%s/nes.lpl", fixture_dir);
   snprintf(path_based, sizeof(path_based), "%s/based.lpl", fixture_dir);
   snprintf(path_lvw, sizeof(path_lvw), "%s/Metroidvania.lvw", fixture_dir);
   /* where the frontend keeps the history under this playlist
    * directory: read once at startup */
   snprintf(path_hist, sizeof(path_hist), "%s/builtin", fixture_dir);
   path_mkdir(path_hist);
   snprintf(path_hist, sizeof(path_hist), "%s/builtin/content_history.lpl",
         fixture_dir);
   if (   !write_playlist(path_n64, "/games/n64", 1500)
       || !write_playlist(path_nes, "/games/nes", 1500)
       || !write_playlist_with_base(path_based, "/games/based", 1500)
       || !write_view(path_lvw)
       || !write_playlist(path_hist, "/games/hist", 5))
      return 1;


   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--menu";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;

   /* The prelude rarch_main() runs before main_init.  Skipping any
    * of it is a null dereference deep inside init, so the harness
    * performs the same sequence rather than a guess at it. */
   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   {
      /* Headless: main_init reloads configuration, so the null
       * drivers have to come from a config file rather than from
       * settings poked in beforehand.  They are what make the real
       * frontend runnable without a display; everything above them -
       * config, the menu, the displaylists - is shipping code. */
      FILE *cfg;
      snprintf(cfg_path, sizeof(cfg_path), "%s/harness.cfg",
            fixture_dir);
      if ((cfg = fopen(cfg_path, "wb")))
      {
         fprintf(cfg, "video_driver = \"null\"\n");
         fprintf(cfg, "audio_driver = \"null\"\n");
         fprintf(cfg, "input_driver = \"null\"\n");
         fprintf(cfg, "input_joypad_driver = \"null\"\n");
         fprintf(cfg, "menu_driver = \"rgui\"\n");
         fprintf(cfg, "video_threaded = \"false\"\n");
         fprintf(cfg, "playlist_directory = \"%s\"\n", fixture_dir);
         fclose(cfg);
      }
   }



   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }


   if (!selection_buf())
   {
      fprintf(stderr, "FAIL: the menu came up without an entry list\n");
      return 1;
   }

   /* Only now: everything above ran on ordinary I/O. */
   saf_vfs_install();

   if (argc > 1 && string_is_equal(argv[1], "--horizontal-cold"))
   {
      lane_horizontal_cold_playlist();
      goto finished;
   }

   if (argc > 1 && string_is_equal(argv[1], "--xmb-views"))
   {
      lane_xmb_playlist_views();
      goto finished;
   }
   lane_never_empty();
   lane_entry_past_end();
   lane_frames_alone_finish_the_read();
   lane_switch_shows_requested();
   lane_based_playlist_loads_once();
   lane_saved_view_opens_explore();
   lane_many_playlists_keep_history();
   lane_restored_selection_clamped();
   lane_restored_selection_kept_through_load();
   lane_search_cancel_restores_selection(MENU_REMEMBER_SELECTION_OFF);
   lane_search_cancel_restores_selection(MENU_REMEMBER_SELECTION_ALWAYS);
   lane_inline_core_name();
   lane_temporary_playlist_sort();
   lane_staged_title_order();
   lane_info_entry_without_path();
   lane_xmb_playlist_views();
   lane_horizontal_cold_playlist();

finished:
   CHECK(saf_read_calls > 0,
         "the short-read VFS was never used - this run did not "
         "exercise the Android timing it exists for");

   sample_fixture_remove(fixture_dir);

   if (failures)
   {
      fprintf(stderr, "FAIL menu_playlist_nav_test: %u failures\n",
            failures);
      return 1;
   }
   fprintf(stderr, "PASS menu_playlist_nav_test (%u short reads)\n",
         saf_read_calls);
   return 0;
}
