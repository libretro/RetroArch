/* Menu network settings harness.
 *
 * Links the shipping RetroArch objects (see build.sh) with only main()
 * replaced, brings the menu up headless, and checks that the SMB and
 * NFS client settings screens are reachable the way a user reaches
 * them: their entries sit under Settings > Network and not in the
 * Quick Menu, the label their deferred lists are pushed with resolves
 * to a real identifier (a label missing from msg_hash_lbl.h resolves
 * to "null", and the push then finds no list: the screen came up as
 * an empty "null" browser, which is the field report), and opening
 * each screen yields its rows. With Cloud Sync on the SMB or NFS
 * driver, the entry that opens the share settings it uses is in the
 * Cloud Sync screen too, under that driver only, and does what the
 * Network one does. Minimum Audio Latency is reachable from Settings >
 * Latency, and picking from its list sets the value picked.
 * Settings > Camera has its rows, and its Preview runs the camera
 * only while it is selected and shown. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <utime.h>
#include <retro_timers.h>
#include <retro_atomic.h>
#include <file/file_path.h>

#include <boolean.h>
#include "../../../menu/menu_rows.h"
#include <lists/dir_list.h>
#include <string/stdstring.h>
#include <time/rtime.h>
#include <file/config_file.h>

#include "../../../msg_hash.h"
#include "../../../msg_hash_lbl_str.h"
#include "../../../menu/menu_defines.h"
#include "../../../menu/menu_driver.h"
#include "../../../menu/menu_entries.h"
#include "../../../menu/menu_dirwalk.h"
#include "../../../menu/menu_cbs.h"
#if defined(HAVE_SMBCLIENT) && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
#define PREVIEW_FIXTURE_COUNT 8192
#include "../dirwalk/preview_fixture.h"
#endif
#include "../../../menu/menu_displaylist.h"
#include "../../../configuration.h"
#include "../../../playlist.h"
#include "../../../retroarch.h"
#include "../../../config.def.h"
#include "../../../gfx/gfx_display.h"
#include "../../../gfx/gfx_animation.h"
#include "../../../menu/menu_setting.h"
#include "../../../menu/menu_entries.h"
#include "../../../frontend/frontend_driver.h"
#include "../../../input/input_driver.h"
#include "../../../camera/camera_driver.h"
#include "../../../gfx/gfx_thumbnail.h"
#include "../../../gfx/video_driver.h"

static unsigned failures;
static FILE *test_output;
#define TEST_OUTPUT (test_output ? test_output : stderr)
#define CHECK(cond, what) do { if (cond) fprintf(TEST_OUTPUT, "ok:   %s\n", what); \
   else { fprintf(TEST_OUTPUT, "FAIL: %s\n", what); failures++; } } while (0)

static menu_rows_t *selection_buf(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   return menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
}

/* Build displaylist @type into the selection buffer, the way opening
 * that screen does; @label is what the stack entry carries. */
static size_t open_list(enum menu_displaylist_ctl_state type,
      const char *label, enum msg_hash_enums enum_idx)
{
   menu_displaylist_info_t info;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf           = selection_buf();
   menu_rows_t *menu_stack    = MENU_LIST_GET(menu_st->entries.list, 0);
   settings_t *settings       = config_get_ptr();

   if (!buf || !menu_stack)
      return 0;
   menu_entries_clear(buf);
   menu_entries_append(menu_stack, "", label, enum_idx,
         MENU_SETTING_ACTION, 0, 0, NULL);
   menu_displaylist_info_init(&info);
   info.list          = buf;
   info.path          = strdup("");
   info.label         = strdup(label);
   info.enum_idx      = enum_idx;
   info.type          = MENU_SETTING_ACTION;
   info.directory_ptr = 0;
   menu_displaylist_ctl(type, &info, settings);
   menu_displaylist_process(&info);
   menu_displaylist_info_free(&info);
   return buf->size;
}

static bool list_has_label(const char *label)
{
   menu_rows_t *buf = selection_buf();
   size_t i;
   for (i = 0; buf && i < buf->size; i++)
      if (string_is_equal(buf->list[i].label, label))
         return true;
   return false;
}

static menu_file_list_cbs_t *entry_cbs(const char *label)
{
   menu_rows_t *buf = selection_buf();
   size_t i;
   for (i = 0; buf && i < buf->size; i++)
      if (string_is_equal(buf->list[i].label, label))
         return (menu_file_list_cbs_t*)buf->list[i].actiondata;
   return NULL;
}

#ifdef HAVE_SMBCLIENT
static void smb_parent_navigation(const char *server_path)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
   menu_rows_t *buf = selection_buf();
   menu_file_list_cbs_t *cbs;
   const char *parent = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PARENT_DIRECTORY);
   menu_entries_append(stack, server_path, MENU_ENUM_LABEL_FAVORITES_STR,
         MENU_ENUM_LABEL_FAVORITES, FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_clear(buf);
   menu_entries_append(buf, parent, server_path, MENU_ENUM_LABEL_PARENT_DIRECTORY,
         FILE_TYPE_PARENT_DIRECTORY, 0, 0, NULL);
   menu_st->selection_ptr = 0;
   cbs = (menu_file_list_cbs_t*)buf->list[0].actiondata;
   CHECK(cbs && cbs->action_ok, "SMB Parent Directory has the real OK callback");
   if (cbs && cbs->action_ok)
      cbs->action_ok(parent, server_path, FILE_TYPE_PARENT_DIRECTORY, 0, 0);
   CHECK(stack->size && string_is_equal(stack->list[stack->size - 1].path, "smb://"),
         "SMB server Parent Directory returns to discovery, not local drives");
   menu_dirwalk_cancel();
}
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
static const menu_ctx_driver_t *rows_test_driver;
static unsigned rows_test_inserts;
static bool rows_test_parent_first;
static size_t rows_test_initial_capacity;
static struct menu_row *rows_test_items;

static void rows_test_insert(void *userdata, menu_rows_t *list,
      const char *path, const char *fullpath, const char *label,
      size_t idx, unsigned type)
{
   if (type == FILE_TYPE_PARENT_DIRECTORY)
      rows_test_parent_first = !idx && list->size == 1;
   if (!rows_test_initial_capacity)
      rows_test_initial_capacity = list->capacity;
   rows_test_inserts++;
   rows_test_items = list->list;
   if (rows_test_driver->list_insert)
      rows_test_driver->list_insert(userdata, list, path, fullpath, label, idx, type);
}

static void smb_cache_tick(enum menu_action action)
{
   menu_driver_iterate(menu_state_get_ptr(), disp_get_ptr(), anim_get_ptr(),
         config_get_ptr(), action, cpu_features_get_time_usec());
}

static bool smb_cache_finish_refresh(void)
{
   unsigned n;
   smb_cache_tick(MENU_ACTION_NOOP);
   if (!task_queue_wait_timeout(NULL, NULL, 5000000))
      return false;
   for (n = 0; n < PREVIEW_FIXTURE_COUNT + 32; n++)
   {
      smb_cache_tick(MENU_ACTION_NOOP);
      if (!menu_dirwalk_pending() && !menu_displaylist_filebrowser_pending())
         return true;
   }
   return false;
}

static bool smb_cache_has(const char *name)
{
   menu_rows_t *list = selection_buf();
   size_t i;
   for (i = 0; list && i < list->size; i++)
      if (string_is_equal(list->list[i].path, name))
         return true;
   return false;
}

static void smb_cache_pause_next(void)
{
   retro_atomic_store_release_int(&preview_fixture_blocked, 0);
   retro_atomic_store_release_int(&preview_fixture_release, 0);
   preview_fixture_pause_open = true;
}

/* kind: 0 cached Back + changed listing; 1 credentials; 2 extension
 * display; 3 failed refresh; 4 hidden-file filter; 5 credentials mid-refresh;
 * 6 image viewer disabled before Back. */
static void smb_cached_back(unsigned kind)
{
   settings_t *settings = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   bool threaded = task_queue_is_threaded();
   bool filter = settings->bools.menu_navigation_browser_filter_supported_extensions_enable;
   bool hidden = settings->bools.show_hidden_files;
   unsigned extension = settings->uints.menu_file_browser_extension_display;
   char *username = strdup(settings->arrays.smb_client_username);
   menu_rows_t *list;
   size_t i, selected = 0;
   const char *folder = kind == 0 ? "z_0255.rom" : "z_0128.rom";
   bool images = settings->bools.multimedia_builtin_imageviewer_enable;
   bool hit = kind == 0 || kind == 3 || kind == 5;
   menu_displaylist_filebrowser_deinit();
   menu_dirwalk_cancel();
   if (!task_queue_wait_timeout(NULL, NULL, 5000000) || !username)
   {
      CHECK(false, "cached Back fixture initialized");
      free(username);
      return;
   }
   if (!threaded) task_queue_set_threaded();
   if (!preview_fixture_start())
   {
      CHECK(false, "cached Back directory initialized");
      goto restore;
   }
   preview_fixture_nested = true;
   settings->bools.multimedia_builtin_imageviewer_enable = true;
   strlcpy(settings->arrays.smb_client_server_address, "preview.test",
         sizeof(settings->arrays.smb_client_server_address));
   settings->arrays.smb_client_share[0] = '\0';
   settings->bools.menu_navigation_browser_filter_supported_extensions_enable = false;
   retroarch_smb_init();
   if (generic_action_ok_displaylist_push(NULL, PREVIEW_FIXTURE_PATH,
            MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
            ACTION_OK_DL_CONTENT_LIST) != 0)
   {
      CHECK(false, "cached Back parent pushed");
      goto finish;
   }
   smb_cache_tick(MENU_ACTION_NOOP);
   if (!preview_fixture_wait(&preview_fixture_blocked))
   {
      CHECK(false, "cached Back parent opened");
      goto finish;
   }
   preview_fixture_resume();
   if (!smb_cache_finish_refresh())
   {
      CHECK(false, "cached Back parent finished");
      goto finish;
   }
   list = selection_buf();
   for (i = 0; list && i < list->size; i++)
      if (string_is_equal(list->list[i].path, folder))
         selected = i;
   CHECK(selected > MENU_FILEBROWSER_CACHE_WINDOW,
         "cached Back fixture selects a folder beyond the first window");
   if (!selected) goto finish;
   {
      char snapshot_path_text[NAME_MAX_LENGTH];
      char snapshot_value_text[NAME_MAX_LENGTH];
      struct menu_row_view snapshot;
      char draw_path_text[NAME_MAX_LENGTH];
      char draw_value_text[NAME_MAX_LENGTH];
      struct menu_row_view draw;
      char snapshot_text[MENU_LABEL_MAX_LENGTH], draw_text[MENU_LABEL_MAX_LENGTH];
      const char *view;
      MENU_ENTRY_INITIALIZE(snapshot);
      snapshot.path_buffer = snapshot_path_text;
      snapshot.value_buffer = snapshot_value_text;
      MENU_ENTRY_INITIALIZE(draw);
      draw.path_buffer = draw_path_text;
      draw.value_buffer = draw_value_text;
      snapshot.rich_label = snapshot_text;
      draw.rich_label = draw_text;
      snapshot.flags = draw.flags = MENU_ENTRY_FLAG_PATH_ENABLED
            | MENU_ENTRY_FLAG_VALUE_ENABLED;
      menu_entry_get(&snapshot, 0, selected, list, true);
      view = menu_entry_get_draw(&draw, selected, list);
      CHECK(list->list[selected].type == FILE_TYPE_DIRECTORY
            && string_is_equal(view, snapshot.path)
            && string_is_equal(draw.value, "(DIR)")
            && string_is_equal(snapshot.value, draw.value)
            && snapshot.spacing == draw.spacing,
            "folder redraw preserves the snapshot name, badge and width");
#if !TARGET_OS_IPHONE
      CHECK(view == list->list[selected].path && !draw.path[0],
            "folder redraw borrows the path before entering the child");
#endif
      MENU_ENTRY_INITIALIZE(draw);
      draw.value_buffer = draw_value_text;
      draw.flags = snapshot.flags;
      view = menu_entry_get_draw(&draw, 0, list);
      CHECK(list->list[0].type == FILE_TYPE_PARENT_DIRECTORY
            && view == list->list[0].path && !draw.path[0] && !draw.value[0],
            "parent redraw borrows its label without a folder badge");
   }
   menu_st->selection_ptr = selected;
   /* Invoke the actual directory callback: headless GLUI has no drawn
    * onscreen range and deliberately suppresses OK on offscreen rows. */
   {
      struct menu_row *item = &list->list[selected];
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)item->actiondata;
      if (cbs && cbs->action_ok)
         cbs->action_ok(item->path, item->label, item->type, selected, item->entry_idx);
   }
   if (!smb_cache_finish_refresh())
   {
      CHECK(false, "cached Back child finished");
      goto finish;
   }
   CHECK(smb_cache_has("child_0000.rom"), "cached Back enters the selected folder");
   if (kind == 1)
   {
      strlcpy(settings->arrays.smb_client_username, "changed-cache-user",
            sizeof(settings->arrays.smb_client_username));
      retroarch_smb_init();
   }
   if (kind == 2)
      settings->uints.menu_file_browser_extension_display = extension
         == MENU_FILE_BROWSER_EXTENSION_DISPLAY_ALWAYS
         ? MENU_FILE_BROWSER_EXTENSION_DISPLAY_NEVER : MENU_FILE_BROWSER_EXTENSION_DISPLAY_ALWAYS;
   if (kind == 4)
      settings->bools.show_hidden_files = !hidden;
   if (kind == 6)
      settings->bools.multimedia_builtin_imageviewer_enable = false;
   smb_cache_pause_next();
   preview_fixture_fail_open = kind == 3;
   preview_fixture_changed = true;
   smb_cache_tick(MENU_ACTION_CANCEL);
   smb_cache_tick(MENU_ACTION_NOOP);
   if (!preview_fixture_wait(&preview_fixture_blocked))
   {
      CHECK(false, "cached Back refresh is paused before opendir returns");
      goto finish;
   }
   list = selection_buf();
   CHECK(hit ? smb_cache_has(folder) : !smb_cache_has(folder),
         "cached Back restores compatible data and rejects changed settings");
   if (hit)
      CHECK(list && list->size <= MENU_FILEBROWSER_CACHE_WINDOW + 2
            && menu_st->selection_ptr < list->size
            && string_is_equal(list->list[menu_st->selection_ptr].path, folder),
            "cached Back restores the selected filename in a bounded window without network results");
   if (hit && list && menu_st->selection_ptr < list->size)
   {
      char draw_path_text[NAME_MAX_LENGTH];
      char draw_value_text[NAME_MAX_LENGTH];
      struct menu_row_view draw;
      const char *view;
      MENU_ENTRY_INITIALIZE(draw);
      draw.path_buffer = draw_path_text;
      draw.value_buffer = draw_value_text;
      draw.flags = MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_VALUE_ENABLED;
      view = menu_entry_get_draw(&draw, menu_st->selection_ptr, list);
      CHECK(menu_string_store_has(list->strings, list->list[menu_st->selection_ptr].path),
            "cached Back keeps the restored name in the preview string store");
      CHECK(list->browser_preview && !list->browser_sortable
            && string_is_equal(view, folder) && string_is_equal(draw.value, "(DIR)"),
            "cached folder preview keeps its badge while sorting is disabled");
#if !TARGET_OS_IPHONE
      CHECK(view == list->list[menu_st->selection_ptr].path && !draw.path[0],
            "cached Back draws the folder directly from the preview row");
#endif
   }
   if (kind == 0 && list)
   {
      bool image = false;
      for (i = 0; i < list->size; i++)
         if (string_is_equal(list->list[i].path, "a_0000.PnG"))
         {
            menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list->list[i].actiondata;
            image = list->list[i].type == FILE_TYPE_IMAGEVIEWER && cbs
                  && cbs->enum_idx == MENU_ENUM_LABEL_FILE_BROWSER_IMAGE_OPEN_WITH_VIEWER;
         }
      CHECK(image, "cached Back restores the image viewer action beside the last folder");
   }
   if (kind == 5)
   {
      strlcpy(settings->arrays.smb_client_username, "changed-while-refreshing",
            sizeof(settings->arrays.smb_client_username));
      retroarch_smb_init();
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE;
      smb_cache_tick(MENU_ACTION_NOOP);
      CHECK(!smb_cache_has(folder),
            "changing credentials during refresh drops the old cached view and restarts the walk");
   }
   preview_fixture_resume();
   CHECK(smb_cache_finish_refresh(), "cached Back background refresh finishes");
   if (kind == 3)
      CHECK(smb_cache_has(folder)
            && smb_cache_has(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DIRECTORY_NOT_FOUND))
            && !menu_displaylist_filebrowser_pending(),
            "a failed refresh keeps cached entries and ends the loading state");
   else
   {
      CHECK(smb_cache_has("fresh.rom"), "background refresh replaces cached data with the new listing");
      if (hit && kind != 5)
         CHECK(menu_st->selection_ptr < selection_buf()->size
               && string_is_equal(selection_buf()->list[menu_st->selection_ptr].path, folder),
               "fresh results preserve the cached selection after row indices change");
   }
