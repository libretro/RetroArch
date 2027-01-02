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
 *      reads as owned.  A false negative here is the data loss.
 *
 *   2. cloud_manifest_search() resolves a full portable manifest key to its
 *      own entry even where a longer key shares it as a prefix.  The
 *      carry-forward in task_cloudsync.c uses it to recover the hash the
 *      last sync recorded, and settling on a neighbouring entry would
 *      write the wrong hash into the local manifest - which is exactly
 *      the state that makes the next diff miss the difference.
 *
 * content_savefile_is_live() reads save.c's file-static lists, every
 * session console's, so the predicate is copied below rather than
 * linked, with the state name a stand-in.  If save.c amends it, the copy
 * here must follow.
 * cloud_manifest_search() is the real one.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../../savefile_list.h"
#include "../../../tasks/task_cloudsync_manifest.h"
#include <lists/dir_list.h>
#include <string/stdstring.h>
#include "../../sample_fixture.h"

/* Stands in for the file-static list in save.c, which
 * path_init_savefile_new() creates at content load and
 * path_deinit_savefile() frees once save RAM has been written out. */
static struct savefile_list *task_save_files = NULL;

/* As runloop.h */
#define RUNLOOP_CONSOLES 4

/* Stand in for save.c's accessor: a session's consoles 1+ each hold a
 * list of their own, and none has a record outside a session. */
static struct savefile_list *console_save_files[RUNLOOP_CONSOLES];
static unsigned save_console_records;

static unsigned save_console_end(void)
{
   return save_console_records ? RUNLOOP_CONSOLES : 1;
}

static struct savefile_list **save_console_files(unsigned console)
{
   return console ? &console_save_files[console] : &task_save_files;
}

/* Stands in for runloop_state_get_ptr()->name.savestate. */
static const char *name_savestate = "/home/u/states/foo.state";

/* Copy of save.c::content_savefile_is_live(). */
static bool content_savefile_is_live(const char *path)
{
   size_t i;
   unsigned console;
   const char *state, *rest;
   struct savefile_list **files;

   if (!task_save_files || string_is_empty(path))
      return false;

   for (console = 0; console < save_console_end(); console++)
      if ((files = save_console_files(console)) && *files)
         for (i = 0; i < (*files)->count; i++)
            if (     (rest = savefile_path_after(path, savefile_list_path(*files, i)))
                  && !*rest)
               return true;

   state = name_savestate;
   return   *state
         && (rest = savefile_path_after(path, state))
         && string_is_equal_noncase(rest, ".auto");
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
   printf("ownership window\n");

   /* Before content load there is no list at all. */
   check(!content_savefile_is_live("/home/u/saves/foo.srm"),
         "nothing is owned before the save file list exists");
   check(!content_savefile_is_live(NULL), "a NULL path is not owned");

   task_save_files = (struct savefile_list*)calloc(1, sizeof(struct savefile_list));
   check(!content_savefile_is_live("/home/u/saves/foo.srm"),
         "nothing is owned while the list is empty");

   savefile_list_append(&task_save_files, "/home/u/saves/foo.srm", 0);
   savefile_list_append(&task_save_files, "/home/u/saves/foo.srm.rtc", 0);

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
         "the content's auto state is owned");
   check(content_savefile_is_live("/home/u/STATES/foo.state.AUTO"),
         "the auto state differing only in case is owned");
   check(!content_savefile_is_live("/home/u/states/foo.state1.auto"),
         "another state's auto file is not owned");
   check(!content_savefile_is_live("/home/u/states/foo.state.auto2"),
         "the auto state extended is not owned");
   check(!content_savefile_is_live("/home/u/states/foo"),
         "a prefix of the state name is not owned");

   /* The deinit chain writes save RAM out and then frees the list, which
    * is what releases the files to the next sync. */
   free(task_save_files);
   task_save_files = NULL;

   check(!content_savefile_is_live("/home/u/saves/foo.srm"),
         "ownership is released once the list is torn down");
   check(!content_savefile_is_live("/home/u/states/foo.state.auto"),
         "the auto state is released with it");
}

