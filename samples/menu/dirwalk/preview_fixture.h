/* Deterministic network-style directory: park the worker after a preview
 * can be published, then let the test finish or cancel it. */
#ifndef MENU_PREVIEW_FIXTURE_H
#define MENU_PREVIEW_FIXTURE_H

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <libretro.h>
#include <retro_dirent.h>
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <queues/task_queue.h>

#define PREVIEW_FIXTURE_PATH "smb://preview.test/share"
#ifndef PREVIEW_FIXTURE_COUNT
#define PREVIEW_FIXTURE_COUNT 1024
#endif

static retro_eventcount_t preview_fixture_event;
static retro_atomic_int_t preview_fixture_blocked;
static retro_atomic_int_t preview_fixture_release;
static retro_atomic_int_t preview_fixture_closed;
static retro_atomic_int_t preview_fixture_timeout;
static struct retro_vfs_interface preview_fixture_vfs;
static bool preview_fixture_duplicate_names;
static bool preview_fixture_case_pair;
static bool preview_fixture_nested;
static bool preview_fixture_pause_open;
static bool preview_fixture_fail_open;
static bool preview_fixture_changed;
static struct
{
   unsigned pos;
   char name[64];
   bool child;
} preview_fixture_dir;

static bool preview_fixture_wait(retro_atomic_int_t *flag)
{
   while (!retro_atomic_load_acquire_int(flag))
   {
      int key = retro_eventcount_prepare_wait(&preview_fixture_event);
      if (retro_atomic_load_acquire_int(flag))
      {
         retro_eventcount_cancel_wait(&preview_fixture_event);
         break;
      }
      if (!retro_eventcount_commit_wait_deadline(&preview_fixture_event, key, 5000000))
         return false;
   }
   return true;
}

static struct retro_vfs_dir_handle *RETRO_CALLCONV preview_fixture_open(
      const char *path, bool hidden)
{
   (void)hidden;
   if (strcmp(path, PREVIEW_FIXTURE_PATH)
         && (!preview_fixture_nested
            || strncmp(path, PREVIEW_FIXTURE_PATH "/", sizeof(PREVIEW_FIXTURE_PATH))))
      return NULL;
   if (preview_fixture_pause_open)
   {
      preview_fixture_pause_open = false;
      retro_atomic_store_release_int(&preview_fixture_blocked, 1);
      retro_eventcount_notify(&preview_fixture_event);
      if (!preview_fixture_wait(&preview_fixture_release))
      {
         retro_atomic_store_release_int(&preview_fixture_timeout, 1);
         return NULL;
      }
   }
   if (preview_fixture_fail_open)
      return NULL;
   preview_fixture_dir.pos = 0;
   preview_fixture_dir.child = strcmp(path, PREVIEW_FIXTURE_PATH) != 0;
   return (struct retro_vfs_dir_handle*)&preview_fixture_dir;
}