finish:
   preview_fixture_resume();
   menu_dirwalk_cancel();
   CHECK(preview_fixture_finish(), "cached Back fixture closed");
   menu_displaylist_filebrowser_deinit();
   settings->arrays.smb_client_server_address[0] = '\0';
restore:
   if (username)
      strlcpy(settings->arrays.smb_client_username, username,
            sizeof(settings->arrays.smb_client_username));
   free(username);
   settings->uints.menu_file_browser_extension_display = extension;
   settings->bools.multimedia_builtin_imageviewer_enable = images;
   settings->bools.show_hidden_files = hidden;
   settings->bools.menu_navigation_browser_filter_supported_extensions_enable = filter;
   retroarch_smb_init();
   if (!threaded) task_queue_unset_threaded();
}

static void smb_cache_eviction(void)
{
   settings_t *settings = config_get_ptr();
   bool threaded = task_queue_is_threaded();
   bool filter = settings->bools.menu_navigation_browser_filter_supported_extensions_enable;
   char path[128];
   unsigned i;
   menu_displaylist_filebrowser_deinit();
   menu_dirwalk_cancel();
   if (!task_queue_wait_timeout(NULL, NULL, 5000000)) return;
   if (!threaded) task_queue_set_threaded();
   if (!preview_fixture_start()) goto restore;
   preview_fixture_nested = true;
   strlcpy(settings->arrays.smb_client_server_address, "preview.test",
         sizeof(settings->arrays.smb_client_server_address));
   settings->arrays.smb_client_share[0] = '\0';
   settings->bools.menu_navigation_browser_filter_supported_extensions_enable = false;
   retroarch_smb_init();
   for (i = 0; i < MENU_FILEBROWSER_CACHE_FOLDERS + 2; i++)
   {
      snprintf(path, sizeof(path), PREVIEW_FIXTURE_PATH "/d%u", i);
      if (generic_action_ok_displaylist_push(NULL, path, MENU_ENUM_LABEL_FAVORITES_STR,
               FILE_TYPE_DIRECTORY, 0, 0, ACTION_OK_DL_CONTENT_LIST) != 0
            || !smb_cache_finish_refresh())
      {
         CHECK(false, "cache eviction fixture folder opens");
         goto finish;
      }
   }
   for (i = 0; i < 2; i++)
   {
      smb_cache_pause_next();
      snprintf(path, sizeof(path), PREVIEW_FIXTURE_PATH "/d%u",
            i ? 0 : MENU_FILEBROWSER_CACHE_FOLDERS);
      generic_action_ok_displaylist_push(NULL, path, MENU_ENUM_LABEL_FAVORITES_STR,
            FILE_TYPE_DIRECTORY, 0, 0, ACTION_OK_DL_CONTENT_LIST);
      smb_cache_tick(MENU_ACTION_NOOP);
      if (!preview_fixture_wait(&preview_fixture_blocked))
      {
         CHECK(false, "cache eviction refresh paused");
         goto finish;
      }
      CHECK(i ? !smb_cache_has("child_0000.rom") : smb_cache_has("child_0000.rom"),
            "folder cache retains recent windows and evicts the oldest window");
      preview_fixture_resume();
      if (!smb_cache_finish_refresh()) goto finish;
   }
finish:
   preview_fixture_resume();
   menu_dirwalk_cancel();
   CHECK(preview_fixture_finish(), "cache eviction fixture closed");
   menu_displaylist_filebrowser_deinit();
   settings->arrays.smb_client_server_address[0] = '\0';
restore:
   settings->bools.menu_navigation_browser_filter_supported_extensions_enable = filter;
   retroarch_smb_init();
   if (!threaded) task_queue_unset_threaded();
}

static void smb_cache_suite(void)
{
   unsigned kind;
   for (kind = 0; kind < 7; kind++)
      smb_cached_back(kind);
   smb_cache_eviction();
}

