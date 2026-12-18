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

static void install_ranges(void)
{
   file_archive_plan_t plan;
   size_t tail = file_archive_tail_size(0);
   int64_t len;
   void *data;
   uint8_t *bytes;
   unsigned i;
   assert(filestream_read_file("new.zip", &data, &len));
   bytes = (uint8_t*)data;
   assert(tail && tail < (size_t)len);
   assert(!file_archive_plan(0, bytes + len - 22, 22, len, &plan));
   assert(file_archive_plan(0, bytes + len - tail, tail, len, &plan));
   assert(plan.count == 1 && plan.length == (size_t)len);
   for (i = 0; i < plan.count; i++)
   {
      file_archive_range_t r = plan.ranges[i];
      assert(r.start < r.end && r.end - r.start < 256);
      memcpy(plan.bytes + r.start, bytes + r.start, r.end - r.start);
   }
   assert(!memcmp(plan.bytes, bytes, len));
   free(data);
   assert(file_archive_install_take(0, "assets", "bundle.zip", plan.bytes,
            plan.length, 1, "\"tag\""));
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
   assert(old);
   install_ranges();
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
   assert(count == 4);
   file_archive_mount(0, NULL, NULL);
   assert(!path_is_valid("assets/menu/icon"));
   assert(path_get_size(path) == 5);
   return 0;
}
