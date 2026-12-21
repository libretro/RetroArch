/* Compile with the Win32 VFS and -DHAVE_MTP_WIN32. With no arguments
 * this probes the build gate. Optionally pass an mtp:// directory and
 * the basename of a nonempty file on the device to check reading it. */
#include <vfs/vfs_implementation.h>
#include <vfs/vfs_mtp.h>
#include <string.h>
#include <stdio.h>

#if defined(TEST_MTP_DISABLED) && defined(VFS_HAVE_MTP)
#error MTP enabled on an unsupported target
#endif

int main(int argc, char **argv)
{
#ifdef VFS_HAVE_MTP
   libretro_vfs_implementation_dir *dir;
   libretro_vfs_implementation_file *file;
   char path[4096], a[64], b[64];
   int64_t n, size;
   int found = 0;
   if (!vfs_mtp_shell_path(path, sizeof(path), "This PC\\Phone\\Internal storage")
         || strcmp(path, "mtp://Phone/Internal storage")
         || !vfs_mtp_shell_path(path, sizeof(path), "My Computer\\Phone")
         || strcmp(path, "mtp://Phone")
         || vfs_mtp_shell_path(path, 8, "This PC\\Phone")
         || vfs_mtp_shell_path(path, sizeof(path), "C:\\Games"))
      return 1;
   if (argc == 1)
      return 0;
   if (argc != 3 || strncmp(argv[1], "mtp://", 6)
         || strlen(argv[1]) + strlen(argv[2]) + 2 > sizeof(path)
         || !(retro_vfs_stat_impl(argv[1], NULL) & RETRO_VFS_STAT_IS_DIRECTORY))
      return 2;
   if (!(dir = retro_vfs_opendir_impl(argv[1], false)))
      return 3;
   while (retro_vfs_readdir_impl(dir))
      if (!retro_vfs_dirent_is_dir_impl(dir)
            && !strcmp(retro_vfs_dirent_get_name_impl(dir), argv[2]))
         found = 1;
   retro_vfs_closedir_impl(dir);
   if (!found)
      return 4;
   snprintf(path, sizeof(path), "%s/%s", argv[1], argv[2]);
   if (!(retro_vfs_stat_64_impl(path, &size) & RETRO_VFS_STAT_IS_READONLY)
         || size <= 0 || !(file = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ, 0)))
      return 5;
   n = retro_vfs_file_read_impl(file, a, sizeof(a));
   if (n <= 0 || retro_vfs_file_size_impl(file) != size
         || retro_vfs_file_seek_impl(file, 0, RETRO_VFS_SEEK_POSITION_START) != 0
         || retro_vfs_file_read_impl(file, b, sizeof(b)) != n
         || memcmp(a, b, (size_t)n))
   {
      retro_vfs_file_close_impl(file);
      return 6;
   }
   return retro_vfs_file_close_impl(file);
#else
   return 0;
#endif
}