static void smb_progressive_browser(enum menu_action completion_action,
      unsigned extension_mode, bool cancel_build, const char *search)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings = config_get_ptr();
   bool narrow = search && string_is_equal(search, "z_001");
   bool sparse = search && string_is_equal(search, "_001");
   bool overflow = search && string_is_equal(search, "_00");
   bool staged = !narrow && !sparse && !overflow;
   size_t preview_size = overflow ? 102 : (narrow || sparse) ? 12 : 258;
   size_t final_size = overflow ? 103 : sparse ? 13 : narrow ? 11
         : PREVIEW_FIXTURE_COUNT + 1 - (search ? 3 : 0); /* README, LICENSE and .bin */
   menu_rows_t *buf;
   bool threaded = task_queue_is_threaded();
   bool filter_extensions = settings->bools.menu_navigation_browser_filter_supported_extensions_enable;
   size_t index, old_index = 0, prior_capacity;
   uintptr_t preview_member = 0;
   unsigned frames, max_inserts = 0;
   unsigned old_extension_mode = settings->uints.menu_file_browser_extension_display;
   menu_ctx_driver_t *driver = NULL;
   bool selected = false;
   menu_displaylist_filebrowser_deinit();
   menu_dirwalk_cancel();
   if (!task_queue_wait_timeout(NULL, NULL, 5000000))
   {
      CHECK(false, "previous tasks drained before preview fixture");
      return;
   }
   if (!threaded) task_queue_set_threaded();
   if (!preview_fixture_start())
   {
      CHECK(false, "progressive SMB fixture initialized");
      goto restore;
   }
   preview_fixture_duplicate_names = true;
   preview_fixture_case_pair = extension_mode == MENU_FILE_BROWSER_EXTENSION_DISPLAY_ALWAYS;
   settings->uints.menu_file_browser_extension_display = extension_mode;
   strlcpy(settings->arrays.smb_client_server_address, "preview.test",
         sizeof(settings->arrays.smb_client_server_address));
   settings->arrays.smb_client_share[0] = '\0';
   retroarch_smb_init();
   settings->bools.menu_navigation_browser_filter_supported_extensions_enable = false;
   if (generic_action_ok_displaylist_push(NULL, PREVIEW_FIXTURE_PATH,
            MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
            ACTION_OK_DL_CONTENT_LIST) != 0)
   {
      CHECK(false, "progressive SMB browser opened");
      goto finish;
   }
   prior_capacity = selection_buf()->capacity;
   if (search)
   {
      menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)stack->list[stack->size - 1].actiondata;
      cbs->data.search = (menu_search_terms_t*)calloc(1, sizeof(*cbs->data.search));
      if (!cbs->data.search)
         goto finish;
      cbs->data.search->size = 1;
      menu_search_set_term(cbs->data.search, 0, search);
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE;
   }
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
         MENU_ACTION_NOOP, cpu_features_get_time_usec());
   if (!preview_fixture_wait(&preview_fixture_blocked))
   {
      CHECK(false, "SMB worker reached the paused directory page");
      goto finish;
   }
   driver = (menu_ctx_driver_t*)malloc(sizeof(*driver));
   CHECK(driver != NULL, "row construction observer allocated");
   if (!driver)
      goto finish;
   rows_test_driver = menu_st->driver_ctx;
   *driver = *rows_test_driver;
   driver->list_insert = rows_test_insert;
   menu_st->driver_ctx = driver;
   rows_test_parent_first = false;
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
         MENU_ACTION_NOOP, cpu_features_get_time_usec());
   buf = selection_buf();
   if (search && string_is_equal(search, "zzz"))
   {
      CHECK(buf && buf->size == 2 && menu_dirwalk_preview_active(),
            "empty filtered preview contains only parent and status");
      goto finish;
   }
   if (!search)
      CHECK(buf && buf->capacity == MAX(prior_capacity, preview_size),
            "unfiltered preview reserves the parent and status without geometric growth");
   {
      size_t pooled = 0;
      for (index = 0; buf && index < buf->size; index++)
         if (buf->list[index].type == FILE_TYPE_PLAIN
               && menu_string_store_has(buf->strings, buf->list[index].path))
            pooled++;
      CHECK(pooled == preview_size - 2,
            "worker-filtered previews pool every matching filename");
   }
   CHECK(rows_test_parent_first && buf && buf->size
         && buf->list[0].type == FILE_TYPE_PARENT_DIRECTORY,
         "preview inserts the parent before matching files and loading status");
   CHECK(buf && buf->size == preview_size && menu_dirwalk_preview_active(),
         "SMB browser displays matching preview rows before enumeration finishes");
   for (index = 0; buf && index < buf->size; index++)
      if (string_is_equal(buf->list[index].path, "z_0017.rom"))
      {
         preview_member = (uintptr_t)buf->list[index].path;
         menu_st->selection_ptr = old_index = index;
         selected = true;
         break;
      }
   CHECK(selected, "an initial SMB result can be selected");
   if (selected)
   {
      char draw_path_text[NAME_MAX_LENGTH];
      char draw_value_text[NAME_MAX_LENGTH];
      struct menu_row_view draw;
      const char *view;
      MENU_ENTRY_INITIALIZE(draw);
      draw.path_buffer = draw_path_text;
      draw.value_buffer = draw_value_text;
      draw.flags = MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_VALUE_ENABLED;
      view = menu_entry_get_draw(&draw, old_index, buf);
      CHECK(buf->browser_preview && !buf->browser_sortable
            && view == buf->list[old_index].path && !draw.path[0]
            && string_is_equal(draw.value, "(FILE)"),
            "loading preview lends the file path without enabling sorting");
   }
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE;
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
         MENU_ACTION_NOOP, cpu_features_get_time_usec());
   buf = selection_buf();
   CHECK(buf && buf->size == preview_size && menu_st->selection_ptr < buf->size
         && string_is_equal(buf->list[menu_st->selection_ptr].path, "z_0017.rom"),
         "SMB preview stays visible and selected across another refresh");
   if (completion_action == MENU_ACTION_DOWN)
   {
      /* Refresh on the same tick as a move: the action snapshot still
       * names the previous row. Restore the newly selected file. */
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE;
      menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
            MENU_ACTION_DOWN, cpu_features_get_time_usec());
      buf = selection_buf();
      CHECK(buf && menu_st->selection_ptr < buf->size
            && string_is_equal(buf->list[menu_st->selection_ptr].path, "z_0018.rom"),
            "preview refresh follows input past the action snapshot");
      menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
            MENU_ACTION_UP, cpu_features_get_time_usec());
   }
   preview_fixture_resume();
   if (!task_queue_wait_timeout(NULL, NULL, 5000000))
   {
      CHECK(false, "SMB directory enumeration finished");
      goto finish;
   }
   rows_test_parent_first = false;
   rows_test_initial_capacity = 0;
   rows_test_inserts = 0;
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
         completion_action, cpu_features_get_time_usec());
   max_inserts = rows_test_inserts;
   buf = selection_buf();
   if (staged)
      CHECK(buf && buf->size == preview_size && menu_displaylist_filebrowser_busy(),
            "completed SMB traversal starts row construction while retaining the preview");
   else
      CHECK(buf && buf->size == final_size && !menu_displaylist_filebrowser_busy(),
            "small worker-filtered results replace the preview immediately");
   if (cancel_build)
   {
      menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
      menu_rows_pop(stack, NULL);
      menu_displaylist_filebrowser_poll();
      CHECK(!menu_displaylist_filebrowser_pending(),
            "leaving the SMB folder cancels unfinished row construction");
      goto finish;
   }
   for (frames = 0; frames < PREVIEW_FIXTURE_COUNT + 16
         && menu_displaylist_filebrowser_pending(); frames++)
   {
      rows_test_inserts = 0;
      /* An unrelated refresh must not restart the network walk or discard
       * the selected preview while the completed menu is being built. */
      if (frames == 1)
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE;
      menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
            MENU_ACTION_NOOP, cpu_features_get_time_usec());
      if (rows_test_inserts > max_inserts)
         max_inserts = rows_test_inserts;
   }
   CHECK(max_inserts <= MENU_FILEBROWSER_ROW_FRAME_MAX + 1
         && (staged ? frames > 1 : frames == 0),
         "SMB row construction yields between bounded batches");
   buf = selection_buf();
   CHECK(buf && buf->size > 1
         && menu_string_store_has(buf->strings, buf->list[1].path),
         "completed menus retain the worker's matching names");
   if (!search)
   {
      for (index = 0; buf && index < buf->size; index++)
         if ((uintptr_t)buf->list[index].path == preview_member)
            break;
      CHECK(buf && index < buf->size && preview_member
            && string_is_equal(buf->list[index].path, "z_0017.rom"),
            "SMB preview and completed listing share the same filename");
   }
   CHECK(rows_test_parent_first && buf && buf->size
         && buf->list[0].type == FILE_TYPE_PARENT_DIRECTORY,
         "staged listing preserves the preview parent position");
   CHECK(buf && buf->browser_sortable && !buf->browser_preview,
         "published rows replace the preview and enable sorting");
   CHECK(buf && buf->size == final_size
         && !menu_dirwalk_pending() && !menu_dirwalk_preview_active(),
         "SMB preview is replaced by the full listing without a loading row");
   if (!search)
      CHECK(buf && rows_test_initial_capacity == buf->size
            && buf->capacity == rows_test_initial_capacity,
            "unfiltered SMB rows fit the initial reservation including the parent");
   if (!search && extension_mode == MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY)
   {
      for (index = 1; buf && index < buf->size; index++)
         if (string_is_equal(buf->list[index].path, "z_0017.rom"))
            break;
      CHECK(buf && index + 1 < buf->size && buf->list[index].actiondata
            && buf->list[index].actiondata == buf->list[index + 1].actiondata,
            "unique neighbors share callbacks in duplicate-only mode");
   }
   CHECK(buf && buf->list == rows_test_items,
         "completed SMB menu is published by ownership transfer without copying rows");
   CHECK(selected && buf && menu_st->selection_ptr < buf->size
         && (narrow ? menu_st->selection_ptr == old_index : menu_st->selection_ptr != old_index)
         && string_is_equal(buf->list[menu_st->selection_ptr].path,
               completion_action == MENU_ACTION_DOWN ? "z_0018.rom" : "z_0017.rom"),
         "SMB completion preserves the selected filename across publication");
   {
      bool correct = true;
      bool saw_case_pair = false;
      bool saw_readme = false;
      bool saw_hint = false;
      for (index = 0; buf && index < buf->size; index++)
      {
         menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)buf->list[index].actiondata;
         const char *name = buf->list[index].path;
         unsigned expected = extension_mode == MENU_FILE_BROWSER_EXTENSION_DISPLAY_ALWAYS
            ? MENU_FILE_BROWSER_EXTENSION_STATE_FULL : MENU_FILE_BROWSER_EXTENSION_STATE_HIDDEN;
         if (string_is_equal(name, "README"))
         {
            char entry_path_text[NAME_MAX_LENGTH];
            struct menu_row_view entry;
            char title_text[MENU_LABEL_MAX_LENGTH];
            MENU_ENTRY_INITIALIZE(entry);
            entry.path_buffer = entry_path_text;
            entry.rich_label = title_text;
            entry.flags = MENU_ENTRY_FLAG_PATH_ENABLED;
            saw_readme = menu_entry_get_draw(&entry, index, buf) == name
                  && !entry.rich_label[0] && !entry.path[0];
            if (extension_mode != MENU_FILE_BROWSER_EXTENSION_DISPLAY_ALWAYS)
            {
               menu_entry_get(&entry, 0, index, buf, true);
               if (!string_is_equal(entry.rich_label, name))
                  correct = false;
            }
         }
         if (string_is_equal(name, "Z_0017.rom"))
            saw_case_pair = true;
         if (!cbs || buf->list[index].type == FILE_TYPE_PARENT_DIRECTORY)
            continue;
         if (extension_mode == MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY
               && (!search || sparse || overflow) && name && !strncmp(name, "a_001same.", 10))
            expected = MENU_FILE_BROWSER_EXTENSION_STATE_HINT;
         if (!search && extension_mode == MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY
               && (string_is_equal(name, "LICENSE") || string_is_equal(name, "LICENSE.rom")))
         {
            char entry_path_text[NAME_MAX_LENGTH];
            struct menu_row_view entry;
            char title_text[MENU_LABEL_MAX_LENGTH];
            char hint[256];
            expected = MENU_FILE_BROWSER_EXTENSION_STATE_HINT;
            MENU_ENTRY_INITIALIZE(entry);
            entry.path_buffer = entry_path_text;
            entry.rich_label = title_text;
            entry.flags = MENU_ENTRY_FLAG_PATH_ENABLED;
            menu_entry_get_draw(&entry, index, buf);
            snprintf(hint, sizeof(hint), "LICENSE (%s)", string_is_equal(name, "LICENSE")
                  ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_EXTENSION) : "rom");
            if (!string_is_equal(entry.rich_label, hint))
               correct = false;
            if (string_is_equal(name, "LICENSE"))
               saw_hint = true;
         }
         if (cbs->file_extension_state != expected)
            correct = false;
         if (name && (string_is_equal(name, "z_0017.rom")
                  || !strncmp(name, "a_001same.", 10)))
         {
            unsigned draw;
            const char *stem = name[0] == 'z' ? "z_0017" : "a_001same";
            const char *shown = expected == MENU_FILE_BROWSER_EXTENSION_STATE_HINT
                  ? (string_is_equal(name, "a_001same.bin")
                     ? "a_001same (bin)" : "a_001same (rom)") : stem;
            for (draw = 0; draw < 2; draw++)
            {
               char entry_path_text[NAME_MAX_LENGTH];
               struct menu_row_view entry;
               char title_text[MENU_LABEL_MAX_LENGTH];
               const char *view;
               MENU_ENTRY_INITIALIZE(entry);
               entry.path_buffer = entry_path_text;
               entry.rich_label = title_text;
               entry.flags = MENU_ENTRY_FLAG_PATH_ENABLED;
               view = menu_entry_get_draw(&entry, index, buf);
               if (view != name)
                  correct = false;
               if (expected == MENU_FILE_BROWSER_EXTENSION_STATE_FULL)
               {
                  if (entry.rich_label[0] || cbs->file_stem_len)
                     correct = false;
               }
               else if (!string_is_equal(entry.rich_label, shown)
                     || cbs->file_stem_len != strlen(stem))
                  correct = false;
            }
         }
      }
      if (!search && extension_mode == MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY)
         CHECK(saw_hint, "duplicate stems include an extensionless file");
      if (!search)
         CHECK(saw_readme, "draw borrows an unchanged extensionless name");
      if (preview_fixture_case_pair)
         CHECK(saw_case_pair, "SMB publication includes the case variant of the selected file");
      CHECK(correct, "staged SMB rows preserve extension display and duplicate hints");
   }
finish:
   if (driver)
   {
      menu_st->driver_ctx = rows_test_driver;
      free(driver);
   }
   menu_displaylist_filebrowser_deinit();
   menu_dirwalk_cancel();
   CHECK(preview_fixture_finish(), "SMB preview fixture closes after completion or Back");
   settings->arrays.smb_client_server_address[0] = '\0';
   retroarch_smb_init();
restore:
   settings->uints.menu_file_browser_extension_display = old_extension_mode;
   settings->bools.menu_navigation_browser_filter_supported_extensions_enable = filter_extensions;
   if (!threaded) task_queue_unset_threaded();
}
#endif

#endif

#ifdef HAVE_CLOUDSYNC
/* Opens Settings > Cloud Sync with @driver as the Cloud Sync driver. */
#define LARGE_PLAYLIST_ENTRIES 6000
static bool write_large_playlist(const char *fixture_dir, char *lpl, size_t len)
{
   unsigned i;
   FILE *f;

   snprintf(lpl, len, "%s/Large.lpl", fixture_dir);
   if (!(f = fopen(lpl, "wb")))
   {
      CHECK(false, "large playlist fixture written");
      return false;
   }
   fprintf(f, "{\n  \"version\": \"1.5\",\n  \"items\": [\n");
   for (i = 0; i < LARGE_PLAYLIST_ENTRIES; i++)
      fprintf(f, "    {\"path\": \"/roms/g%05u.sfc\", \"label\": \"Game %05u\","
            " \"core_path\": \"DETECT\", \"core_name\": \"DETECT\","
            " \"crc32\": \"DETECT\", \"db_name\": \"Large.lpl\"}%s\n",
            i, i, i + 1 < LARGE_PLAYLIST_ENTRIES ? "," : "");
   fprintf(f, "  ]\n}\n");
   fclose(f);
   return true;
}

/* A playlist over twice the row batch opens on its first batch and a
 * loading row, fills in a time budget a frame, and is published by
 * moving the built rows into place: the cursor stays on its entry. */
static void large_playlist_progressive(const char *fixture_dir, bool leave)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   menu_ctx_driver_t *driver  = NULL;
   menu_rows_t *buf;
   char lpl[600];
   unsigned i, frames, max_inserts = 0;
   bool previewed = false, order = true;

   if (!write_large_playlist(fixture_dir, lpl, sizeof(lpl)))
      return;

   driver = (menu_ctx_driver_t*)malloc(sizeof(*driver));
   if (!driver)
      return;
   rows_test_driver    = menu_st->driver_ctx;
   *driver             = *rows_test_driver;
   driver->list_insert = rows_test_insert;
   menu_st->driver_ctx = driver;

   generic_action_ok_displaylist_push(lpl, NULL,
         MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY_STR,
         FILE_TYPE_PLAYLIST_COLLECTION, 0, 0, ACTION_OK_DL_PLAYLIST_COLLECTION);
   for (frames = 0; frames < 2000; frames++)
   {
      rows_test_inserts = 0;
      menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
            MENU_ACTION_NOOP, cpu_features_get_time_usec());
      if (menu_displaylist_staged_pending() && rows_test_inserts > max_inserts)
         max_inserts = rows_test_inserts;
      buf = selection_buf();
      if (!previewed && menu_displaylist_staged_pending() && buf)
      {
         previewed = true;
         if (string_is_equal(menu_driver_ident(), "ozone"))
            CHECK(buf->size == MENU_FILEBROWSER_ROW_BATCH
                  && buf->list[buf->size - 1].type == FILE_TYPE_RPL_ENTRY,
                  "Ozone opens the first playlist batch without a loading row");
         else
            CHECK(buf->size == MENU_FILEBROWSER_ROW_BATCH + 1
                  && string_is_equal(buf->list[buf->size - 1].path,
                     msg_hash_to_str(MSG_LOADING)),
                  "large playlist opens on its first batch and a loading row");
         menu_st->selection_ptr = 17;
         if (leave)
         {
            menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
            menu_rows_pop(stack, NULL);
            menu_displaylist_staged_poll();
            CHECK(!menu_displaylist_staged_pending(),
                  "leaving a large playlist cancels its unfinished rows");
            goto finish;
         }
      }
      if (previewed && !menu_displaylist_staged_pending()
            && !(menu_st->frame_work & MENU_FRAME_WORK_PLAYLIST)
            && !MENU_ENTRIES_NEEDS_REFRESH(menu_st))
         break;
   }
   buf = selection_buf();
   CHECK(previewed && frames > 1 && max_inserts <= MENU_STAGED_ROW_FRAME_MAX + 1,
         "large playlist rows are built in bounded steps");
   CHECK(buf && buf->size == LARGE_PLAYLIST_ENTRIES,
         "large playlist ends with every entry and no loading row");
   for (i = 0; buf && i < buf->size && order; i++)
   {
      char want[32];
      snprintf(want, sizeof(want), "Game %05u", i);
      order = string_is_equal(buf->list[i].path, want)
         && buf->list[i].entry_idx == i;
   }
   CHECK(order, "large playlist rows are in playlist order");
   CHECK(buf && buf->list == rows_test_items,
         "large playlist is published by ownership transfer without copying rows");
   CHECK(menu_st->selection_ptr == 17,
         "large playlist keeps the cursor on its entry when complete");
finish:
   menu_st->driver_ctx = (menu_ctx_driver_t*)rows_test_driver;
   free(driver);
   menu_displaylist_staged_deinit();
   remove(lpl);
}

/* The same playlist as a tab of the top menu, as the drivers with a
 * horizontal list show it: the tab is the root entry of the stack with
 * its label replaced, and that entry has no path.  With @replace the
 * cached playlist is exchanged while the rows are built, as a finished
 * playlist manager task does. */
static struct menu_row tab_test_item;
static void *tab_test_get_entry(void *data, enum menu_list_type type,
      unsigned i)
{
   return &tab_test_item;
}
static size_t tab_test_get_selection(void *data) { return 1; }
static size_t tab_test_get_size(void *data, enum menu_list_type type)
{
   return 0;
}

