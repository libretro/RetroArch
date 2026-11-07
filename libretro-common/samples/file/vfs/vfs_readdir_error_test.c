/* retro_dirent_error() once retro_readdir() has returned false: true
 * when the folder could not be read to its end, false at its end.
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

#include "../../../vfs/vfs_implementation.c"

#include <retro_dirent.h>
#include <file/file_path.h>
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

static unsigned read_all(struct RDIR *rdir)
{
   unsigned n = 0;
   while (retro_readdir(rdir))
      n++;
   return n;
}

int main(void)
{
   struct RDIR *rdir;
   unsigned     i;
#if !defined(PS2)
#endif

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

#endif
   for (i = 0; i < 3; i++)
      filestream_delete(files[i]);
   filestream_delete(dir_name);

   puts(failures ? "FAIL vfs_readdir_error_test" : "PASS vfs_readdir_error_test");
   return failures ? 1 : 0;
}
