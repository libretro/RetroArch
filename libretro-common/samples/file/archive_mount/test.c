/* Run via test.py in a fresh temporary directory. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <file/archive_mount.h>
#include <retro_miscellaneous.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <streams/data_transfer_file.h>
#include <retro_dirent.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

static bool install(const char *path)
{
   void *data;
   int64_t len;
   bool ok;
   assert(filestream_read_file(path, &data, &len));
   ok = file_archive_install_take(0, "assets", "bundle.zip", data, len, 1, "\"tag\"");
   return ok;
}

static void check_batch(void)
{
   static const char *bad[] = {
      "damaged-0.zip", "damaged-31.zip", "damaged-large.zip"
   };
   unsigned i;
   void *data;
   int64_t len;
   assert(filestream_read_file("batch.zip", &data, &len));
   assert(file_archive_install_take(0, "assets", "batch.zip", data, len, 1, NULL));
   assert(path_get_size("assets/batch/large") == 512 * 1024);
   assert(path_get_size("assets/batch/empty") == 0);
   assert(path_get_size("assets/batch/short") == 5);
   for (i = 0; i < sizeof(bad) / sizeof(*bad); i++)
   {
      assert(filestream_read_file(bad[i], &data, &len));
      assert(!file_archive_install_take(0, "assets", "batch.zip", data, len, 1, NULL));
      assert(path_get_size("assets/batch/31") == 16384);
   }
   assert(!path_is_valid("assets/batch.zip.delta"));
   file_archive_mount(0, NULL, NULL);
}

static void read_changed_icon(void *ud)
{
   int64_t len;
   void *data;
   assert(filestream_read_file("assets/icons/007", &data, &len));
   assert(len == 8192 && *(char*)data == *(const char*)ud);
   free(data);
}

static void check_directory_delta(void)
{
   int64_t len;
   void *data;
   char tag[32];
   assert(filestream_read_file("updated.zip", &data, &len));
   assert(file_archive_install_take(0, "assets", "icons.zip", data, len, 1, "\"icons\""));
   assert(file_archive_validator(0, "assets", "icons.zip", 1, tag, sizeof(tag)));
   assert(!strcmp(tag, "\"icons\""));
   len = path_get_size("assets/icons.zip.delta");
   assert(len > 0 && len < 256);
   file_archive_mount(0, NULL, NULL);
   file_archive_mount(0, "assets", "icons.zip");
   /* Replacing a pending mount must join it even without a reader. */
   file_archive_mount(0, NULL, NULL);
   file_archive_mount(0, "assets", "icons.zip");
#ifdef HAVE_THREADS
   {
      unsigned i;
      sthread_t *readers[4];
      for (i = 0; i < 4; i++)
      {
         readers[i] = sthread_create(read_changed_icon, (void*)"b");
         assert(readers[i]);
      }
      for (i = 0; i < 4; i++)
         sthread_join(readers[i]);
   }
#endif
   assert(file_archive_validator(0, "assets", "icons.zip", 1, tag, sizeof(tag)));
   assert(!strcmp(tag, "\"icons\""));
   read_changed_icon((void*)"b");
   assert(filestream_read_file("assets/icons/511", &data, &len));
   assert(len == 8192 && *(char*)data == 'a');
   free(data);
   file_archive_mount(0, NULL, NULL);
   /* Damage the target checksum. The first read must see the base. */
   assert(filestream_read_file("assets/icons.zip.delta", &data, &len));
   ((uint8_t*)data)[8] ^= 1;
   assert(filestream_write_file("assets/icons.zip.delta", data, len));
   free(data);
   file_archive_mount(0, "assets", "icons.zip");
   read_changed_icon((void*)"a");
   assert(!file_archive_validator(0, "assets", "icons.zip", 1, tag, sizeof(tag)));
   file_archive_mount(0, NULL, NULL);
}