static void large_playlist_tab(const char *fixture_dir, bool replace)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   menu_rows_t *stack         = MENU_LIST_GET(menu_st->entries.list, 0);
   menu_rows_t *buf           = NULL;
   menu_ctx_driver_t *driver  = NULL;
   char lpl[600];
   char old_dir[DIR_MAX_LENGTH];
   unsigned frames, old_type;
   bool previewed             = false;

   if (!write_large_playlist(fixture_dir, lpl, sizeof(lpl)))
      return;
   if (!(driver = (menu_ctx_driver_t*)malloc(sizeof(*driver))))
      return;
   playlist_free_cached();
   strlcpy(old_dir, settings->paths.directory_playlist, sizeof(old_dir));
   strlcpy(settings->paths.directory_playlist, fixture_dir,
         sizeof(settings->paths.directory_playlist));
   rows_test_driver           = menu_st->driver_ctx;
   *driver                    = *rows_test_driver;
   driver->list_get_entry     = tab_test_get_entry;
   driver->list_get_selection = tab_test_get_selection;
   driver->list_get_size      = tab_test_get_size;
   menu_st->driver_ctx        = driver;
   tab_test_item.path         = (char*)"Large.lpl";

   while (stack->size > 1)
      menu_rows_pop(stack, NULL);
   CHECK(stack->size == 1 && !stack->list[0].path,
         "a tab's stack entry has no path");
   old_type             = stack->list[0].type;
   menu_rows_set_label_at_offset(stack, 0, MENU_ENUM_LABEL_HORIZONTAL_MENU_STR);
   stack->list[0].type  = MENU_SETTING_HORIZONTAL_MENU;
   menu_driver_deferred_push_content_list(selection_buf());

   for (frames = 0; frames < 2000; frames++)
   {
      if (!previewed && menu_displaylist_staged_pending())
      {
         previewed = true;
         if (replace)
         {
            playlist_config_t config;
            playlist_t *playlist = NULL;
            if (playlist_config_copy(
                     playlist_get_config(playlist_get_cached()), &config))
               playlist = playlist_init(&config);
            CHECK(playlist && playlist_cached_adopt(playlist),
                  "cached playlist replaced while its rows are built");
         }
      }
      menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
            MENU_ACTION_NOOP, cpu_features_get_time_usec());
      if (previewed && !menu_displaylist_staged_pending()
            && !(menu_st->frame_work & MENU_FRAME_WORK_PLAYLIST)
            && !MENU_ENTRIES_NEEDS_REFRESH(menu_st))
         break;
   }
   buf = selection_buf();
   CHECK(previewed, "large playlist tab opens on its first batch");
   CHECK(buf && buf->size == LARGE_PLAYLIST_ENTRIES
         && string_is_equal(buf->list[buf->size - 1].path, "Game 05999"),
         replace ? "large playlist tab fills in after its playlist is replaced"
                 : "large playlist tab ends with every entry and no loading row");

   menu_displaylist_staged_deinit();
   menu_rows_set_label_at_offset(stack, 0, MENU_ENUM_LABEL_MAIN_MENU_STR);
   stack->list[0].type = old_type;
   menu_st->driver_ctx = rows_test_driver;
   free(driver);
   strlcpy(settings->paths.directory_playlist, old_dir,
         sizeof(settings->paths.directory_playlist));
   playlist_free_cached();
   remove(lpl);
}

/* A stored (uncompressed) zip of @count one-byte members, names out of
 * order and mixed in case. */
static void zip_le16(FILE *f, unsigned v)
{
   fputc((int)(v & 0xff), f);
   fputc((int)((v >> 8) & 0xff), f);
}
static void zip_le32(FILE *f, unsigned long v)
{
   zip_le16(f, (unsigned)(v & 0xffff));
   zip_le16(f, (unsigned)((v >> 16) & 0xffff));
}
static void archive_member_name(char *s, size_t len, unsigned i, unsigned count)
{
   unsigned k = (unsigned)(((unsigned long)i * 7919u) % count);
   if (count == 7)
   {
      /* A and C share a length. D collides with that cache slot. */
      static const char *const stems[] = {
         "A", "B", "C", "D0123456789abcdef", "E", "FFF", "G0123456789abcdef"
      };
      snprintf(s, len, "Sets/%s.%s", stems[i], i == 1 || i == 4 ? "png" : "sfc");
      return;
   }
   snprintf(s, len, "Sets/%came %05u.sfc", (k & 1) ? 'g' : 'G', k);
}
static bool write_stored_zip(const char *path, unsigned count)
{
   /* crc32 of the single byte 'x' */
   const unsigned long crc = 0x8CDC1683ul;
   unsigned long *offsets, cd_start, cd_size;
   unsigned i;
   FILE *f;
   if (!(offsets = (unsigned long*)malloc(count * sizeof(*offsets))))
      return false;
   if (!(f = fopen(path, "wb")))
   {
      free(offsets);
      return false;
   }
   for (i = 0; i < count; i++)
   {
      char name[32];
      size_t n;
      archive_member_name(name, sizeof(name), i, count);
      n          = strlen(name);
      offsets[i] = (unsigned long)ftell(f);
      zip_le32(f, 0x04034b50ul); zip_le16(f, 10); zip_le16(f, 0); zip_le16(f, 0);
      zip_le16(f, 0); zip_le16(f, 0); zip_le32(f, crc); zip_le32(f, 1); zip_le32(f, 1);
      zip_le16(f, (unsigned)n); zip_le16(f, 0);
      fwrite(name, 1, n, f);
      fputc('x', f);
   }
   cd_start = (unsigned long)ftell(f);
   for (i = 0; i < count; i++)
   {
      char name[32];
      size_t n;
      archive_member_name(name, sizeof(name), i, count);
      n = strlen(name);
      zip_le32(f, 0x02014b50ul); zip_le16(f, 20); zip_le16(f, 10); zip_le16(f, 0);
      zip_le16(f, 0); zip_le16(f, 0); zip_le16(f, 0); zip_le32(f, crc); zip_le32(f, 1);
      zip_le32(f, 1); zip_le16(f, (unsigned)n); zip_le16(f, 0); zip_le16(f, 0);
      zip_le16(f, 0); zip_le16(f, 0); zip_le32(f, 0); zip_le32(f, offsets[i]);
      fwrite(name, 1, n, f);
   }
   cd_size = (unsigned long)ftell(f) - cd_start;
   zip_le32(f, 0x06054b50ul); zip_le16(f, 0); zip_le16(f, 0);
   zip_le16(f, count); zip_le16(f, count); zip_le32(f, cd_size);
   zip_le32(f, cd_start); zip_le16(f, 0);
   fclose(f);
   free(offsets);
   return true;
}

/* An archive with many members: its listing is read in place, its sort
 * goes to the dirwalk task, then it opens on a first batch and fills in
 * steps like a large folder; one with few members opens complete in
 * its first frame.  Both task queues. */
#define LARGE_ARCHIVE_MEMBERS 12000
static void large_archive_progressive(const char *fixture_dir, bool threaded)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   menu_ctx_driver_t *driver  = NULL;
   menu_rows_t *stack         = MENU_LIST_GET(menu_st->entries.list, 0);
   struct dir_listing oracle  = {0};
   menu_rows_t *buf;
   char zip[600], small[600], at17[32];
   uintptr_t preview_path = 0;
   size_t depth               = stack ? stack->size : 0;
   bool old_images = settings->bools.multimedia_builtin_imageviewer_enable;
   unsigned old_sort = settings->uints.menu_file_browser_sort;
   unsigned old_mode = settings->uints.menu_file_browser_extension_display;
   unsigned bindings = 0;
   unsigned i, frames, max_inserts = 0;
   bool was_threaded          = task_queue_is_threaded();
   bool placeholder = false, previewed = false, order = true;
   bool filter = settings->bools.menu_navigation_browser_filter_supported_extensions_enable;

   snprintf(zip, sizeof(zip), "%s/Large Set.zip", fixture_dir);
   snprintf(small, sizeof(small), "%s/Small Set.zip", fixture_dir);
   /* No core is loaded: every member counts, whatever its extension. */
   settings->bools.menu_navigation_browser_filter_supported_extensions_enable = false;
   if (!write_stored_zip(zip, LARGE_ARCHIVE_MEMBERS) || !write_stored_zip(small, 7))
   {
      CHECK(false, "archive fixtures written");
      return;
   }
   settings->uints.menu_file_browser_extension_display =
         MENU_FILE_BROWSER_EXTENSION_DISPLAY_ALWAYS;
   /* Archive members have no stat values even with size sorting selected. */
   if (threaded)
   {
      settings->uints.menu_file_browser_sort = MENU_BROWSER_SORT_SIZE;
      settings->bools.multimedia_builtin_imageviewer_enable = true;
      settings->uints.menu_file_browser_extension_display =
            MENU_FILE_BROWSER_EXTENSION_DISPLAY_NEVER;
   }
#ifdef HAVE_THREADS
   if (threaded)
      task_queue_set_threaded();
   else
#endif
      task_queue_unset_threaded();
   task_queue_check();   /* the queue changes mode here */

   generic_action_ok_displaylist_push(NULL, small,
         MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
         ACTION_OK_DL_CONTENT_LIST);
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
         MENU_ACTION_NOOP, cpu_features_get_time_usec());
   buf = selection_buf();
   CHECK(buf && buf->size == 7 && !menu_dirwalk_pending()
         && !menu_displaylist_filebrowser_pending(),
         threaded ? "a small archive opens complete in its first frame (threaded queue)"
                  : "a small archive opens complete in its first frame (stepped queue)");
   if (threaded && buf && buf->size == 7)
   {
      CHECK(buf->list[0].actiondata == buf->list[2].actiondata,
            "nonadjacent archive members reuse the same hidden stem binding");
      CHECK(buf->list[1].type == FILE_TYPE_IMAGEVIEWER
            && buf->list[1].actiondata != buf->list[0].actiondata
            && buf->list[1].actiondata == buf->list[4].actiondata,
            "interleaved images reuse only the viewer binding");
      CHECK(buf->list[3].actiondata == buf->list[6].actiondata,
            "a colliding stem length remains reusable across shorter names");
      for (i = 0; i < 7; i++)
      {
         const menu_file_list_cbs_t *cbs =
               (const menu_file_list_cbs_t*)buf->list[i].actiondata;
         CHECK(cbs && cbs->file_stem_len == strlen(buf->list[i].path) - 4,
               "different hidden stem lengths stay independent");
      }
   }
   while (stack && stack->size > depth)
      menu_rows_pop(stack, NULL);

   driver = (menu_ctx_driver_t*)malloc(sizeof(*driver));
   if (!driver)
      goto restore;
   rows_test_driver    = menu_st->driver_ctx;
   *driver             = *rows_test_driver;
   driver->list_insert = rows_test_insert;
   menu_st->driver_ctx = driver;
   at17[0]             = '\0';

   generic_action_ok_displaylist_push(NULL, zip,
         MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
         ACTION_OK_DL_CONTENT_LIST);
   for (frames = 0; frames < 20000; frames++)
   {
      rows_test_inserts = 0;
      task_queue_check();   /* as the runloop does each frame */
      menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
            MENU_ACTION_NOOP, cpu_features_get_time_usec());
      if (menu_displaylist_filebrowser_pending() && rows_test_inserts > max_inserts)
         max_inserts = rows_test_inserts;
      buf = selection_buf();
      if (!buf)
         continue;
      if (!previewed && menu_dirwalk_pending() && buf->size == 1
            && string_is_equal(buf->list[0].path, msg_hash_to_str(MSG_LOADING)))
         placeholder = true;
      if (!previewed && menu_displaylist_filebrowser_pending()
            && buf->size == MENU_FILEBROWSER_ROW_BATCH + 1)
      {
         previewed = string_is_equal(buf->list[buf->size - 1].path,
               msg_hash_to_str(MSG_LOADING));
         CHECK(menu_string_store_has(buf->strings, buf->list[17].path),
               "nested archive preview uses a pooled member path");
         preview_path = (uintptr_t)buf->list[17].path;
         menu_st->selection_ptr = 17;
         strlcpy(at17, buf->list[17].path ? buf->list[17].path : "",
               sizeof(at17));
      }
      if (previewed && !menu_dirwalk_pending()
            && !menu_displaylist_filebrowser_pending()
            && !MENU_ENTRIES_NEEDS_REFRESH(menu_st))
         break;
#ifdef HAVE_THREADS
      if (threaded && menu_dirwalk_pending())
         task_queue_wait_timeout(NULL, NULL, 1000);
#endif
   }
   buf = selection_buf();
   CHECK(placeholder,
         threaded ? "a large archive shows a placeholder while its sort runs (threaded queue)"
                  : "a large archive shows a placeholder while its sort runs (stepped queue)");
   CHECK(previewed && frames > 1 && max_inserts <= MENU_FILEBROWSER_ROW_FRAME_MAX + 1,
         "a large archive opens on its first batch and builds in bounded steps");
   CHECK(buf && buf->size == LARGE_ARCHIVE_MEMBERS,
         "a large archive ends with every member and no loading row");
   for (i = 0; buf && i < buf->size; i++)
      if (!i || buf->list[i].actiondata != buf->list[i - 1].actiondata)
         bindings++;
   CHECK(bindings == 1 && buf->list[0].actiondata,
         "equal-length archive names share callbacks across consecutive members");
   if (threaded && buf && buf->size && buf->list[0].actiondata)
   {
      const menu_file_list_cbs_t *cbs =
            (const menu_file_list_cbs_t*)buf->list[0].actiondata;
      CHECK(cbs->file_stem_len == sizeof("Sets/Game 00000") - 1
            && cbs->file_extension_state == MENU_FILE_BROWSER_EXTENSION_STATE_HIDDEN,
            "shared archive binding caches the hidden stem length");
   }
   /* The order is the folder sort's, applied to the same names. */
   for (i = 0; i < LARGE_ARCHIVE_MEMBERS; i++)
   {
      char name[32];
      archive_member_name(name, sizeof(name), i, LARGE_ARCHIVE_MEMBERS);
      dir_listing_add(&oracle, name, strlen(name), RARCH_COMPRESSED_FILE_IN_ARCHIVE);
   }
   dir_paths_sort(&oracle, true);
   for (i = 0; buf && i < buf->size && order && i < oracle.size; i++)
      order = string_is_equal(buf->list[i].path, oracle.entries[i].name);
   dir_listing_clear(&oracle);
   CHECK(order, "a large archive keeps nested member paths in sorted order");
   CHECK(buf && buf->size > 17 && preview_path
         && (uintptr_t)buf->list[17].path == preview_path,
         "archive preview and completed menu share the selected member path");
   CHECK(buf && buf->list == rows_test_items,
         "a large archive is published by ownership transfer without copying rows");
   CHECK(menu_st->selection_ptr == 17 && buf && buf->size > 17
         && string_is_equal(buf->list[17].path, at17),
         "a large archive keeps the cursor on its member when complete");

   if (stack && stack->size > depth)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
            stack->list[stack->size - 1].actiondata;
      if (cbs && !cbs->data.search)
         cbs->data.search = (menu_search_terms_t*)calloc(1, sizeof(*cbs->data.search));
      CHECK(cbs && cbs->data.search, "archive search allocated");
      if (cbs && cbs->data.search)
      {
         cbs->data.search->size = 2;
         menu_search_set_term(cbs->data.search, 0, "sets/");
         menu_search_set_term(cbs->data.search, 1, "GAME 00037");
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE;
         menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
               MENU_ACTION_NOOP, cpu_features_get_time_usec());
         buf = selection_buf();
         CHECK(buf && buf->size == 1 && !menu_dirwalk_pending()
               && !menu_displaylist_filebrowser_pending()
               && string_is_equal(buf->list[0].path, "Sets/game 00037.sfc")
               && menu_string_store_has(buf->strings, buf->list[0].path),
               "filtered archive returns one pooled nested match inline");
      }
   }

   menu_st->driver_ctx = (menu_ctx_driver_t*)rows_test_driver;
   free(driver);
