/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (cloudsync_savefile_owner_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Regression test for the save-data rollback that cloud sync could
 * cause at startup.
 *
 * A core loads its save RAM into memory when content starts and writes
 * that memory back over the file on disk when the content closes.  A
 * sync that replaces the file in between has its work overwritten from
 * core memory, and the stale result is then uploaded in place of the
 * server's copy.  save.c::content_savefile_is_live() is what cloud sync
 * asks before it touches a local file, and this test pins the two
 * properties the fix rests on:
 *
 *   1. Ownership tracks the save file list exactly - nothing is owned
 *      before the list exists or after the deinit chain frees it, and
 *      matching ignores case so a path that differs only in case still
 *      reads as owned.  A false negative here is the data loss.  Save
 *      items' files are owned too, and a departed item's until its
 *      last image is written; while the load is held for a sync, only
 *      the files a core writes itself are, and while discovery or a Use
 *      This Save job holds it, the session's save files too.  A Use
 *      This Save job's file is owned until its callback, with or
 *      without content.
 *
 *   2. cloud_manifest_search() resolves a full portable manifest key to its
 *      own entry even where a longer key shares it as a prefix.  The
 *      carry-forward in task_cloudsync.c uses it to recover the hash the
 *      last sync recorded, and settling on a neighbouring entry would
 *      write the wrong hash into the local manifest - which is exactly
 *      the state that makes the next diff miss the difference.
 *
 * content_savefile_is_live() reads a file-static list, so a copy of the
 * predicate is below.  If save.c amends it, the copy here must follow.
 * cloud_manifest_search() is the real one.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <lists/string_list.h>
#include <lists/dir_list.h>
#include <string/stdstring.h>

#include "../../../tasks/task_cloudsync_manifest.h"

/* Stands in for the file-static list in save.c, which
 * path_init_savefile_new() creates at content load and
 * path_deinit_savefile() frees once save RAM has been written out. */
static struct string_list *task_save_files = NULL;
/* Stands in for runloop_state_get_ptr()->name.savestate. */
static char name_savestate[64] = "/home/u/states/foo.state";
/* Stands in for runloop_state_get_ptr()->save_load_hold and its bits. */
enum
{
   SAVE_LOAD_HOLD_CLOUD_SYNC = (1 << 0),
   SAVE_LOAD_HOLD_DISCOVERY  = (1 << 1),
   SAVE_LOAD_HOLD_REPLACED   = (1 << 2)
};
static unsigned save_load_hold = 0;
/* Stand in for a registered item's file, one the core writes itself,
 * a departed item's file (save.c's orphan list) and one its retired
 * writer still writes (save_file_open()). */
static const char *item_file   = NULL;
static const char *core_file   = NULL;
static const char *orphan_file = NULL;
static const char *writer_file = NULL;
/* Stands in for save.c's content_savefile_replacing. */
static const char *replacing_file = NULL;

static bool save_items_core_path_is_live(const char *path)
{
   return core_file && string_is_equal_noncase(core_file, path);
}

static bool save_items_path_is_live(const char *path)
{
   return   save_items_core_path_is_live(path)
         || (item_file && string_is_equal_noncase(item_file, path));
}

static bool save_items_path_or_pending_is_live(const char *path)
{
   return   save_items_path_is_live(path)
         || (orphan_file && string_is_equal_noncase(orphan_file, path))
         || (writer_file && string_is_equal_noncase(writer_file, path));
}

/* Copy of save.c::content_savefile_is_live(), the state, the hold and
 * the save items read from the stand-ins above. */
static bool content_savefile_is_live(const char *path)
{
   size_t i, _len;
   const char *state;

   if (string_is_empty(path))
      return false;
   if (replacing_file && string_is_equal_noncase(replacing_file, path))
      return true;
   if (save_load_hold)
   {
      if (save_load_hold
            & (SAVE_LOAD_HOLD_DISCOVERY | SAVE_LOAD_HOLD_REPLACED))
      {
         if (save_items_path_or_pending_is_live(path))
            return true;
         for (i = 0; task_save_files && i < task_save_files->size; i++)
            if (string_is_equal_noncase(task_save_files->elems[i].data, path))
               return true;
      }
      return save_items_core_path_is_live(path);
   }
   if (save_items_path_or_pending_is_live(path))
      return true;
   if (!task_save_files)
      return false;

   for (i = 0; i < task_save_files->size; i++)
      if (string_is_equal_noncase(task_save_files->elems[i].data, path))
         return true;

   state = name_savestate;
   _len  = strlen(state);
   return   _len
         && string_starts_with_case_insensitive(path, state)
         && string_is_equal_noncase(path + _len, ".auto");
}

static int failures = 0;

static void check(bool cond, const char *what)
{
   if (cond)
      printf("  [pass] %s\n", what);
   else
   {
      printf("  [FAIL] %s\n", what);
      failures++;
   }
}

static void test_ownership_window(void)
{
   union string_list_elem_attr attr;

   attr.i = 0;

   printf("ownership window\n");

   /* Before content load there is no list at all. */
   check(!content_savefile_is_live("/home/u/saves/foo.srm"),
         "nothing is owned before the save file list exists");
   check(!content_savefile_is_live(NULL), "a NULL path is not owned");

   task_save_files = string_list_new();
   check(!content_savefile_is_live("/home/u/saves/foo.srm"),
         "nothing is owned while the list is empty");

   string_list_append(task_save_files, "/home/u/saves/foo.srm", attr);
   string_list_append(task_save_files, "/home/u/saves/foo.srm.rtc", attr);

   check(content_savefile_is_live("/home/u/saves/foo.srm"),
         "save RAM of the running content is owned");
   check(content_savefile_is_live("/home/u/saves/foo.srm.rtc"),
         "the inferred RTC path is owned");
   check(content_savefile_is_live("/home/u/SAVES/FOO.SRM"),
         "a path differing only in case is owned");
   check(!content_savefile_is_live("/home/u/saves/bar.srm"),
         "another game's save RAM is not owned");
   check(!content_savefile_is_live("/home/u/saves/foo.sr"),
         "a prefix of an owned path is not owned");
   check(!content_savefile_is_live("/home/u/saves/foo.srm2"),
         "an owned path extended is not owned");
   check(!content_savefile_is_live("/home/u/states/foo.state"),
         "save states are not owned");
   check(!content_savefile_is_live(""), "an empty path is not owned");
   check(content_savefile_is_live("/home/u/states/foo.state.auto"),
         "the session's auto state is owned");
   check(content_savefile_is_live("/home/u/STATES/foo.state.AUTO"),
         "the auto state differing only in case is owned");
   check(!content_savefile_is_live("/home/u/states/foo.state1.auto"),
         "another state's auto file is not owned");
   check(!content_savefile_is_live("/home/u/states/foo.state.auto2"),
         "the auto state extended is not owned");

   /* The deinit chain writes save RAM out and then frees the list, which
    * is what releases the files to the next sync. */
   string_list_free(task_save_files);
   task_save_files = NULL;

   check(!content_savefile_is_live("/home/u/saves/foo.srm"),
         "ownership is released once the list is torn down");
   check(!content_savefile_is_live("/home/u/states/foo.state.auto"),
         "the auto state is released with it");
}

static void test_items_and_hold(void)
{
   union string_list_elem_attr attr;

   attr.i = 0;

   printf("save items and the load hold\n");

   item_file   = "/home/u/saves/foo.flash";
   core_file   = "/home/u/saves/foo/card.mcd";
   orphan_file = "/home/u/saves/old.eep";
   check(content_savefile_is_live("/home/u/SAVES/FOO.FLASH"),
         "a save item's file is owned");
   check(content_savefile_is_live(core_file),
         "a file the core writes itself is owned");
   check(content_savefile_is_live(orphan_file),
         "a departed item's file is owned until its last image is written");
   writer_file = "/home/u/saves/old.sav";
   check(content_savefile_is_live(writer_file),
         "a departed item's file is owned until its writer is freed");

   task_save_files = string_list_new();
   string_list_append(task_save_files, "/home/u/saves/foo.srm", attr);
   save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC;
   check(!content_savefile_is_live("/home/u/saves/foo.srm"),
         "held: save RAM is not owned, nothing loaded it");
   check(!content_savefile_is_live(item_file),
         "held: a save item's file the frontend loads is not owned");
   check(!content_savefile_is_live("/home/u/states/foo.state.auto"),
         "held: the auto state is not owned");
   check(content_savefile_is_live(core_file),
         "held: a file the core writes itself is owned");
   save_load_hold = SAVE_LOAD_HOLD_DISCOVERY;
   check(content_savefile_is_live("/home/u/saves/foo.srm"),
         "discovery: save RAM is owned, discovery may copy into it");
   check(content_savefile_is_live(item_file),
         "discovery: a save item's file is owned");
   check(content_savefile_is_live(orphan_file),
         "discovery: a departed item's file is owned");
   check(!content_savefile_is_live("/home/u/states/foo.state.auto"),
         "discovery: the auto state is not owned");
   save_load_hold = SAVE_LOAD_HOLD_REPLACED;
   check(content_savefile_is_live("/home/u/saves/foo.srm"),
         "Use This Save: save RAM is owned, the job writes it");
   check(content_savefile_is_live(item_file),
         "Use This Save: a save item's file is owned");
   check(!content_savefile_is_live("/home/u/states/foo.state.auto"),
         "Use This Save: the auto state is not owned");
   save_load_hold = 0;
   check(content_savefile_is_live("/home/u/saves/foo.srm"),
         "save RAM is owned once the hold ends");

   string_list_free(task_save_files);
   task_save_files = NULL;
   item_file       = NULL;
   core_file       = NULL;
   orphan_file     = NULL;
   writer_file     = NULL;

   replacing_file  = "/home/u/saves/foo.srm";
   check(content_savefile_is_live("/home/u/SAVES/foo.srm"),
         "a Use This Save job's file is owned with no content");
   save_load_hold  = SAVE_LOAD_HOLD_CLOUD_SYNC;
   check(content_savefile_is_live("/home/u/saves/foo.srm"),
         "held: a Use This Save job's file is owned");
   save_load_hold  = 0;
   replacing_file  = NULL;
   check(!content_savefile_is_live("/home/u/saves/foo.srm"),
         "the job's file is released at its callback");
}

static void test_console_saves(void)
{
   union string_list_elem_attr attr;

   attr.i = 0;

   printf("session consoles\n");

   task_save_files = string_list_new();
   string_list_append(task_save_files, "/home/u/saves/a.srm", attr);
   check(!content_savefile_is_live("/home/u/saves/a (P2).srm"),
         "console 1's save RAM is not owned before it joins the list");

   attr.i = 1 << 28; /* runloop.h's RUNLOOP_CONSOLE_MEMORY(1, 0) */
   string_list_append(task_save_files, "/home/u/saves/a (P2).srm", attr);
   check(content_savefile_is_live("/home/u/saves/A (P2).SRM"),
         "console 1's save RAM is owned while the list exists");
   check(content_savefile_is_live("/home/u/saves/a.srm"),
         "console 0's is owned beside it");

   string_list_free(task_save_files);
   task_save_files = NULL;

   check(!content_savefile_is_live("/home/u/saves/a (P2).srm"),
         "console 1's ownership is released once the list is torn down");
}

static void test_manifest_key_lookup(void)
{
   cloud_manifest_t *manifest;
   size_t            idx;

   printf("manifest key lookup\n");

   manifest = (cloud_manifest_t*)calloc(1, sizeof(*manifest));
   if (!manifest)
   {
      printf("  [FAIL] out of memory\n");
      failures++;
      return;
   }

   /* Manifests are sorted by portable key. */
   cloud_manifest_append(manifest, "/home/u/saves/foo.srm",     "saves/foo.srm",     NULL);
   cloud_manifest_append(manifest, "/home/u/saves/foo.srm.bak", "saves/foo.srm.bak", NULL);
   cloud_manifest_append(manifest, "/home/u/states/foo.srm",    "states/foo.srm",    NULL);

   idx = (size_t)-1;
   check(cloud_manifest_search(manifest, "saves/foo.srm", &idx) && idx == 0,
         "a key resolves to its own entry, not the longer one sharing its prefix");

   idx = (size_t)-1;
   check(cloud_manifest_search(manifest, "saves/foo.srm.bak", &idx) && idx == 1,
         "the longer key resolves to itself");

   idx = (size_t)-1;
   check(cloud_manifest_search(manifest, "states/foo.srm", &idx) && idx == 2,
         "an identical basename under another directory resolves to itself");

   check(!cloud_manifest_search(manifest, "saves/absent.srm", &idx),
         "a key with no entry is not found");
   check(!cloud_manifest_search(manifest, "saves/foo", &idx)
         && !cloud_manifest_search(manifest, "foo.srm", &idx),
         "a key with no entry is not taken for one it is a part of");
   check(!cloud_manifest_search(NULL, "saves/foo.srm", &idx),
         "a NULL manifest is handled, so the carry-forward needs no guard");

   cloud_manifest_free(manifest);
}


static void test_unlistable_directory_is_not_empty(void)
{
   struct dir_listing *list;
   char                empty_dir[] = "/tmp/cs_empty_XXXXXX";

   printf("directory listing\n");

   /* The manifest builder acts on the difference between these two.
    * An empty directory is a statement - every file that used to be
    * here is gone - and the diff answers it by removing the server's
    * copies. A directory that could not be read is not that statement,
    * so it has to be distinguishable or the sync deletes data over a
    * missing mount point or an unset path. */
   list = dir_paths_new("/tmp/cs_no_such_directory_here", NULL,
         false, true, true, true);
   check(list == NULL,
         "a root that cannot be opened is reported as failure, not as empty");
   if (list)
      dir_listing_free(list);

   if (!mkdtemp(empty_dir))
   {
      printf("  [FAIL] could not create a temporary directory\n");
      failures++;
      return;
   }

   list = dir_paths_new(empty_dir, NULL, false, true, true, true);
   check(list != NULL, "an empty directory lists successfully");
   if (list)
   {
      check(list->size == 0, "an empty directory lists no entries");
      dir_listing_free(list);
   }

   rmdir(empty_dir);
}

int main(void)
{
   test_ownership_window();
   test_console_saves();
   test_items_and_hold();
   test_manifest_key_lookup();
   test_unlistable_directory_is_not_empty();

   if (failures)
   {
      printf("FAILED: %d\n", failures);
      return 1;
   }

   printf("all checks passed\n");
   return 0;
}