static bool RETRO_CALLCONV preview_fixture_read(struct retro_vfs_dir_handle *dir)
{
   unsigned pos = preview_fixture_dir.pos;
   (void)dir;
   if (pos == 300)
   {
      retro_atomic_store_release_int(&preview_fixture_blocked, 1);
      retro_eventcount_notify(&preview_fixture_event);
      if (!preview_fixture_wait(&preview_fixture_release))
      {
         retro_atomic_store_release_int(&preview_fixture_timeout, 1);
         return false;
      }
   }
   if (pos >= (preview_fixture_dir.child ? 4 : PREVIEW_FIXTURE_COUNT)) return false;
   snprintf(preview_fixture_dir.name, sizeof(preview_fixture_dir.name),
         "%c_%04u.rom", pos < 256 ? 'z' : 'a', pos);
   if (preview_fixture_nested && !preview_fixture_dir.child
         && pos == PREVIEW_FIXTURE_COUNT / 2)
      strcpy(preview_fixture_dir.name, "a_0000.PnG");
   if (preview_fixture_dir.child)
      snprintf(preview_fixture_dir.name, sizeof(preview_fixture_dir.name),
            "child_%04u.rom", pos);
   if (preview_fixture_changed && !preview_fixture_dir.child
         && pos == PREVIEW_FIXTURE_COUNT - 1)
      strcpy(preview_fixture_dir.name, "fresh.rom");
   if (preview_fixture_case_pair && pos == 255)
      strcpy(preview_fixture_dir.name, "Z_0017.rom");
   if (preview_fixture_duplicate_names && pos == PREVIEW_FIXTURE_COUNT - 7)
      strcpy(preview_fixture_dir.name, "LICENSE");
   if (preview_fixture_duplicate_names && pos == PREVIEW_FIXTURE_COUNT - 6)
      strcpy(preview_fixture_dir.name, "LICENSE.rom");
   if (preview_fixture_duplicate_names && pos == PREVIEW_FIXTURE_COUNT - 5)
      strcpy(preview_fixture_dir.name, "README");
   /* Both stems hash to 0x7c7d87ce with FNV-1a. Neither needs a hint. */
   if (preview_fixture_duplicate_names && pos == PREVIEW_FIXTURE_COUNT - 4)
      strcpy(preview_fixture_dir.name, "a_v4s32c.rom");
   if (preview_fixture_duplicate_names && pos == PREVIEW_FIXTURE_COUNT - 3)
      strcpy(preview_fixture_dir.name, "a_long-ekpd93.rom");
   if (preview_fixture_duplicate_names && pos >= PREVIEW_FIXTURE_COUNT - 2)
      snprintf(preview_fixture_dir.name, sizeof(preview_fixture_dir.name),
            "a_001same.%s", pos == PREVIEW_FIXTURE_COUNT - 2 ? "rom" : "bin");
   preview_fixture_dir.pos++;
   return true;
}

static const char *RETRO_CALLCONV preview_fixture_name(struct retro_vfs_dir_handle *dir)
{
   (void)dir;
   return preview_fixture_dir.name;
}

static bool RETRO_CALLCONV preview_fixture_is_dir(struct retro_vfs_dir_handle *dir)
{
   (void)dir;
   return preview_fixture_nested && !preview_fixture_dir.child
      && preview_fixture_dir.pos <= PREVIEW_FIXTURE_COUNT / 2;
}

static int RETRO_CALLCONV preview_fixture_close(struct retro_vfs_dir_handle *dir)
{
   (void)dir;
   retro_atomic_store_release_int(&preview_fixture_closed, 1);
   retro_eventcount_notify(&preview_fixture_event);
   return 0;
}

static bool preview_fixture_start(void)
{
   struct retro_vfs_interface_info info;
   memset(&preview_fixture_vfs, 0, sizeof(preview_fixture_vfs));
   preview_fixture_duplicate_names = false;
   preview_fixture_case_pair = false;
   preview_fixture_nested = preview_fixture_pause_open = false;
   preview_fixture_fail_open = preview_fixture_changed = false;
   retro_atomic_store_release_int(&preview_fixture_blocked, 0);
   retro_atomic_store_release_int(&preview_fixture_release, 0);
   retro_atomic_store_release_int(&preview_fixture_closed, 0);
   retro_atomic_store_release_int(&preview_fixture_timeout, 0);
   if (!retro_eventcount_init(&preview_fixture_event)) return false;
   preview_fixture_vfs.opendir = preview_fixture_open;
   preview_fixture_vfs.readdir = preview_fixture_read;
   preview_fixture_vfs.dirent_get_name = preview_fixture_name;
   preview_fixture_vfs.dirent_is_dir = preview_fixture_is_dir;
   preview_fixture_vfs.closedir = preview_fixture_close;
   info.required_interface_version = 3;
   info.iface = &preview_fixture_vfs;
   dirent_vfs_init(&info);
   return true;
}

static void preview_fixture_resume(void)
{
   retro_atomic_store_release_int(&preview_fixture_release, 1);
   retro_eventcount_notify(&preview_fixture_event);
}

static bool preview_fixture_finish(void)
{
   struct retro_vfs_interface_info info;
   bool ok;
   preview_fixture_resume();
   ok = task_queue_wait_timeout(NULL, NULL, 5000000);
   info.required_interface_version = 0;
   info.iface = NULL;
   dirent_vfs_init(&info);
   retro_eventcount_free(&preview_fixture_event);
   return ok && retro_atomic_load_acquire_int(&preview_fixture_closed)
         && !retro_atomic_load_acquire_int(&preview_fixture_timeout);
}
#endif