restore:
   settings->bools.multimedia_builtin_imageviewer_enable = old_images;
   settings->uints.menu_file_browser_sort = old_sort;
   settings->uints.menu_file_browser_extension_display = old_mode;
   while (stack && stack->size > depth)
      menu_rows_pop(stack, NULL);
   menu_displaylist_filebrowser_deinit();
   menu_dirwalk_cancel();
#ifdef HAVE_THREADS
   if (was_threaded)
      task_queue_set_threaded();
   else
#endif
      task_queue_unset_threaded();
   task_queue_check();
   settings->bools.menu_navigation_browser_filter_supported_extensions_enable = filter;
   remove(zip);
   remove(small);
}

static size_t open_cloud_sync(const char *driver)
{
   strlcpy(config_get_ptr()->arrays.cloud_sync_driver, driver,
         sizeof(config_get_ptr()->arrays.cloud_sync_driver));
   return open_list(DISPLAYLIST_CLOUD_SYNC_SETTINGS_LIST,
         msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_CLOUD_SYNC_SETTINGS_LIST),
         MENU_ENUM_LABEL_DEFERRED_CLOUD_SYNC_SETTINGS_LIST);
}
#endif

/* Opens @e's dropdown, the list a click on the setting shows, and runs
 * the OK action of the row reading @want, as picking it does. Returns
 * the setting's value afterwards, or -1 when the row is not listed. */
static long pick_uint(enum msg_hash_enums e, const char *want)
{
   menu_displaylist_info_t info;
   char                 enum_s[16];
   struct menu_state   *menu_st    = menu_state_get_ptr();
   menu_rows_t         *buf        = selection_buf();
   menu_rows_t         *menu_stack = MENU_LIST_GET(menu_st->entries.list, 0);
   settings_t          *settings   = config_get_ptr();
   rarch_setting_t     *setting    = menu_setting_find_enum(e);
   size_t               i;

   if (!buf || !menu_stack || !setting)
      return -1;
   snprintf(enum_s, sizeof(enum_s), "%d", (int)e);
   menu_entries_clear(buf);
   menu_entries_append(menu_stack, enum_s, "", MSG_UNKNOWN,
         MENU_SETTING_ACTION, 0, 0, NULL);
   menu_displaylist_info_init(&info);
   info.list          = buf;
   info.path          = strdup(enum_s);
   info.label         = strdup("");
   info.enum_idx      = MSG_UNKNOWN;
   info.type          = 0;
   info.directory_ptr = 0;
   menu_displaylist_ctl(DISPLAYLIST_DROPDOWN_LIST, &info, settings);
   menu_displaylist_process(&info);
   menu_displaylist_info_free(&info);

   for (i = 0; i < buf->size; i++)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)buf->list[i].actiondata;
      if (!string_is_equal(buf->list[i].path, want))
         continue;
      if (!cbs || !cbs->action_ok)
         return -1;
      cbs->action_ok(buf->list[i].path, buf->list[i].label,
            buf->list[i].type, i, buf->list[i].entry_idx);
      return (long)*setting->value.target.unsigned_integer;
   }
   return -1;
}

static void media_settings(const char *cfg_path)
{
   settings_t *settings = config_get_ptr();
   menu_rows_t *buf;
   menu_file_list_cbs_t *cbs;
   size_t i;
   bool found = false;
   bool show_browser = settings->bools.settings_show_file_browser;
   bool kiosk = settings->bools.kiosk_mode_enable;
   config_file_t *cfg;
   unsigned seek = 0, timeout = 1, resolution = 0;
   bool lod = true;
   CHECK(settings->uints.media_player_seek_seconds == 5
         && settings->uints.media_player_controls_timeout == 3, "media control defaults");
   settings->bools.settings_show_file_browser = true;
   settings->bools.kiosk_mode_enable = false;
   open_list(DISPLAYLIST_LOAD_CONTENT_LIST,
         MENU_ENUM_LABEL_LOAD_CONTENT_LIST_STR, MENU_ENUM_LABEL_LOAD_CONTENT_LIST);
   buf = selection_buf();
   for (i = 0; buf && i + 1 < buf->size; i++)
      if (string_is_equal(buf->list[i].label, MENU_ENUM_LABEL_MENU_FILE_BROWSER_SETTINGS_STR))
      {
         found = string_is_equal(buf->list[i + 1].label, MENU_ENUM_LABEL_MEDIA_PLAYER_SETTINGS_STR);
         break;
      }
   CHECK(found, "Media Player appears directly below File Browser");
   cbs = entry_cbs(MENU_ENUM_LABEL_MEDIA_PLAYER_SETTINGS_STR);
   CHECK(cbs && cbs->action_ok, "Media Player has an OK action");
   CHECK(string_is_equal(msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_MEDIA_PLAYER_SETTINGS_LIST),
            MENU_ENUM_LABEL_DEFERRED_MEDIA_PLAYER_SETTINGS_LIST_STR), "deferred media label resolves");
   if (found && cbs && cbs->action_ok)
   {
      i++;
      cbs->action_ok(buf->list[i].path, buf->list[i].label, buf->list[i].type, i, 0);
      menu_driver_iterate(menu_state_get_ptr(), disp_get_ptr(), anim_get_ptr(),
            settings, MENU_ACTION_NOOP, cpu_features_get_time_usec());
      CHECK(list_has_label(MENU_ENUM_LABEL_MEDIA_PLAYER_SEEK_SECONDS_STR)
            && list_has_label(MENU_ENUM_LABEL_MEDIA_PLAYER_CONTROLS_TIMEOUT_STR),
            "Media Player OK opens both backed settings");
   }
   CHECK(settings->bools.media_player_visualizer_lod, "visualizer LOD defaults to enabled");
   CHECK(list_has_label(MENU_ENUM_LABEL_MEDIA_PLAYER_VISUALIZER_LOD_STR),
         "Media Player lists visualizer Level of Detail");
   cbs = entry_cbs(MENU_ENUM_LABEL_MEDIA_PLAYER_VISUALIZER_LOD_STR);
   CHECK(cbs && cbs->action_ok, "visualizer LOD has a toggle action");
   buf = selection_buf();
   for (i = 0; buf && i < buf->size; i++)
      if (string_is_equal(buf->list[i].label, MENU_ENUM_LABEL_MEDIA_PLAYER_VISUALIZER_LOD_STR)
            && cbs && cbs->action_ok)
      {
         menu_state_get_ptr()->selection_ptr = i;
         cbs->action_ok(buf->list[i].path, buf->list[i].label,
               buf->list[i].type, i, buf->list[i].entry_idx);
         break;
      }
   CHECK(!settings->bools.media_player_visualizer_lod, "visualizer LOD toggles off");
   CHECK(settings->uints.media_player_visualizer_resolution == 0,
         "visualizer internal resolution defaults to Auto");
   CHECK(list_has_label(MENU_ENUM_LABEL_MEDIA_PLAYER_VISUALIZER_RESOLUTION_STR),
         "Media Player lists the visualizer internal resolution");
   CHECK(pick_uint(MENU_ENUM_LABEL_MEDIA_PLAYER_VISUALIZER_RESOLUTION, "640x360") == 1,
         "visualizer resolution offers its fixed size");
   CHECK(pick_uint(MENU_ENUM_LABEL_MEDIA_PLAYER_VISUALIZER_RESOLUTION, "Auto") == 0,
         "visualizer resolution offers Auto");
   CHECK(pick_uint(MENU_ENUM_LABEL_MEDIA_PLAYER_VISUALIZER_RESOLUTION, "640x360") == 1,
         "visualizer resolution keeps the fixed size");
   CHECK(pick_uint(MENU_ENUM_LABEL_MEDIA_PLAYER_SEEK_SECONDS, "12") == 12, "seek step is editable");
   CHECK(pick_uint(MENU_ENUM_LABEL_MEDIA_PLAYER_SEEK_SECONDS, "0") == -1, "zero seek step is not offered");
   CHECK(pick_uint(MENU_ENUM_LABEL_MEDIA_PLAYER_CONTROLS_TIMEOUT, "0") == 0, "controls can remain visible");
   CHECK(config_save_file(cfg_path), "media settings save");
   cfg = config_file_new_from_path_to_string(cfg_path);
   CHECK(cfg && config_get_uint(cfg, "media_player_seek_seconds", &seek) && seek == 12
         && config_get_uint(cfg, "media_player_controls_timeout", &timeout) && timeout == 0
         && config_get_uint(cfg, "media_player_visualizer_resolution", &resolution)
         && resolution == 1
         && config_get_bool(cfg, "media_player_visualizer_lod", &lod) && !lod,
         "saved media settings retain selected values");
   if (cfg) config_file_free(cfg);
   settings->uints.media_player_visualizer_resolution = 0;
   settings->bools.media_player_visualizer_lod = true;
   settings->bools.kiosk_mode_enable = true;
   open_list(DISPLAYLIST_LOAD_CONTENT_LIST,
         MENU_ENUM_LABEL_LOAD_CONTENT_LIST_STR, MENU_ENUM_LABEL_LOAD_CONTENT_LIST);
   CHECK(!list_has_label(MENU_ENUM_LABEL_MEDIA_PLAYER_SETTINGS_STR), "kiosk hides media settings");
   settings->bools.kiosk_mode_enable = false;
   settings->bools.settings_show_file_browser = false;
   open_list(DISPLAYLIST_LOAD_CONTENT_LIST,
         MENU_ENUM_LABEL_LOAD_CONTENT_LIST_STR, MENU_ENUM_LABEL_LOAD_CONTENT_LIST);
   CHECK(!list_has_label(MENU_ENUM_LABEL_MEDIA_PLAYER_SETTINGS_STR), "browser settings visibility respected");
   settings->bools.settings_show_file_browser = show_browser;
   settings->bools.kiosk_mode_enable = kiosk;
}

/* Settings > Camera: reachable, with its rows, and its Preview runs
 * the camera only while it is selected and shown. */
