/* retro_dirent_error() once retro_readdir() has returned false: true
 * when the folder could not be read to its end, false at its end.
 *
 *   dir_list_midway_error - for a folder whose read fails part-way
 *                           dir_paths_new() returns NULL, the
 *                           resumable walk says it is incomplete and
 *                           dir_list_visit_children() returns false.
 *   dir_list_subfolder    - the same for a subfolder of a recursive
 *                           listing; one that cannot be opened is
 *                           skipped and the rest is complete.
 *
 * Built with -DPS2 (vfs_readdir_error_test_ps2) a folder read to its
 * end is never an error, whatever errno says there.
 *
 * vfs_implementation.c is compiled into this file so that a test can
 * break a handle underneath the next read, as a failing disk would. */

/* The *_impl functions and the VFS interface's callbacks share a
 * handle type only under VFS_FRONTEND, as in file_stream.c. */
#define VFS_FRONTEND

#include <retro_posix_source.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#include <dirent.h>
#endif

#if defined(PS2)
/* A libc that leaves errno set at the end of a folder too */
static struct dirent *test_readdir(DIR *dir)
{
   struct dirent *ent = readdir(dir);
   if (!ent)
      errno = EIO;
   return ent;
}
#define readdir test_readdir
#endif

/* dir_list opens and reads through the wrappers below */
#define retro_vfs_opendir_impl test_real_opendir
#define retro_vfs_readdir_impl test_real_readdir
#include "../../../vfs/vfs_implementation.c"
#undef retro_vfs_opendir_impl
#undef retro_vfs_readdir_impl

#include <retro_dirent.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <streams/file_stream.h>

static int failures;

#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static const char *dir_name = "readdir_error_dir";
static const char *files[]  = {
   "readdir_error_dir/a.bin",
   "readdir_error_dir/b.bin",
   "readdir_error_dir/c.bin"
};

static void break_handle(struct RDIR *rdir)
{
   struct retro_vfs_dir_handle *h = (struct retro_vfs_dir_handle*)rdir;
#if defined(_WIN32)
   FindClose(h->directory);
   h->directory = INVALID_HANDLE_VALUE;
#else
   close(dirfd(h->directory));
#endif
}

/* The read before which the wrapper breaks the handle; -1 for none */
static int  break_at = -1;
static int  reads;
/* Only the reads of sub_name count */
static bool break_sub;
static bool refuse_sub;

libretro_vfs_implementation_dir *retro_vfs_opendir_impl(const char *name,
      bool include_hidden)
{
   if (refuse_sub && !strcmp(path_basename(name), "sub"))
      return NULL;
   return test_real_opendir(name, include_hidden);
}

bool retro_vfs_readdir_impl(libretro_vfs_implementation_dir *rdir)
{
   if (     (!break_sub || !strcmp(path_basename(rdir->orig_path), "sub"))
         && reads++ == break_at)
      break_handle((struct RDIR*)rdir);
   return test_real_readdir(rdir);
}

static bool count_child(void *ctx, const char *path, bool is_dir)
{
   (void)path;
   (void)is_dir;
   ++*(unsigned*)ctx;
   return true;
}

static unsigned read_all(struct RDIR *rdir)
{
   unsigned n = 0;
   while (retro_readdir(rdir))
      n++;
   return n;
}

#if !defined(PS2)
static const char *sub_name = "readdir_error_dir/sub";
static const char *sub_file = "readdir_error_dir/sub/d.bin";

/* The tree is a.bin, b.bin, c.bin and sub/d.bin */
static void sub_lane(bool complete, size_t files_seen)
{
   struct dir_listing  walk = {0};
   struct dir_listing *list;
   dir_list_iter_t    *iter;

   reads = 0;
   list  = dir_paths_new(dir_name, NULL, false, true, false, true);
   CHECK((list != NULL) == complete);
   dir_listing_free(list);
   reads = 0;
   iter  = dir_paths_iter_new(dir_name, NULL, false, true, false, true, &walk);
   CHECK(iter && dir_list_iter_step(iter, NULL, NULL) == 1);
   CHECK(dir_list_iter_incomplete(iter) == !complete);
   CHECK(walk.size == files_seen);
   dir_list_iter_free(iter);
   dir_listing_clear(&walk);
}
#endif

