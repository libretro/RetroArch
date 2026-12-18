/* Run via test.py in a fresh temporary directory. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <file/archive_mount.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <retro_dirent.h>

static bool install(const char *path)
{
   void *data;
   int64_t len;
   bool ok;
   assert(filestream_read_file(path, &data, &len));
   ok = file_archive_install_take(0, "assets", "bundle.zip", data, len, 1, "\"tag\"");
   return ok;
}

int main(void)
{
   const char *path = "assets/menu/profile";
   struct RDIR *dir;
   RFILE *old;
   char bytes[3];
   char tag[128];
   void *data;
   int64_t size;
   unsigned count = 0;

   assert(install("old.zip"));
   assert(path_is_directory("assets/menu"));
   old = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, 0);
   assert(old && install("new.zip"));
   assert(!install("bad.zip"));
   assert(filestream_read(old, bytes, 3) == 3 && !memcmp(bytes, "old", 3));
   filestream_close(old);

   file_archive_mount(0, "assets", "bundle.zip");
   assert(file_archive_validator(0, "assets", "bundle.zip", 1, tag, sizeof(tag)));
   assert(!strcmp(tag, "\"tag\""));
   assert(!file_archive_validator(0, "assets", "bundle.zip", 2, tag, sizeof(tag)));
   assert(!path_is_valid("assets/menu/old"));
   assert(path_is_valid("assets/menu/new"));
   assert(filestream_read_file(path, &data, &size));
   assert(size == 3 && !memcmp(data, "new", 3));
   free(data);

   assert(path_mkdir("assets/menu"));
   assert(filestream_write_file(path, "loose", 5));
   assert(path_get_size(path) == 5);
   dir = retro_opendir("assets/menu");
   assert(dir);
   while (retro_readdir(dir))
      if (!retro_dirent_is_dir(dir, NULL))
         count++;
   retro_closedir(dir);
   assert(count == 3);
   file_archive_mount(0, NULL, NULL);
   assert(!path_is_valid("assets/menu/icon"));
   assert(path_get_size(path) == 5);
   return 0;
}