static void camera_settings(void)
{
   settings_t *settings      = config_get_ptr();
   camera_driver_state_t *st = camera_state_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf;
   gfx_thumbnail_t thumb;
   size_t i, preview = (size_t)-1;
   bool allow = settings->bools.camera_allow;

   CHECK(string_is_equal(msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_CAMERA_SETTINGS_LIST),
            MENU_ENUM_LABEL_DEFERRED_CAMERA_SETTINGS_LIST_STR),
         "deferred camera settings list label resolves");
   open_list(DISPLAYLIST_SETTINGS_ALL, MENU_ENUM_LABEL_SETTINGS_STR,
         MENU_ENUM_LABEL_SETTINGS);
   CHECK(list_has_label(MENU_ENUM_LABEL_CAMERA_SETTINGS_STR), "Camera is under Settings");
   CHECK(entry_cbs(MENU_ENUM_LABEL_CAMERA_SETTINGS_STR)
         && entry_cbs(MENU_ENUM_LABEL_CAMERA_SETTINGS_STR)->action_ok,
         "Camera has an OK action");

   open_list(DISPLAYLIST_CAMERA_SETTINGS_LIST,
         msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_CAMERA_SETTINGS_LIST),
         MENU_ENUM_LABEL_DEFERRED_CAMERA_SETTINGS_LIST);
   CHECK(list_has_label(MENU_ENUM_LABEL_CAMERA_DRIVER_STR)
         && list_has_label(MENU_ENUM_LABEL_CAMERA_DEVICE_STR)
         && list_has_label(MENU_ENUM_LABEL_CAMERA_ALLOW_STR)
         && list_has_label(MENU_ENUM_LABEL_CAMERA_PREVIEW_STR),
         "Settings > Camera has Driver, Device, Allow and Preview");
   buf = selection_buf();
   for (i = 0; buf && i < buf->size; i++)
      if (string_is_equal(buf->list[i].label, MENU_ENUM_LABEL_CAMERA_PREVIEW_STR))
         preview = i;

   menu_st->selection_ptr = 0;
   CHECK(!menu_camera_preview_selected(), "another entry is not the preview");
   menu_st->selection_ptr = preview;
   CHECK(menu_camera_preview_selected(), "the Preview entry is the preview");

   /* The null driver: a camera that always opens */
   strlcpy(settings->arrays.camera_driver, "null",
         sizeof(settings->arrays.camera_driver));
   memset(&thumb, 0, sizeof(thumb));
   settings->bools.camera_allow = false;
   CHECK(menu_camera_preview_frame(&thumb) == CAMERA_PREVIEW_DISALLOWED
         && !st->preview_data, "disallowed: the preview opens no camera");
   settings->bools.camera_allow = true;
   CHECK(menu_camera_preview_frame(&thumb) == CAMERA_PREVIEW_OWN
         && st->preview_on && st->preview_data,
         "allowed: the preview opens a camera of its own");
   CHECK(menu_camera_preview_update(&thumb) && st->preview_data,
         "kept while selected");
   menu_st->selection_ptr = 0;
   CHECK(!menu_camera_preview_update(&thumb) && !st->preview_on
         && !st->preview_data, "moving off the entry closes the camera");
   menu_st->selection_ptr = preview;
   menu_camera_preview_frame(&thumb);
   menu_camera_preview_stop();
   CHECK(!st->preview_on && !st->preview_data
         && thumb.status == GFX_THUMBNAIL_STATUS_UNKNOWN,
         "a hidden menu closes the camera");
   menu_camera_preview_frame(&thumb);
   gfx_thumbnail_reset(&thumb);
   CHECK(!st->preview_on, "resetting the thumbnail closes the camera");

   /* The menu driver's own frame: it runs the preview while the entry
    * is selected and closes it after. */
   {
      video_frame_info_t *video_info = (video_frame_info_t*)calloc(1,
            sizeof(*video_info));
      if (video_info)
      {
         /* The menu's half of the info is filled for a menu shown */
         unsigned flags  = menu_st->flags;
         menu_st->flags |= MENU_ST_FLAG_ALIVE;
         video_driver_build_info(video_info);
         menu_st->flags  = flags;
         menu_st->selection_ptr = preview;
         menu_driver_frame(true, video_info);
         CHECK(st->preview_on && st->preview_data,
               "the menu driver's frame opens the preview");
         menu_driver_frame(true, video_info);
         CHECK(st->preview_on, "and keeps it while selected");
         /* The null camera delivers nothing: frames handed to the
          * driver's sink as a camera would, planar at an odd size and
          * raw with padded rows, then drawn. */
         {
            static uint8_t  planes[322 * 242 * 3 / 2];
            static uint32_t pixels[(320 + 8) * 240];
            struct retro_camera_planar_frame f;
            memset(planes, 128, sizeof(planes));
            memset(pixels, 0x40, sizeof(pixels));
            memset(&f, 0, sizeof(f));
            f.planes[0]   = planes;
            f.planes[1]   = planes + 322 * 242;
            f.planes[2]   = f.planes[1] + 1;
            f.strides[0]  = f.strides[1] = f.strides[2] = 322;
            f.chroma_step = 2;
            f.width       = 321;
            f.height      = 241;
            f.flags       = RETRO_CAMERA_PLANAR_FULL_RANGE;
            if (st->preview.planar)
               st->preview.planar(st->preview.user, &f);
            menu_driver_frame(true, video_info);
            if (st->preview.raw)
               st->preview.raw(st->preview.user, pixels, 320, 240,
                     (320 + 8) * 4);
            menu_driver_frame(true, video_info);
            CHECK(st->preview.planar && st->preview.raw,
                  "the driver's sink takes planes and raw frames");
            generic_menu_entry_action(NULL, NULL, preview, MENU_ACTION_OK);
            menu_driver_frame(true, video_info);
            CHECK(menu_camera_preview_fullscreen() && st->preview_on,
                  "OK enlarges the selected live camera");
            generic_menu_entry_action(NULL, NULL, preview, MENU_ACTION_CANCEL);
            CHECK(!menu_camera_preview_fullscreen() && st->preview_on
                  && menu_st->selection_ptr == preview,
                  "Back restores the preview without closing the camera");
            generic_menu_entry_action(NULL, NULL, preview, MENU_ACTION_OK);
         }
         menu_st->selection_ptr = 0;
         menu_driver_frame(true, video_info);
         CHECK(!st->preview_on && !st->preview_data && !menu_camera_preview_fullscreen(),
               "and closes it when the entry is left");
         menu_st->selection_ptr = preview;
         menu_driver_frame(true, video_info);
         menu_camera_preview_stop();
         CHECK(!st->preview_on, "a hidden menu closes the driver's preview");
         free(video_info);
      }
   }
   settings->bools.camera_allow = allow;
}

static void check_browser_badges(void)
{
   static const struct { unsigned type; const char *text; } cases[] = {
      {FILE_TYPE_PLAIN, "(FILE)"}, {FILE_TYPE_DIRECTORY, "(DIR)"},
      {FILE_TYPE_MOVIE, "(MOVIE)"}, {FILE_TYPE_MUSIC, "(MUSIC)"},
      {FILE_TYPE_IMAGE, "(IMAGE)"}, {FILE_TYPE_IMAGEVIEWER, "(IMAGE)"},
      {FILE_TYPE_CARCHIVE, "(COMP)"}, {FILE_TYPE_IN_CARCHIVE, "(CFILE)"},
      {FILE_TYPE_PARENT_DIRECTORY, ""}
   };
   size_t i;
   menu_rows_t list = {0};
   struct menu_row item = {0};
   list.browser_sortable = true;
   list.list = &item;
   list.size = 1;
   item.path = "Example";
   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      menu_file_list_cbs_t cbs = {0};
      char entry_path_text[NAME_MAX_LENGTH];
      char entry_value_text[NAME_MAX_LENGTH];
      struct menu_row_view entry;
      char title_text[MENU_LABEL_MAX_LENGTH];
      unsigned width = 99;
      const char *badge;
      item.type = cases[i].type;
      item.actiondata = &cbs;
      cbs.enum_idx = MSG_UNKNOWN;
      menu_cbs_init_bind_get_string_representation(&cbs, item.path, "", item.type, 0);
      if (item.type == FILE_TYPE_PLAIN)
      {
         menu_cbs_init_bind_label(&cbs, item.path, "", item.type, 0);
         CHECK(!cbs.action_label && menu_cbs_get_file_caption(&item) == item.path,
               "plain caption borrows the browser path without a label callback");
         MENU_ENTRY_INITIALIZE(entry);
         entry.path_buffer = entry_path_text;
         entry.rich_label = title_text;
         menu_entry_get(&entry, 0, 0, &list, true);
         CHECK(string_is_equal(entry.path, item.path),
               "plain title falls back to the represented path");
         cbs.file_extension_state = MENU_FILE_BROWSER_EXTENSION_STATE_HIDDEN;
         CHECK(!menu_cbs_get_file_caption(&item), "formatted captions require resolution");
         item.path = "Example.rom";
         MENU_ENTRY_INITIALIZE(entry);
         entry.path_buffer = entry_path_text;
         entry.rich_label = title_text;
         menu_entry_get_draw(&entry, 0, &list);
         CHECK(string_is_equal(entry.rich_label, "Example"),
               "hidden extension works without a label callback");
         item.path = "Example";
         cbs.file_extension_state = MENU_FILE_BROWSER_EXTENSION_STATE_FULL;
      }
      badge = menu_cbs_get_file_badge(&item, &width);
      MENU_ENTRY_INITIALIZE(entry);
      entry.value_buffer = entry_value_text;
      entry.flags = MENU_ENTRY_FLAG_VALUE_ENABLED;
      menu_entry_get_draw(&entry, 0, &list);
      CHECK(badge && string_is_equal(badge, cases[i].text)
            && string_is_equal(entry.value, badge)
            && width == strlen(badge) && width == entry.spacing,
            "borrowed browser badge matches the owned value and spacing");
      if (item.type == FILE_TYPE_PARENT_DIRECTORY)
      {
         MENU_ENTRY_INITIALIZE(entry);
         entry.path_buffer = entry_path_text;
         entry.flags = MENU_ENTRY_FLAG_PATH_ENABLED;
         CHECK(menu_entry_has_browser_badge(&list, 0),
               "parent row skips the standard empty value");
         CHECK(menu_entry_get_draw(&entry, 0, &list) == item.path
               && !*entry.value, "parent row borrows its title without a value");
         MENU_ENTRY_INITIALIZE(entry);
         entry.path_buffer = entry_path_text;
         entry.flags = MENU_ENTRY_FLAG_PATH_ENABLED;
         menu_entry_get(&entry, 0, 0, &list, true);
         CHECK(string_is_equal(entry.path, item.path), "parent action retains its path");
      }
      cbs.file_unit = 1;
      CHECK(!menu_cbs_get_file_badge(&item, &width), "metadata overrides the file badge");
      cbs.file_unit = 0;
      cbs.action_get_value = NULL;
      CHECK(!menu_cbs_get_file_badge(&item, &width), "file type alone cannot supply a badge");
      if (item.type == FILE_TYPE_PARENT_DIRECTORY)
      {
         menu_cbs_init_bind_get_string_representation(&cbs, item.path, "", FILE_TYPE_CORE, 0);
         CHECK(cbs.action_get_value && !menu_entry_has_browser_badge(&list, 0),
               "parent type alone cannot suppress a custom value callback");
      }
   }
}

#if defined(_WIN32) && !defined(__WINRT__)
int frontend_win32_main(int argc, char *argv[], int (*entry)(int, char *[], void *));
static int network_settings_main(int argc, char **argv, void *unused);
int main(int argc, char **argv)
{
   return frontend_win32_main(argc, argv, network_settings_main);
}
static int network_settings_main(int argc, char **argv, void *unused)
#else
int main(int argc, char *argv[])
#endif
{
   static char cfg_path[640];
   char fixture_dir[512];
   char *rarch_argv[8];
   int rarch_argc = 0;
   const char *menu_driver = argc > 1 ? argv[1] : "rgui";
   size_t n;


#ifdef _WIN32
   snprintf(fixture_dir, sizeof(fixture_dir), "%s/menu_net_%ld",
         getenv("TEMP") ? getenv("TEMP") : ".", (long)getpid());
#else
   snprintf(fixture_dir, sizeof(fixture_dir), "/tmp/menu_net_%ld", (long)getpid());
#endif
   if (!path_mkdir(fixture_dir))
      return 1;
   snprintf(cfg_path, sizeof(cfg_path), "%s/harness.cfg", fixture_dir);
   {
      FILE *cfg = fopen(cfg_path, "wb");
      if (!cfg)
         return 1;
      fprintf(cfg, "video_driver = \"null\"\naudio_driver = \"null\"\n"
            "input_driver = \"null\"\ninput_joypad_driver = \"null\"\n"
            "menu_driver = \"%s\"\nvideo_threaded = \"false\"\n"
            "smb_client_enable = \"true\"\n"
            "menu_pix16_boot_screen = \"false\"\n"
            "menu_pix16_start_screen = \"false\"\n"
            "menu_pix16_screen_asked = \"true\"\n", menu_driver);
#if defined(HAVE_CLOUDSYNC) && defined(HAVE_NFSCLIENT)
      fprintf(cfg, "cloud_sync_nfs_subdir = \"retroarch\"\n");
#endif
      fclose(cfg);
   }
   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--menu";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(TEST_OUTPUT, "FAIL: retroarch_main_init failed\n");
      return 1;
   }
#ifdef _WIN32
   if (getenv("MENU_NETWORK_TEST_LOG"))
   {
      test_output = fopen(getenv("MENU_NETWORK_TEST_LOG"), "w");
      if (test_output)
         setvbuf(test_output, NULL, _IONBF, 0);
   }
#endif
   if (!selection_buf())
   {
      fprintf(TEST_OUTPUT, "FAIL: the menu came up without an entry list\n");
      return 1;
   }

   CHECK(string_is_equal(menu_driver_ident(), menu_driver), "requested menu initialized");
#if defined(HAVE_SMBCLIENT) && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
   if (getenv("MENU_NETWORK_CACHE_ONLY"))
   {
      smb_cache_suite();
      remove(cfg_path);
      rmdir(fixture_dir);
      return failures ? 1 : 0;
   }
   if (getenv("MENU_NETWORK_PREVIEW_ONLY"))
   {
      smb_progressive_browser(MENU_ACTION_NOOP, MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY, false, NULL);
      smb_progressive_browser(MENU_ACTION_DOWN, MENU_FILE_BROWSER_EXTENSION_DISPLAY_NEVER, false, NULL);
      smb_progressive_browser(MENU_ACTION_NOOP, MENU_FILE_BROWSER_EXTENSION_DISPLAY_ALWAYS, false, NULL);
      smb_progressive_browser(MENU_ACTION_NOOP, MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY, true, NULL);
      smb_progressive_browser(MENU_ACTION_NOOP, MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY, false, ".rom");
      smb_progressive_browser(MENU_ACTION_NOOP, MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY, false, "z_001");
      smb_progressive_browser(MENU_ACTION_NOOP, MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY, false, "_001");
      smb_progressive_browser(MENU_ACTION_NOOP, MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY, false, "_00");
      smb_progressive_browser(MENU_ACTION_NOOP, MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY, false, "zzz");
      remove(cfg_path);
      rmdir(fixture_dir);
      return failures ? 1 : 0;
   }