static void check_reordered(void)
{
   file_archive_plan_t plan;
   size_t tail;
   int64_t len;
   void *data;
   file_archive_range_t r;
   char tag[32];
   file_archive_mount(0, "assets", "ordered.zip");
   tail = file_archive_tail_size(0);
   assert(filestream_read_file("reordered.zip", &data, &len));
   assert(tail && tail < (size_t)len);
   assert(file_archive_plan(0, (uint8_t*)data + len - tail, tail, len, &plan));
   assert(plan.count == 1 && plan.length == (size_t)len);
   r = plan.ranges[0];
   assert(r.start < r.end && r.end - r.start < 64);
   memcpy(plan.bytes + r.start, (uint8_t*)data + r.start, r.end - r.start);
   assert(!memcmp(plan.bytes, data, len));
   free(data);
   assert(file_archive_install_take(0, "assets", "ordered.zip", plan.bytes,
            plan.length, 1, "\"reordered\""));
   assert(path_is_valid("assets/ordered.zip.delta"));
   /* Remount independently verifies both checksums before publishing. */
   file_archive_mount(0, "assets", "ordered.zip");
   assert(file_archive_validator(0, "assets", "ordered.zip", 1, tag, sizeof(tag)));
   assert(!strcmp(tag, "\"reordered\""));
   assert(path_get_size("assets/menu/2") == 3);
   assert(!path_is_valid("assets/menu/b"));
   file_archive_mount(0, NULL, NULL);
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
   /* The new entry must pass path validation both when requested
    * separately and when its complete record is in the suffix. */
   for (i = (unsigned)len - 8; i && memcmp(bytes + i, "menu/new", 8); i--)
      ;
   assert(i && i >= len - tail);
   bytes[i] = '/';
   assert(!file_archive_plan(0, bytes + len - tail, tail, len, &plan));
   assert(!file_archive_plan(0, bytes + len / 2, len - len / 2, len, &plan));
   bytes[i] = 'm';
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

static void check_view(const char *path)
{
   uint8_t *bytes;
   uint8_t last;
   uint64_t size;
   size_t n;
   void *lease = file_archive_acquire(path, &bytes, &size);
   data_transfer_t *prefix = data_transfer_open_prefix(path, 0);
   data_transfer_t *window = data_transfer_open_window(path, 0);
   data_transfer_t *eager = data_transfer_open_window_ex(path, 0, SIZE_MAX);
   assert(lease && prefix && window && eager && size);
   assert(data_transfer_window_base(eager, &n) == bytes && n == size);
   assert(data_transfer_complete(prefix));
   assert(data_transfer_ptr(prefix, &n) == bytes && n == size);
   assert(data_transfer_window_base(window, &n) == bytes && n == size);
   last = bytes[n - 1];
   file_archive_release(lease);
   file_archive_mount(0, NULL, NULL);
   assert(data_transfer_ptr(prefix, NULL)[n - 1] == last);
   data_transfer_free(prefix);
   data_transfer_window_advance(window, n);
   data_transfer_window_rewind(window);
   assert(data_transfer_window_extend(window, n));
   assert(data_transfer_window_peek(window, n - 1, &last, 1));
   assert(last == data_transfer_window_base(window, NULL)[n - 1]);
   data_transfer_free(window);
   assert(data_transfer_window_base(eager, NULL)[n - 1] == last);
   data_transfer_free(eager);
}

static void check_replace(void)
{
   uint8_t *bytes;
   uint64_t size;
   void *data;
   int64_t len;
   void *lease;
   file_archive_mount(0, "assets", "replace.zip");
   assert(file_archive_mounted(0));
   lease = file_archive_acquire("assets/pinned", &bytes, &size);
   assert(lease && size == 6);
   assert(filestream_read_file("old.zip", &data, &len));
   assert(file_archive_install_take(0, "assets", "replace.zip",
            data, len, 1, NULL));
   assert(!path_is_valid("assets/replace.zip.delta"));
   assert(!path_is_valid("assets/pinned"));
   assert(!memcmp(bytes, "before", 6));
   file_archive_release(lease);
   file_archive_mount(0, "assets", "replace.zip");
   assert(path_is_valid("assets/menu/icon"));
   file_archive_mount(0, NULL, NULL);
   assert(!file_archive_mounted(0));
}

static void unmount_during_visit(const uint8_t *data, size_t size, void *ud)
{
   const char *expected = (const char*)ud;
   file_archive_mount(0, NULL, NULL);
   assert(size == strlen(expected) && !memcmp(data, expected, size));
}

static void check_batch_data(const uint8_t *data, size_t size, void *ud)
{
   assert(size == 3 && !memcmp(data, ud, size));
}

static void check_cache(void)
{
   uint8_t *a, *b, *other;
   uint64_t size;
   void *first, *second, *held, *temp;
   file_archive_mount(0, "assets", "cache.zip");
   check_view("assets/d");
   file_archive_mount(0, "assets", "cache.zip");
   /* These members have different sorted slots and ZIP indexes.
    * Reopen the middle, tail and head before the large reads evict them. */
   {
      const char *order = "efgffe";
      char path[] = "assets/e";
      while (*order)
      {
         path[sizeof(path) - 2] = *order;
         temp = file_archive_acquire(path, &other, &size);
         assert(temp && size == 1 && *other == *order);
         file_archive_release(temp);
         order++;
      }
   }
   first = file_archive_acquire("assets/a", &a, &size);
   assert(first && size == 6 * 1024 * 1024);
   second = file_archive_acquire("assets/a", &other, &size);
   assert(second && a == other);
   file_archive_release(second);
   held = file_archive_acquire("assets/b", &b, &size);
   assert(held && *b == 'b');

   /* Two pinned 6 MiB buffers leave too little room for a third. */
   temp = file_archive_acquire("assets/c", &other, &size);
   assert(temp && *other == 'c');
   file_archive_release(temp);
   file_archive_release(held);

   /* Only b can be evicted. The next open of c must share its bytes. */
   temp = file_archive_acquire("assets/c", &other, &size);
   assert(temp && *other == 'c');
   held = file_archive_acquire("assets/c", &b, &size);
   assert(held && b == other);
   file_archive_release(temp);
   file_archive_release(held);
   temp = file_archive_acquire("assets/d", &other, &size);
   assert(temp && *other == 'd' && a[size - 1] == 'a');
   file_archive_release(temp);
   file_archive_mount(0, "assets", "corrupt.zip");
   assert(*a == 'a');
   file_archive_release(first);
   assert(!file_archive_visit("assets/stored", unmount_during_visit, "original"));
   assert(!file_archive_acquire("assets/stored", &other, &size));
   file_archive_mount(0, NULL, NULL);
}

static void check_split_delta(void)
{
   file_archive_plan_t plan;
   static const char *invalid[] = {
      "short.delta", "offset.delta", "base-crc.delta", "broken.delta"
   };
   size_t tail, i;
   int64_t len;
   void *data;
   uint8_t *bytes;
   uint64_t size;
   void *lease;

   file_archive_mount(0, "assets", "copies.zip");
   assert(path_get_size("assets/copies") == 210000);
   file_archive_mount(0, "assets", "gap.zip");
   assert(!path_is_valid("assets/copies") && path_is_valid("assets/menu/old"));
   file_archive_mount(0, "assets", "tail.zip");
   assert(!path_is_valid("assets/copies") && path_is_valid("assets/menu/old"));

   file_archive_mount(0, "assets", "split.zip");
   assert(!path_is_valid("assets/menu/old"));
   assert(path_is_valid("assets/menu/new"));
   assert(filestream_read_file("assets/menu/profile", &data, &len));
   assert(len == 3 && !memcmp(data, "new", 3));
   free(data);
   lease = file_archive_acquire("assets/menu/large", &bytes, &size);
   assert(filestream_read_file("large.bin", &data, &len));
   assert(lease && size == (uint64_t)len && !memcmp(data, bytes, len));
   free(data);
   file_archive_release(lease);
   lease = file_archive_acquire("assets/menu/font", &bytes, &size);
   assert(lease && size == 76800 && bytes[0] == 0 && bytes[76799] == 255);

   /* The next ranged update must still be able to reuse split records. */
   assert(filestream_read_file("split-target.zip", &data, &len));
   tail = file_archive_tail_size(0);
   assert(tail && tail < (size_t)len);
   assert(file_archive_plan(0, (uint8_t*)data + len - tail, tail, len, &plan));
   assert(plan.count == 0 && !memcmp(plan.bytes, data, len));
   free(plan.bytes);
   free(data);

   /* Reject truncated records, invalid offsets and bad checksums. */
   for (i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
   {
      assert(filestream_read_file(invalid[i], &data, &len));
      assert(filestream_write_file_atomic("assets/split.zip.delta", data, len));
      free(data);
      file_archive_mount(0, "assets", "split.zip");
      assert(path_is_valid("assets/menu/old"));
      assert(!path_is_valid("assets/menu/new"));
      assert(bytes[76799] == 255);
   }
   file_archive_release(lease);
   file_archive_mount(0, NULL, NULL);
}

static void check_mixed(void)
{
   struct RDIR *dir;
   unsigned exact = 0, upper = 0, lower = 0, extra = 0, collision = 0;
   bool case_sensitive;
   assert(path_mkdir("assets/mixed"));
   assert(filestream_write_file("assets/mixed/icon", "disk", 4));
   assert(filestream_write_file("assets/mixed/COVER", "disk", 4));
   /* 'dc' and 'be' share a filter bit. */
   assert(filestream_write_file("assets/mixed/dc", "disk", 4));
   case_sensitive = !path_is_valid("assets/mixed/cover");
   file_archive_mount(0, "assets", "tree.zip");
   dir = retro_opendir("assets/mixed");
   assert(dir);
   while (retro_readdir(dir))
   {
      const char *name = retro_dirent_get_name(dir);
      exact += !strcmp(name, "icon");
      upper += !strcmp(name, "COVER");
      lower += !strcmp(name, "cover");
      extra += !strcmp(name, "virtual");
      collision += !strcmp(name, "be");
   }
   retro_closedir(dir);
   assert(exact == 1 && upper == 1 && lower == (unsigned)case_sensitive);
   assert(extra == 1 && collision == 1);
   file_archive_mount(0, NULL, NULL);
}

static void check_children(void)
{
   static const char *names[] = { ".hidden", "icons.png", "icons", "icons0", "only" };
   unsigned start;
   file_archive_mount(0, "assets", "tree.zip");
   /* Three names differing only in the extension share both hints. */
   for (start = 0; start < 9; start++)
   {
      char path[] = "assets/same/base.0";
      int64_t size;
      path[sizeof(path) - 2] += start % 3;
      assert(file_archive_stat(path, &size) && size == 1 + start % 3);
      assert(!file_archive_stat("assets/same/base.3", NULL));
   }
   for (start = 0; start < 2; start++)
   {
      unsigned i;
      char *list = file_archive_child_names("assets/menu", start == 0);
      const char *row = list;
      assert(row);
      for (i = start; i < 5; i++)
      {
         assert(!strcmp(row + 1, names[i]));
         assert(*row == (i == 1 ? 1 : 2));
         row += strlen(row + 1) + 2;
      }
      assert(!*row);
      free(list);
   }
   file_archive_mount(0, NULL, NULL);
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

   check_batch();
   check_directory_delta();
   check_reordered();
   check_split_delta();
   assert(install("old.zip"));
   assert(file_archive_validator(0, "assets", "bundle.zip", 1, tag, sizeof(tag)));
   assert(!strcmp(tag, "\"tag\""));
   assert(!file_archive_validator(0, "assets", "bundle.zip", 2, tag, sizeof(tag)));
   file_archive_mount(0, "assets", "bundle.zip");
   {
      char padded[PATH_MAX_LENGTH];
      assert(file_archive_stat("assets", NULL) & RETRO_VFS_STAT_IS_DIRECTORY);
      assert(file_archive_stat("assets\\menu///", NULL) & RETRO_VFS_STAT_IS_DIRECTORY);
      assert(file_archive_stat("assets/menu\\profile", &size) && size == 3);
      assert(!file_archive_stat("assets2/menu/profile", NULL));
      /* Exercise the input limit before trailing separators are stripped. */
      memset(padded, '/', sizeof(padded));
      memcpy(padded, "assets/menu", sizeof("assets/menu") - 1);
      padded[sizeof(padded) - 2] = '\0';
      assert(!file_archive_stat(padded, NULL));
      padded[sizeof(padded) - 3] = '\0';
      assert(file_archive_stat(padded, NULL) & RETRO_VFS_STAT_IS_DIRECTORY);
   }
   assert(path_is_directory("assets/menu"));
   old = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, 0);
   assert(old);
   {
      file_archive_batch_t batch;
      file_archive_batch_begin(&batch);
      install_ranges();
      /* A replacement changes new visits, but both compressed and stored
       * members of the old generation remain available to this batch. */
      assert(file_archive_visit(path, check_batch_data, "new"));
      assert(file_archive_batch_visit(&batch, path, check_batch_data, "old"));
      assert(!file_archive_batch_visit(&batch, "assets/menu/new",
               check_batch_data, "new"));
      assert(file_archive_batch_visit(&batch, "assets/menu/old",
               check_batch_data, "old"));
      file_archive_batch_end(&batch);
   }
   assert(!install("aab.zip"));
   assert(!install("bab.zip"));
   assert(!install("bad.zip"));
   assert(!install("absolute.zip"));
   assert(!install("empty.zip"));
   assert(!install("dot.zip"));
   assert(!install("parent.zip"));
   assert(!install("colon.zip"));
   assert(!install("backslash.zip"));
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

   assert(filestream_archive_only_dir("assets/menu/"));
   assert(!filestream_archive_only_dir("assets/absent/"));
   assert(path_mkdir("assets/menu"));
   assert(!filestream_archive_only_dir("assets/menu/"));
   assert(filestream_write_file(path, "loose", 5));
   /* A missing parent, a loose override and a missing leaf must all
    * resolve on the next open without remounting the archive. */
   assert(filestream_read_file(path, &data, &size));
   assert(size == 5 && !memcmp(data, "loose", 5));
   free(data);
   assert(filestream_delete(path) == 0);
   assert(filestream_read_file(path, &data, &size));
   assert(size == 3 && !memcmp(data, "new", 3));
   free(data);
   assert(filestream_write_file(path, "loose", 5));
   assert(path_get_size(path) == 5);
   dir = retro_opendir("assets/menu");
   assert(dir);
   while (retro_readdir(dir))
      if (!retro_dirent_is_dir(dir, NULL))
         count++;
   retro_closedir(dir);
   assert(count == 4);
   check_view("assets/menu/icon");
   file_archive_mount(0, "assets", "bundle.zip");
   check_view("assets/menu/new");
   file_archive_mount(0, "assets", "bundle.zip");
   assert(!file_archive_visit("assets/menu/old", unmount_during_visit, "old"));
   assert(file_archive_visit("assets/menu/new", unmount_during_visit, "new"));
   assert(!file_archive_mounted(0));
   file_archive_mount(0, "assets", "bundle.zip");
   assert(file_archive_visit(path, unmount_during_visit, "new"));
   assert(!file_archive_mounted(0));
   file_archive_mount(0, "assets", "bundle.zip");
   {
      file_archive_batch_t batch;
      file_archive_batch_begin(&batch);
      assert(file_archive_batch_visit(&batch, path,
               unmount_during_visit, "new"));
      assert(!file_archive_visit(path, check_batch_data, "new"));
      assert(file_archive_batch_visit(&batch, "assets/menu/new",
               check_batch_data, "new"));
      file_archive_batch_end(&batch);
   }
   assert(!file_archive_mounted(0));
   file_archive_mount(0, NULL, NULL);
   assert(!path_is_valid("assets/menu/icon"));
   assert(path_get_size(path) == 5);
   check_mixed();
   check_children();
   check_cache();
   check_replace();
   return 0;
}