/* The names of the running content mix separators on Windows, where a
 * directory set with one kind is joined with the other */
static void test_separators(void)
{
   static const struct { const char *path; const char *what; bool owned; } t[] = {
      { "C:\\RA\\states\\core\\foo.state.auto", "the auto state, backslashes", true },
      { "C:/RA/states/core/foo.state.auto", "the auto state, slashes", true },
      { "c:/ra\\STATES/core\\foo.state.auto", "the auto state, mixed and in another case", true },
      { "C:\\RA\\saves\\foo.srm", "the save, backslashes", true },
      { "C:/RA/saves/foo.srm", "the save, slashes", true },
      { "C:\\RA\\states\\core\\bar.state.auto", "another content's auto state", false },
      { "C:\\RA\\states\\core.foo.state.auto", "another character for a separator", false },
      { "C:\\RA\\states\\core\\\\foo.state.auto", "a separator more", false },
      { "C:\\RA\\states\\core\\foo.state", "the state itself", false },
      { "C:\\RA\\saves\\foo.srm2", "the save extended", false } };
   const char *state = name_savestate;
   unsigned    i;

   printf("separators\n");
   name_savestate  = "C:\\RA\\states/core\\foo.state";
   task_save_files = (struct savefile_list*)calloc(1, sizeof(struct savefile_list));
   savefile_list_append(&task_save_files, "C:\\RA/saves\\foo.srm", 0);
#ifdef _WIN32
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
      check(content_savefile_is_live(t[i].path) == t[i].owned, t[i].what);
#else
   /* a backslash is a character of the name like any other */
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
      check(!content_savefile_is_live(t[i].path), t[i].what);
#endif
   check(content_savefile_is_live("C:\\RA\\states/core\\foo.state.auto")
         && content_savefile_is_live("C:\\RA/saves\\foo.srm"),
         "the names as they are");
   free(task_save_files);
   task_save_files = NULL;
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
      if (content_savefile_is_live(t[i].path))
         break;
   check(i == sizeof(t) / sizeof(t[0]), "none is owned once the content is closed");
   name_savestate  = state;
}

static void test_console_saves(void)
{
   printf("session consoles\n");

   task_save_files = (struct savefile_list*)calloc(1, sizeof(struct savefile_list));
   savefile_list_append(&task_save_files, "/home/u/saves/a.srm", 0);
   console_save_files[1] = (struct savefile_list*)calloc(1, sizeof(struct savefile_list));
   save_console_records  = 1;
   savefile_list_append(&console_save_files[1],
         "/home/u/saves/a (P2).srm", 0);

   check(content_savefile_is_live("/home/u/saves/A (P2).SRM"),
         "console 1's save RAM is owned while its list exists");
   check(content_savefile_is_live("/home/u/saves/a.srm"),
         "console 0's is owned beside it");

   free(console_save_files[1]);
   console_save_files[1] = NULL;
   save_console_records  = 0;

   check(!content_savefile_is_live("/home/u/saves/a (P2).srm"),
         "console 1's ownership is released once its list is torn down");

   free(task_save_files);
   task_save_files = NULL;
}

static void test_manifest_key_lookup(void)
{
   cloud_manifest_t *manifest;
   size_t       idx;

   printf("manifest key lookup\n");

   manifest = (cloud_manifest_t*)calloc(1, sizeof(*manifest));
   if (!manifest)
   {
      printf("  [FAIL] out of memory\n");
      failures++;
      return;
   }

   /* Manifests are sorted by portable key. */
   cloud_manifest_append(manifest, "/home/u/saves/foo.srm", "saves/foo.srm", NULL);
   cloud_manifest_append(manifest, "/home/u/saves/foo.srm.bak", "saves/foo.srm.bak", NULL);
   cloud_manifest_append(manifest, "/home/u/states/foo.srm", "states/foo.srm", NULL);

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
   char                empty_dir[256];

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

   if (!sample_fixture_make(empty_dir, sizeof(empty_dir), "cs_empty"))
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

   sample_fixture_remove(empty_dir);
}

int main(void)
{
   test_ownership_window();
   test_separators();
   test_console_saves();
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