#endif
   if (getenv("MENU_TEST_LIST_METADATA"))
   {
      unsigned pass;
      char sample[640], image[2][640], extra[640];
      unsigned n;
      /* Mid-January 2000 in every local time zone. */
      struct utimbuf times = {947937600, 947937600};
      struct utimbuf other = {1011096000, 1011096000};
      FILE *file;
      settings_t *settings = config_get_ptr();
      check_browser_badges();
      snprintf(sample, sizeof(sample), "%s/Example (USA).rom", fixture_dir);
      file = fopen(sample, "wb");
      if (!file)
         return 1;
      fseek(file, 1535, SEEK_SET);
      fputc(0, file);
      fclose(file);
      CHECK(!utime(sample, &other), "set distinct ROM timestamp");
      for (pass = 0; pass < 2; pass++)
      {
         snprintf(image[pass], sizeof(image[pass]), "%s/%s", fixture_dir,
               pass ? "Mixed.PnG" : "Lower.png");
         if (!(file = fopen(image[pass], "wb")))
            return 1;
         fclose(file);
         CHECK(!utime(image[pass], &times), "set matching image timestamps");
      }
      for (n = 0; n < 2; n++)
      {
         snprintf(extra, sizeof(extra), "%s/Folder%u", fixture_dir, n);
         CHECK(path_mkdir(extra), "create adjacent browser directories");
         snprintf(extra, sizeof(extra), "%s/solo%u.rom", fixture_dir, n);
         if (!(file = fopen(extra, "wb")))
            return 1;
         fclose(file);
      }
      /* Cross the seven-bit reference limit, then change only the badge. */
      for (n = 0; n < 130; n++)
      {
         snprintf(extra, sizeof(extra), "%s/group%03u.rom", fixture_dir, n);
         if (!(file = fopen(extra, "wb")))
            return 1;
         if (n == 129)
            fputc(1, file);
         fclose(file);
         if (utime(extra, n == 129 ? &other : &times))
            return 1;
      }
      /* Cross the small-table limit with case-insensitive stem pairs. */
      for (n = 0; n < 40; n++)
      {
         snprintf(extra, sizeof(extra), "%s/%s%u.%s", fixture_dir,
               n & 1 ? "pair" : "Pair", n / 2, n & 1 ? "bin" : "rom");
         if (!(file = fopen(extra, "wb")))
            return 1;
         fclose(file);
      }
      settings->uints.menu_file_browser_extension_display =
            MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY;
      settings->bools.menu_navigation_browser_filter_supported_extensions_enable = false;
      for (pass = 0; pass < 5; pass++)
      {
         menu_rows_t *list;
         size_t i;
         bool found = false;
         unsigned images = 0, image_date = 0, hints = 0, pooled_matches = 0;
         unsigned shared_pairs = 0;
         bool by_date = pass == 1 || pass == 3;
         unsigned expected = pass == 0 ? FILE_TYPE_PLAIN
               : pass == 1 ? FILE_TYPE_IMAGE : FILE_TYPE_IMAGEVIEWER;
         settings->bools.multimedia_builtin_mediaplayer_enable = pass == 1;
         settings->bools.multimedia_builtin_imageviewer_enable = pass >= 2;
         settings->bools.menu_file_browser_descending = pass == 3;
         settings->uints.menu_file_browser_sort = pass == 0 ? MENU_BROWSER_SORT_SIZE
               : by_date ? MENU_BROWSER_SORT_DATE
               : pass == 2 ? MENU_BROWSER_SORT_TYPE : MENU_BROWSER_SORT_NAME;
         CHECK(!generic_action_ok_displaylist_push(NULL, fixture_dir,
               MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
               ACTION_OK_DL_CONTENT_LIST), "open local file browser");
         /* A filtered rebuild keeps only matching names. */
         if (pass == 4)
         {
            struct menu_state *menu = menu_state_get_ptr();
            menu_rows_t *stack = MENU_LIST_GET(menu->entries.list, 0);
            menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
                  stack->list[stack->size - 1].actiondata;
            if (!cbs->data.search)
               cbs->data.search = (menu_search_terms_t*)calloc(1, sizeof(*cbs->data.search));
            if (!cbs->data.search)
               return 1;
            cbs->data.search->size = 1;
            menu_search_set_term(cbs->data.search, 0, "pair");
            menu->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE;
         }
         for (i = 0; i < 32; i++)
         {
            menu_driver_iterate(menu_state_get_ptr(), disp_get_ptr(), anim_get_ptr(),
                  settings, MENU_ACTION_NOOP, cpu_features_get_time_usec());
            if (!menu_dirwalk_pending() && !menu_displaylist_filebrowser_pending())
               break;
            task_queue_wait_timeout(NULL, NULL, 5000000);
         }
         list = selection_buf();
         for (i = 0; i < list->size; i++)
            if (string_is_equal(list->list[i].path, "Example (USA).rom"))
            {
               char entry_path_text[NAME_MAX_LENGTH];
               char entry_value_text[NAME_MAX_LENGTH];
               struct menu_row_view entry;
               MENU_ENTRY_INITIALIZE(entry);
               entry.path_buffer = entry_path_text;
               entry.value_buffer = entry_value_text;
               entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED | MENU_ENTRY_FLAG_PATH_ENABLED;
               menu_entry_get(&entry, 0, (unsigned)i, list, true);
               found = true;
               CHECK(string_is_equal(entry.path, "Example (USA).rom"), "path survives sort");
               {
                  char draw_path_text[NAME_MAX_LENGTH];
                  char draw_value_text[NAME_MAX_LENGTH];
                  struct menu_row_view draw;
                  char title_text[MENU_LABEL_MAX_LENGTH];
                  const char *view;
                  MENU_ENTRY_INITIALIZE(draw);
                  draw.path_buffer = draw_path_text;
                  draw.value_buffer = draw_value_text;
                  draw.rich_label = title_text;
                  draw.flags = MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_VALUE_ENABLED;
                  view = menu_entry_get_draw(&draw, i, list);
                  CHECK(view == list->list[i].path && !draw.path[0],
                        "live draw borrows the row without copying its path");
                  CHECK(string_is_equal(draw.value, entry.value)
                        && draw.file_metadata == entry.file_metadata,
                        "borrowed draw preserves the file value");
                  if (!pass)
                  {
                     static const struct {
                        unsigned unit, value;
                        const char *text;
                     } cases[] = {
                        {1, 20000229, "2000-02-29"},
                        {2, 0, "0 B"}, {2, 10230, "1023 B"},
                        {3, 10239, "1023.9 KiB"}, {4, 100, "10 MiB"},
                        {5, 1250, "125 GiB"}, {8, 80, "8 EiB"}
                     };
                     menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list->list[i].actiondata;
                     unsigned unit = cbs->file_unit, value = cbs->data.file_value;
                     size_t k;
                     for (k = 0; k < ARRAY_SIZE(cases); k++)
                     {
                        cbs->file_unit = cases[k].unit;
                        cbs->data.file_value = cases[k].value;
                        menu_entry_get_draw(&draw, i, list);
                        CHECK(string_is_equal(draw.value, cases[k].text)
                              && draw.spacing == strlen(cases[k].text),
                              "file value text and column width agree");
                     }
                     cbs->file_unit = unit;
                     cbs->data.file_value = value;
                  }
               }
               CHECK(pass == 0 ? string_is_equal(entry.value, "1.5 KiB") :
                     by_date ? strlen(entry.value) == 10 && !strncmp(entry.value, "2002", 4) && entry.value[4] == '-'
                     : !entry.file_metadata, "size, date and recycled ordinary row");
               fprintf(TEST_OUTPUT, "%s %s\n", entry.path, entry.value);
            }
            else if (string_is_equal(list->list[i].path, "Lower.png")
                  || string_is_equal(list->list[i].path, "Mixed.PnG"))
            {
               menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list->list[i].actiondata;
               if (by_date)
               {
                  if (!images && cbs && cbs->file_unit == 1)
                     image_date = cbs->data.file_value;
                  CHECK(cbs && cbs->file_unit == 1 && image_date / 100 == 200001
                        && cbs->data.file_value == image_date,
                        "equal timestamps retain their local date in both sort directions");
               }
               CHECK(list->list[i].type == expected,
                     "image row action follows the enabled viewers in either case");
               images++;
            }
            else if (list->list[i].path &&
                  (!strncmp(list->list[i].path, "Pair", 4)
                   || !strncmp(list->list[i].path, "pair", 4)))
            {
               const menu_file_list_cbs_t *cbs =
                     (const menu_file_list_cbs_t*)list->list[i].actiondata;
               if (cbs && cbs->file_extension_state == MENU_FILE_BROWSER_EXTENSION_STATE_HINT)
                  hints++;
               if (cbs && i && list->list[i - 1].actiondata == cbs)
                  shared_pairs++;
               if (pass == 4 && menu_string_store_has(list->strings, list->list[i].path))
                  pooled_matches++;
            }
         CHECK(hints == 40, "completed listing keeps all duplicate stem hints");
         if (pass == 4)
            CHECK(shared_pairs == 20,
                  "name-sorted duplicate pairs keep one binding per pair");
         else if (by_date || pass == 0)
         {
            unsigned grouped = 0, full = 0;
            bool valid = true;
            for (i = 0; i < list->size; i++)
            {
               const struct menu_row *row = &list->list[i];
               const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)row->actiondata;
               bool changed;
               if (!row->path || strncmp(row->path, "group", 5))
                  continue;
               changed = string_is_equal(row->path, "group129.rom");
               grouped++;
               if (!cbs || !cbs->shared_binding || !cbs->file_refs
                     || cbs->file_unit != (by_date ? 1 : 2)
                     || (by_date ? cbs->data.file_value / 100 != (changed ? 200201 : 200001)
                                 : cbs->data.file_value != (changed ? 10 : 0)))
                  valid = false;
               else if (cbs->file_refs == 127)
                  full++;
            }
            CHECK(valid && grouped == 130 && full == 127,
                  "equal badges share up to 127 rows and distinct values stay separate");
         }
         if (pass == 2)
         {
            for (i = 0; i < list->size; i++)
               if (string_is_equal(list->list[i].path, "solo0.rom"))
                  break;
            CHECK(i + 1 < list->size && list->list[i].actiondata
                  && list->list[i].actiondata == list->list[i + 1].actiondata
                  && ((menu_file_list_cbs_t*)list->list[i].actiondata)
                     ->file_extension_state == MENU_FILE_BROWSER_EXTENSION_STATE_HIDDEN,
                  "hinting same-length pairs leaves unique names hidden and shared");
         }
         if (pass == 4)
         {
            CHECK(!images && !found, "filtered folder excludes rejected names");
            CHECK(pooled_matches == 40, "local search keeps matching names in pooled storage");
         }
         else
         {
            for (i = 1; i < list->size; i++)
               if (list->list[i - 1].type == FILE_TYPE_DIRECTORY
                     && list->list[i].type == FILE_TYPE_DIRECTORY)
                  break;
            CHECK(i < list->size && list->list[i].actiondata
                  && list->list[i].actiondata == list->list[i - 1].actiondata,
                  "directories share callbacks with duplicate hints enabled");
            CHECK(images == 2, "both image extensions listed");
            CHECK(found, "fixture file listed");
         }
      }
      menu_entries_clear(selection_buf());
      for (n = 0; n < 40; n++)
      {
         snprintf(extra, sizeof(extra), "%s/%s%u.%s", fixture_dir,
               n & 1 ? "pair" : "Pair", n / 2, n & 1 ? "bin" : "rom");
         remove(extra);
      }
      for (n = 0; n < 2; n++)
      {
         snprintf(extra, sizeof(extra), "%s/Folder%u", fixture_dir, n);
         rmdir(extra);
         snprintf(extra, sizeof(extra), "%s/solo%u.rom", fixture_dir, n);
         remove(extra);
      }
      for (n = 0; n < 130; n++)
      {
         snprintf(extra, sizeof(extra), "%s/group%03u.rom", fixture_dir, n);
         remove(extra);
      }
      remove(sample);
      remove(image[0]);
      remove(image[1]);
      remove(cfg_path);
      rmdir(fixture_dir);
      return failures ? 1 : 0;
   }
   if (getenv("MENU_NETWORK_ARCHIVE_ONLY"))
   {
      large_archive_progressive(fixture_dir, false);
#ifdef HAVE_THREADS
      large_archive_progressive(fixture_dir, true);
#endif
      remove(cfg_path);
      rmdir(fixture_dir);
      return failures ? 1 : 0;
   }
   media_settings(cfg_path);
   camera_settings();
   large_playlist_progressive(fixture_dir, false);
   large_playlist_progressive(fixture_dir, true);
   large_playlist_tab(fixture_dir, false);
   large_playlist_tab(fixture_dir, true);
   large_archive_progressive(fixture_dir, false);
#ifdef HAVE_THREADS
   large_archive_progressive(fixture_dir, true);
#endif

   /* the labels the deferred lists are pushed with must be identifiers */
#ifdef HAVE_SMBCLIENT
   {
      char root[64];
      struct menu_dirwalk_list *discovered = NULL;
      retro_time_t started;
      enum menu_dirwalk_status status;
      settings_t *settings = config_get_ptr();
      settings->arrays.smb_client_server_address[0] = '\0';
      settings->arrays.smb_client_share[0] = '\0';
      CHECK(menu_displaylist_build_smb_root(root, sizeof(root))
            && string_is_equal(root, "smb://")
            && menu_displaylist_is_network_root(root),
            "blank SMB server opens the discovery root");
      started = cpu_features_get_time_usec();
      status = menu_dirwalk_request("smb://", NULL, true, false, false,
            MENU_DIRWALK_SORT_DIR_FIRST, MENU_DIRWALK_TAG_FILEBROWSER, &discovered);
      CHECK(status == MENU_DIRWALK_PENDING
            && cpu_features_get_time_usec() - started < 50000,
            "SMB discovery request returns pending without waiting for replies");
      started = cpu_features_get_time_usec();
      task_queue_check();
      CHECK(cpu_features_get_time_usec() - started < 50000,
            "SMB discovery task poll does not wait for replies");
      menu_dirwalk_cancel();
      CHECK(!menu_dirwalk_pending(), "Back cancels pending SMB discovery immediately");
      started = cpu_features_get_time_usec();
      do
      {
         status = menu_dirwalk_request("smb://", NULL, true, false, false,
               MENU_DIRWALK_SORT_DIR_FIRST, MENU_DIRWALK_TAG_FILEBROWSER, &discovered);
         task_queue_check();
         if (status != MENU_DIRWALK_PENDING) break;
         retro_sleep(1);
      } while (cpu_features_get_time_usec() - started < 5000000);
      CHECK(status == MENU_DIRWALK_DONE && discovered,
            "SMB discovery completes through the scheduled menu task");
      if (getenv("MENU_NETWORK_REQUIRE_DISCOVERY"))
         CHECK(discovered && discovered->size > 0,
               "scheduled menu discovery returns the responder's server");
      if (discovered) menu_dirwalk_list_free(discovered);
      menu_dirwalk_cancel();
#ifdef HAVE_THREADS
      {
         bool was_threaded = task_queue_is_threaded();
         task_queue_set_threaded();
         discovered = NULL;
         started = cpu_features_get_time_usec();
         status = menu_dirwalk_request("smb://192.0.2.1/share", NULL, true, false,
               false, MENU_DIRWALK_SORT_DIR_FIRST, MENU_DIRWALK_TAG_FILEBROWSER,
               &discovered);
         CHECK(status == MENU_DIRWALK_PENDING
               && cpu_features_get_time_usec() - started < 50000,
               "threaded SMB traversal defers opendir before any network wait");
         menu_dirwalk_cancel();
         retroarch_smb_init(); /* this fixture has no server configured */
         started = cpu_features_get_time_usec();
         do
         {
            task_queue_check();
            status = menu_dirwalk_request("smb://192.0.2.1/share", NULL, true,
                  false, false, MENU_DIRWALK_SORT_DIR_FIRST,
                  MENU_DIRWALK_TAG_FILEBROWSER, &discovered);
            if (status != MENU_DIRWALK_PENDING) break;
            retro_sleep(1);
         } while (cpu_features_get_time_usec() - started < 1000000);
         CHECK(status == MENU_DIRWALK_FAILED && !menu_dirwalk_pending(),
               "failed SMB open is delivered once instead of endlessly retried");
         menu_dirwalk_cancel();
         if (!was_threaded) task_queue_unset_threaded();
      }
#endif
      fill_pathname_join_special(root, "smb://", "192.0.2.1", sizeof(root));
      CHECK(string_is_equal(root, "smb://192.0.2.1"),
            "discovered SMB server keeps the URL scheme");
   }
   strlcpy(config_get_ptr()->arrays.smb_client_server_address, "127.0.0.1",
         sizeof(config_get_ptr()->arrays.smb_client_server_address));
   smb_parent_navigation("smb://127.0.0.1");
   smb_parent_navigation("smb://127.0.0.1/");
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
   smb_progressive_browser(MENU_ACTION_NOOP, MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY, false, NULL);
   smb_progressive_browser(MENU_ACTION_DOWN, MENU_FILE_BROWSER_EXTENSION_DISPLAY_NEVER, false, NULL);
   smb_cache_suite();