int main(void)
{
   struct RDIR        *rdir;
   struct dir_listing *list;
   struct dir_listing  walk = {0};
   dir_list_iter_t    *iter;
   unsigned            visited = 0;
   unsigned            i;

   path_mkdir(dir_name);
   for (i = 0; i < 3; i++)
      CHECK(filestream_write_file(files[i], "x", 1));

   /* read to its end */
   CHECK((rdir = retro_opendir_include_hidden(dir_name, true)) != NULL);
   if (rdir)
   {
      CHECK(!retro_dirent_error(rdir));
      CHECK(read_all(rdir) >= 3);
      CHECK(!retro_dirent_error(rdir));
      retro_closedir(rdir);
   }

#if !defined(PS2)
   /* the handle fails under a read: after the entry FindFirstFile
    * holds on Win32; elsewhere before the first read, since a libc
    * that saw the end in its first refill (Apple's) reads no more */
   CHECK((rdir = retro_opendir_include_hidden(dir_name, true)) != NULL);
   if (rdir)
   {
#if defined(_WIN32)
      CHECK(retro_readdir(rdir));
#endif
      break_handle(rdir);
      read_all(rdir);
      CHECK(retro_dirent_error(rdir));
      retro_closedir(rdir);
   }

   /* dir_list_midway_error: as above, under dir_list */
#if defined(_WIN32)
   break_at = 1;
#else
   break_at = 0;
#endif
   reads = 0;
   list  = dir_paths_new(dir_name, NULL, false, true, false, false);
   CHECK(!list);
   dir_listing_free(list);
   reads = 0;
   CHECK(!dir_paths_initialize(&walk, dir_name, NULL, false, true,
         false, false));
   dir_listing_clear(&walk);
   reads = 0;
   iter  = dir_paths_iter_new(dir_name, NULL, false, true, false, false, &walk);
   CHECK(iter && !dir_list_iter_incomplete(iter)
         && dir_list_iter_step(iter, NULL, NULL) == 1
         && dir_list_iter_incomplete(iter));
   dir_list_iter_free(iter);
   dir_listing_clear(&walk);
   reads = 0;
   CHECK(!dir_list_visit_children(dir_name, true, count_child, &visited));

   /* dir_list_subfolder */
   path_mkdir(sub_name);
   CHECK(filestream_write_file(sub_file, "x", 1));
   break_sub  = true;
   sub_lane(false, 3);
   break_sub  = false;
   break_at   = -1;
   refuse_sub = true;
   sub_lane(true, 3);
   refuse_sub = false;
   sub_lane(true, 4);
   filestream_delete(sub_file);
   filestream_delete(sub_name);
#endif
   list = dir_paths_new(dir_name, NULL, false, true, false, false);
   CHECK(list && list->size == 3);
   dir_listing_free(list);
   iter = dir_paths_iter_new(dir_name, NULL, false, true, false, false, &walk);
   CHECK(iter && dir_list_iter_step(iter, NULL, NULL) == 1
         && !dir_list_iter_incomplete(iter) && walk.size == 3);
   dir_list_iter_free(iter);
   dir_listing_clear(&walk);
   visited = 0;
   CHECK(dir_list_visit_children(dir_name, true, count_child, &visited)
         && visited == 3);

   for (i = 0; i < 3; i++)
      filestream_delete(files[i]);
   filestream_delete(dir_name);

   puts(failures ? "FAIL vfs_readdir_error_test" : "PASS vfs_readdir_error_test");
   return failures ? 1 : 0;
}