#endif
   CHECK(string_is_equal(msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_SMB_CLIENT_SETTINGS_LIST),
            MENU_ENUM_LABEL_DEFERRED_SMB_CLIENT_SETTINGS_LIST_STR),
         "deferred SMB settings list label resolves");
#endif
#ifdef HAVE_NFSCLIENT
   CHECK(string_is_equal(msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_NFS_CLIENT_SETTINGS_LIST),
            MENU_ENUM_LABEL_DEFERRED_NFS_CLIENT_SETTINGS_LIST_STR),
         "deferred NFS settings list label resolves");
   CHECK(string_is_equal(msg_hash_to_str(MENU_ENUM_LABEL_NFS_CLIENT_SERVER), "nfs_client_server"),
         "NFS setting labels resolve");
#endif

   /* Settings > Network carries both entries */
   n = open_list(DISPLAYLIST_NETWORK_SETTINGS_LIST,
         msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_NETWORK_SETTINGS_LIST),
         MENU_ENUM_LABEL_DEFERRED_NETWORK_SETTINGS_LIST);
   CHECK(n > 0, "Settings > Network opens");
#ifdef HAVE_SMBCLIENT
   CHECK(list_has_label(MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS_STR), "SMB Network Settings is under Settings > Network");
#endif
#ifdef HAVE_NFSCLIENT
   CHECK(list_has_label(MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS_STR), "NFS Network Settings is under Settings > Network");
#endif

   /* the OK action each Network entry runs, to compare with the
    * Cloud Sync screen's */
   {
#if defined(HAVE_CLOUDSYNC) && (defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT))
      menu_file_list_cbs_t *cbs;
#endif
#if defined(HAVE_CLOUDSYNC) && defined(HAVE_SMBCLIENT)
      int (*smb_ok)(const char*, const char*, unsigned, size_t, size_t) = NULL;
#endif
#if defined(HAVE_CLOUDSYNC) && defined(HAVE_NFSCLIENT)
      int (*nfs_ok)(const char*, const char*, unsigned, size_t, size_t) = NULL;
#endif
#if defined(HAVE_CLOUDSYNC) && defined(HAVE_SMBCLIENT)
      if ((cbs = entry_cbs(MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS_STR)))
         smb_ok = cbs->action_ok;
#endif
#if defined(HAVE_CLOUDSYNC) && defined(HAVE_NFSCLIENT)
      if ((cbs = entry_cbs(MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS_STR)))
         nfs_ok = cbs->action_ok;
#endif
#ifdef HAVE_CLOUDSYNC
#ifdef HAVE_NFSCLIENT
      n = open_cloud_sync("nfs");
      CHECK(n > 0 && list_has_label(MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS_STR),
            "Cloud Sync on NFS shows NFS Network Settings");
      CHECK(list_has_label(MENU_ENUM_LABEL_CLOUD_SYNC_NFS_SUBDIR_STR),
            "Cloud Sync on NFS shows its sync subdirectory");
      CHECK(string_is_equal(config_get_ptr()->arrays.cloud_sync_nfs_subdir, "retroarch"),
            "NFS sync subdirectory loads from config");
      CHECK(config_save_file(cfg_path), "NFS sync settings save to config");
      {
         config_file_t *cfg = config_file_new_from_path_to_string(cfg_path);
         char subdir[PATH_MAX_LENGTH];
         CHECK(cfg && config_get_array(cfg, "cloud_sync_nfs_subdir", subdir, sizeof(subdir))
               && string_is_equal(subdir, "retroarch"),
               "NFS sync subdirectory is preserved in saved config");
         if (cfg)
            config_file_free(cfg);
      }
      CHECK(nfs_ok && (cbs = entry_cbs(MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS_STR))
            && cbs->action_ok == nfs_ok,
            "... and it opens what the Network entry opens");
#ifdef HAVE_SMBCLIENT
      CHECK(!list_has_label(MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS_STR),
            "Cloud Sync on NFS does not show SMB Network Settings");
#endif
#endif
#ifdef HAVE_SMBCLIENT
      n = open_cloud_sync("smb");
      CHECK(n > 0 && list_has_label(MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS_STR),
            "Cloud Sync on SMB shows SMB Network Settings");
      CHECK(smb_ok && (cbs = entry_cbs(MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS_STR))
            && cbs->action_ok == smb_ok,
            "... and it opens what the Network entry opens");
#ifdef HAVE_NFSCLIENT
      CHECK(!list_has_label(MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS_STR),
            "Cloud Sync on SMB does not show NFS Network Settings");
      CHECK(!list_has_label(MENU_ENUM_LABEL_CLOUD_SYNC_NFS_SUBDIR_STR),
            "Cloud Sync on SMB does not show NFS sync subdirectory");
#endif
#endif
      n = open_cloud_sync("webdav");
      CHECK(n > 0 && list_has_label(MENU_ENUM_LABEL_CLOUD_SYNC_URL_STR),
            "Cloud Sync on WebDAV still shows its URL");
#ifdef HAVE_SMBCLIENT
      CHECK(!list_has_label(MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS_STR),
            "Cloud Sync on WebDAV shows no SMB Network Settings");
#endif
#ifdef HAVE_NFSCLIENT
      CHECK(!list_has_label(MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS_STR),
            "Cloud Sync on WebDAV shows no NFS Network Settings");
      CHECK(!list_has_label(MENU_ENUM_LABEL_CLOUD_SYNC_NFS_SUBDIR_STR),
            "Cloud Sync on WebDAV shows no NFS sync subdirectory");
#endif
#endif
   }

   /* each screen opens with its rows */
#ifdef HAVE_SMBCLIENT
   n = open_list(DISPLAYLIST_SMB_CLIENT_SETTINGS_LIST,
         msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_SMB_CLIENT_SETTINGS_LIST),
         MENU_ENUM_LABEL_DEFERRED_SMB_CLIENT_SETTINGS_LIST);
   CHECK(n > 0 && list_has_label(MENU_ENUM_LABEL_SMB_CLIENT_SERVER_STR), "SMB Network Settings screen has its rows");
#endif
#ifdef HAVE_NFSCLIENT
   n = open_list(DISPLAYLIST_NFS_CLIENT_SETTINGS_LIST,
         msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_NFS_CLIENT_SETTINGS_LIST),
         MENU_ENUM_LABEL_DEFERRED_NFS_CLIENT_SETTINGS_LIST);
   CHECK(n > 0 && list_has_label(MENU_ENUM_LABEL_NFS_CLIENT_SERVER_STR), "NFS Network Settings screen has its rows");
   CHECK(list_has_label(MENU_ENUM_LABEL_NFS_CLIENT_VERSION_STR), "NFS Version row is on it");
#endif

   /* picking a value from a setting's list sets that value: the lists
    * start at the setting's minimum, not at 0 */
#ifdef HAVE_NFSCLIENT
   CHECK(pick_uint(MENU_ENUM_LABEL_NFS_CLIENT_VERSION, "4") == 4,
         "NFS Version: picking 4 sets 4");
   CHECK(pick_uint(MENU_ENUM_LABEL_NFS_CLIENT_VERSION, "3") == 3,
         "NFS Version: picking 3 sets 3");
   CHECK(pick_uint(MENU_ENUM_LABEL_NFS_CLIENT_READAHEAD, "64") == 64,
         "NFS Read-Ahead: picking 64 sets 64");
   CHECK(pick_uint(MENU_ENUM_LABEL_NFS_CLIENT_READAHEAD, "0") == 0,
         "NFS Read-Ahead: 0 (off) can be picked");
   CHECK(DEFAULT_NFS_READAHEAD == 0, "NFS Read-Ahead is off by default");
#endif
#ifdef HAVE_SMBCLIENT
   CHECK(pick_uint(MENU_ENUM_LABEL_SMB_CLIENT_TIMEOUT, "1") == 1,
         "SMB Timeout: picking 1 sets 1");
   CHECK(pick_uint(MENU_ENUM_LABEL_SMB_CLIENT_TIMEOUT, "20") == 20,
         "SMB Timeout: picking 20 sets 20");
   CHECK(pick_uint(MENU_ENUM_LABEL_SMB_CLIENT_TIMEOUT, "60") == 60,
         "SMB Timeout goes to 60, as NFS's does");
   CHECK(pick_uint(MENU_ENUM_LABEL_SMB_CLIENT_READAHEAD, "0") == 0,
         "SMB Read-Ahead: 0 (off) can be picked");
   CHECK(pick_uint(MENU_ENUM_LABEL_SMB_CLIENT_READAHEAD, "1024") == 1024,
         "SMB Read-Ahead: picking 1024 sets 1024");
   CHECK(DEFAULT_SMB_CLIENT_READAHEAD == 0, "SMB Read-Ahead is off by default");
#endif

   /* Minimum Audio Latency is under Settings > Latency as well as Audio
    * > Output, and its list starts at its minimum of 1 */
   n = open_list(DISPLAYLIST_LATENCY_SETTINGS_LIST,
         msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_LATENCY_SETTINGS_LIST),
         MENU_ENUM_LABEL_DEFERRED_LATENCY_SETTINGS_LIST);
   CHECK(n > 0 && list_has_label(MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR_STR),
         "Minimum Audio Latency is under Settings > Latency");
   CHECK(pick_uint(MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR, "1") == 1,
         "Minimum Audio Latency: picking 1 sets 1");
   CHECK(pick_uint(MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR, "2") == 2,
         "Minimum Audio Latency: picking 2 sets 2");
   CHECK(pick_uint(MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR, "16") == 16,
         "Minimum Audio Latency: picking 16 sets 16");
   CHECK(pick_uint(MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR, "0") == -1,
         "Minimum Audio Latency: 0 is not offered");

   /* Mouse Index lists only the mice there are; the one after an index
    * left out is still picked by its own index */
   input_config_set_mouse_display_name(0, "First Mouse");
   input_config_set_mouse_display_name(2, "Third Mouse");
   CHECK(pick_uint(MENU_ENUM_LABEL_INPUT_MOUSE_INDEX, "#2: N/A") == -1,
         "Mouse Index: #2, with no mouse, is not offered");
   CHECK(pick_uint(MENU_ENUM_LABEL_INPUT_MOUSE_INDEX, "#3: Third Mouse") == 2,
         "Mouse Index: picking #3 sets #3");
   CHECK(pick_uint(MENU_ENUM_LABEL_INPUT_MOUSE_INDEX, "#1: First Mouse") == 0,
         "Mouse Index: picking #1 sets #1");
   input_config_clear_mouse_info();

   /* Keyboard Index lists All and the keyboards there are, the same */
   input_config_set_keyboard_display_name(0, "First Keyboard");
   input_config_set_keyboard_display_name(2, "Third Keyboard");
   CHECK(pick_uint(MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX, "#2: N/A") == -1,
         "Keyboard Index: #2, with no keyboard, is not offered");
   CHECK(pick_uint(MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX,
            "#3: Third Keyboard") == 3,
         "Keyboard Index: picking #3 sets #3");
   CHECK(pick_uint(MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX, "All") == 0,
         "Keyboard Index: picking All sets All");
   input_config_clear_keyboard_display_names();

   /* and neither sits in the Quick Menu */
   n = open_list(DISPLAYLIST_CONTENT_SETTINGS,
         msg_hash_to_str(MENU_ENUM_LABEL_CONTENT_SETTINGS),
         MENU_ENUM_LABEL_CONTENT_SETTINGS);
   CHECK(n > 0, "Quick Menu opens");
#ifdef HAVE_SMBCLIENT
   CHECK(!list_has_label(MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS_STR), "SMB Network Settings is not in the Quick Menu");
#endif
#ifdef HAVE_NFSCLIENT
   CHECK(!list_has_label(MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS_STR), "NFS Network Settings is not in the Quick Menu");
#endif

   remove(cfg_path);
   rmdir(fixture_dir);
   if (failures)
   {
      fprintf(TEST_OUTPUT, "FAIL menu_network_settings_test: %u failures\n", failures);
      return 1;
   }
   fprintf(TEST_OUTPUT, "PASS menu_network_settings_test\n");
   return 0;
}
