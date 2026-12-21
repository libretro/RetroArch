/* rmsgpack_read() takes a value from a window the stream lends where
 * it can, and reads what the window does not hold. This writes a
 * stream of values - maps, arrays, integers of every width and sign,
 * strings and binaries from empty to well over the window - and reads
 * it back through a buffered stream with a window smaller than some of
 * them, a file stream, and a memory stream. Every
 * value must come back as written, and after each the stream must
 * stand where the value ends. The binaries are then read once more
 * straight into a buffer (rmsgpack_read_bin_into). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <streams/interface_stream.h>
#include <streams/file_stream.h>

#include "../../rmsgpack.h"
#include "../../rmsgpack_dom.h"

#define N_VALUES 400
#define BIG      (100 * 1024)

static int     failures = 0;
static uint8_t big[BIG];

/* A value whose shape depends on @i */
static void write_value(intfstream_t *fd, unsigned i)
{
   switch (i % 7)
   {
      case 0:
         rmsgpack_write_map_header(fd, 3);
         rmsgpack_write_string(fd, "name", 4);
         rmsgpack_write_string(fd, (const char*)big, i % 300);
         rmsgpack_write_string(fd, "size", 4);
         rmsgpack_write_uint(fd, (uint64_t)i * 0x10001u);
         rmsgpack_write_string(fd, "crc", 3);
         rmsgpack_write_bin(fd, big + i, 4);
         break;
      case 1:
         rmsgpack_write_int(fd, -(int64_t)i);
         break;
      case 2:
         rmsgpack_write_int(fd, -((int64_t)1 << (i % 63)));
         break;
      case 3:
         /* longer than the buffered stream's window, and than the
          * reader's own */
         rmsgpack_write_string(fd, (const char*)big, (uint32_t)(i * 997 % BIG));
         break;
      case 4:
         rmsgpack_write_array_header(fd, 3);
         rmsgpack_write_uint(fd, (uint64_t)1 << (i % 64));
         rmsgpack_write_bool(fd, (int)(i & 1));
         rmsgpack_write_nil(fd);
         break;
      case 5:
         rmsgpack_write_bin(fd, big, (uint32_t)(i * 131 % 70000));
         break;
      default:
         rmsgpack_write_uint(fd, i);
         break;
   }
}

/* A map's value by its key */
static const struct rmsgpack_dom_value *field(
      const struct rmsgpack_dom_value *map, const char *key)
{
   struct rmsgpack_dom_value k;
   if (map->type != RDT_MAP)
      return NULL;
   k.type            = RDT_STRING;
   k.val.string.len  = (uint32_t)strlen(key);
   k.val.string.buff = (char*)key;
   return rmsgpack_dom_value_map_value(map, &k);
}

static int64_t expect_int(unsigned i)
{
   return i % 7 == 1 ? -(int64_t)i : -((int64_t)1 << (i % 63));
}

static void check_value(const struct rmsgpack_dom_value *v, unsigned i,
      const char *how)
{
   int ok = 0;
   switch (i % 7)
   {
      case 0:
      {
         const struct rmsgpack_dom_value *name = field(v, "name");
         const struct rmsgpack_dom_value *size = field(v, "size");
         const struct rmsgpack_dom_value *crc  = field(v, "crc");
         ok = v->type == RDT_MAP && v->val.map.len == 3
            && name && name->type == RDT_STRING
            && name->val.string.len == i % 300
            && !memcmp(name->val.string.buff, big, i % 300)
            /* a small unsigned number is written as a fixint, and read
             * back as signed */
            && size && (size->type == RDT_UINT || size->type == RDT_INT)
            && size->val.uint_ == (uint64_t)i * 0x10001u
            && crc && crc->type == RDT_BINARY && crc->val.binary.len == 4
            && !memcmp(crc->val.binary.buff, big + i, 4);
         break;
      }
      case 1:
      case 2:
         ok = (v->type == RDT_INT || v->type == RDT_UINT)
            && v->val.int_ == expect_int(i);
         break;
      case 3:
         ok = v->type == RDT_STRING
            && v->val.string.len == i * 997 % BIG
            && !memcmp(v->val.string.buff, big, v->val.string.len);
         break;
      case 4:
         ok = v->type == RDT_ARRAY && v->val.array.len == 3
            && v->val.array.items[0].val.uint_ == (uint64_t)1 << (i % 64)
            && v->val.array.items[1].type == RDT_BOOL
            && v->val.array.items[1].val.bool_ == (int)(i & 1)
            && v->val.array.items[2].type == RDT_NULL;
         break;
      case 5:
         ok = v->type == RDT_BINARY
            && v->val.binary.len == i * 131 % 70000
            && !memcmp(v->val.binary.buff, big, v->val.binary.len);
         break;
      default:
         ok = (v->type == RDT_UINT || v->type == RDT_INT) && v->val.uint_ == i;
         break;
   }
   if (!ok)
   {
      fprintf(stderr, "FAIL: %s: value %u (shape %u)\n", how, i, i % 7);
      failures++;
   }
}

static void read_back(intfstream_t *fd, const int64_t *ends, const char *how)
{
   unsigned i;
   if (!fd)
   {
      fprintf(stderr, "FAIL: %s: cannot open\n", how);
      failures++;
      return;
   }
   for (i = 0; i < N_VALUES; i++)
   {
      struct rmsgpack_dom_value v;
      if (rmsgpack_dom_read(fd, &v) < 0)
      {
         fprintf(stderr, "FAIL: %s: value %u did not read\n", how, i);
         failures++;
         break;
      }
      check_value(&v, i, how);
      rmsgpack_dom_value_free(&v);
      if (intfstream_tell(fd) != ends[i])
      {
         fprintf(stderr, "FAIL: %s: after value %u at %lld, not %lld\n", how, i,
               (long long)intfstream_tell(fd), (long long)ends[i]);
         failures++;
         break;
      }
   }
   /* rmsgpack_read_bin_into(): a binary comes back whole in a buffer
    * of exactly its length, is refused by one an octet short, and
    * anything else is refused. */
   for (i = 0; i < N_VALUES; i++)
   {
      uint32_t len  = (uint32_t)(i * 131 % 70000), got = 0;
      int64_t start = i ? ends[i - 1] : 0;
      uint8_t *dst  = (uint8_t*)malloc(len ? len : 1);
      bool ok;
      intfstream_seek(fd, start, RETRO_VFS_SEEK_POSITION_START);
      if (i % 7 != 5)
         ok = rmsgpack_read_bin_into(fd, dst, len, &got) < 0;
      else
      {
         ok =     rmsgpack_read_bin_into(fd, dst, len, &got) == 0
               && got == len && !memcmp(dst, big, len)
               && intfstream_tell(fd) == ends[i];
         if (ok && len)
         {
            uint8_t *less = (uint8_t*)malloc(len - 1 ? len - 1 : 1);
            intfstream_seek(fd, start, RETRO_VFS_SEEK_POSITION_START);
            ok = rmsgpack_read_bin_into(fd, less, len - 1, &got) < 0;
            free(less);
         }
      }
      free(dst);
      if (!ok)
      {
         fprintf(stderr, "FAIL: %s: value %u read into a buffer\n", how, i);
         failures++;
         break;
      }
   }
   intfstream_close(fd);
   free(fd);
}

/* A forward-only VFS lends one prefix, then reads at most seven
 * bytes per call. Poison the loan on the first subsequent read. */
static uint8_t packet[128], loan[128];
static unsigned cursor, prefix, stop, seeks;

static int64_t RETRO_CALLCONV lend(struct retro_vfs_file_handle *f,
      uint64_t len, const uint8_t **ptr)
{
   if (cursor || !prefix)
      return -1;
   cursor = len < prefix ? (unsigned)len : prefix;
   memcpy(loan, packet, cursor);
   *ptr = loan;
   return cursor;
}

static int64_t RETRO_CALLCONV piece(struct retro_vfs_file_handle *f,
      void *dst, uint64_t len)
{
   memset(loan, 0xff, sizeof(loan));
   if (cursor >= stop)
      return 0;
   if (len > 7)
      len = 7;
   if (len > stop - cursor)
      len = stop - cursor;
   memcpy(dst, packet + cursor, (size_t)len);
   cursor += (unsigned)len;
   return (int64_t)len;
}

static int64_t RETRO_CALLCONV no_seek(struct retro_vfs_file_handle *f,
      int64_t offset, int origin)
{
   seeks++;
   return -1;
}

static void split_reads(const char *path)
{
   struct retro_vfs_interface iface = {0};
   struct retro_vfs_interface_info info = {7, &iface};
   intfstream_t *fd;
   uint8_t dst[100];
   uint32_t got;
   char *value = NULL;

   iface.view = lend;
   iface.read = piece;
   iface.seek = no_seek;
   filestream_vfs_init(&info);
   fd = intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_READ, 0);
   if (!fd)
      failures++;
   else
   {
      packet[0] = 0xc5;
      packet[2] = sizeof(dst);
      memcpy(packet + 3, big, sizeof(dst));
      stop = 3 + sizeof(dst);
      for (prefix = 0; prefix <= stop; prefix++)
      {
         cursor = 0;
         if (rmsgpack_read_bin_into(fd, dst, sizeof(dst), &got) < 0
               || got != sizeof(dst) || cursor != stop
               || memcmp(dst, big, sizeof(dst)))
            failures++;
      }
      prefix = 11;
      cursor = 0;
      stop--;
      if (rmsgpack_read_bin_into(fd, dst, sizeof(dst), &got) >= 0)
         failures++;

      packet[0] = 0x81;
      packet[1] = 0xd9;
      packet[2] = 100;
      packet[103] = 0xa1;
      packet[104] = 'x';
      cursor = 0;
      stop = 105;
      if (rmsgpack_read_string_field(fd, (const char*)big, 100, &value)
            || !value || strcmp(value, "x") || cursor != stop || seeks)
         failures++;
      free(value);
      {
         struct rmsgpack_string_pool *pool = NULL;
         char *first = NULL;
         unsigned i;
         /* Multiple blocks, with each string crossing the loan. */
         packet[0] = 0x81;
         packet[1] = 0xa1;
         packet[2] = 'n';
         packet[3] = 0xd9;
         packet[4] = 100;
         for (i = 0; i < 200; i++)
         {
            cursor = 0;
            memset(packet + 5, i ? 'b' : 'a', 100);
            if (rmsgpack_read_string_field_pool(fd, "n", 1, &value, &pool)
                  || !value || strlen(value) != 100 || value[99] != (i ? 'b' : 'a'))
               failures++;
            if (!i)
               first = value;
         }
         /* The second field is missing after a pooled value was read. */
         packet[0] = 0x82;
         cursor = 0;
         if (rmsgpack_read_string_field_pool(fd, "n", 1, &value, &pool) != -1
               || value || !first || first[0] != 'a' || first[99] != 'a')
            failures++;
         rmsgpack_string_pool_free(pool);
      }
      intfstream_close(fd);
      free(fd);
   }
   info.iface = NULL;
   filestream_vfs_init(&info);
}

static unsigned write_calls, fault;

static int64_t RETRO_CALLCONV write_piece(struct retro_vfs_file_handle *f,
      const void *src, uint64_t len)
{
   if (++write_calls == 2 && fault)
      return fault == 1 ? 0 : fault == 2 ? -1 : (int64_t)len + 1;
   if (len > 2)
      len = 2;
   if (len > sizeof(packet) - cursor)
      return 0;
   memcpy(packet + cursor, src, (size_t)len);
   cursor += (unsigned)len;
   return (int64_t)len;
}

static void split_writes(const char *path)
{
   struct retro_vfs_interface iface = {0};
   struct retro_vfs_interface_info info = {FILESTREAM_REQUIRED_VFS_VERSION, &iface};
   intfstream_t *fd;
   unsigned n;
   iface.write = write_piece;
   filestream_vfs_init(&info);
   fd = intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_WRITE, 0);
   if (!fd)
      failures++;
   else
   {
      /* Both sides of the single-write cutoff. */
      for (n = 62; n <= 63; n++)
      {
         cursor = 0;
         if (rmsgpack_write_bin(fd, big, n) != (int)n + 2 || cursor != n + 2
               || packet[0] != 0xc4 || packet[1] != n || memcmp(packet + 2, big, n))
            failures++;
         cursor = 0;
         if (rmsgpack_write_string(fd, (const char*)big, n) != (int)n + 2
               || cursor != n + 2 || packet[0] != 0xd9 || packet[1] != n
               || memcmp(packet + 2, big, n))
            failures++;
      }
      cursor = 0;
      if (rmsgpack_write_array_header(fd, 256) != 3 ||
          rmsgpack_write_map_header(fd, 65536) != 5 ||
          rmsgpack_write_int(fd, -65537) != 5 ||
          rmsgpack_write_uint(fd, UINT64_MAX) != 9 || cursor != 22)
         failures++;
      for (fault = 1; fault <= 3; fault++)
      {
         cursor = write_calls = 0;
         if (rmsgpack_write_bin(fd, big, 100) != -1 || write_calls != 2)
            failures++;
         cursor = write_calls = 0;
         if (rmsgpack_write_string(fd, "test", 4) != -1 || write_calls != 2)
            failures++;
      }
      write_calls = 0;
      if (rmsgpack_write_bin(fd, big, UINT32_MAX) != -1 || write_calls)
         failures++;
      intfstream_close(fd);
      free(fd);
   }
   info.iface = NULL;
   filestream_vfs_init(&info);

   fd = intfstream_open_memory(packet, RETRO_VFS_FILE_ACCESS_WRITE, 0, 1);
   if (!fd || rmsgpack_write_int(fd, 256) != -1 ||
         rmsgpack_write_nil(fd) != -1 || rmsgpack_write_bool(fd, 1) != -1)
      failures++;
   if (fd)
   {
      intfstream_close(fd);
      free(fd);
   }
}

int main(void)
{
   static int64_t ends[N_VALUES];
   const char    *path = "rmsgpack_window_test.bin";
   intfstream_t  *fd;
   uint8_t       *mem;
   int64_t        size;
   unsigned       i;

   for (i = 0; i < BIG; i++)
      big[i] = (uint8_t)(i * 7 + (i >> 11));

   if (!(fd = intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return 2;
   for (i = 0; i < N_VALUES; i++)
   {
      write_value(fd, i);
      ends[i] = intfstream_tell(fd);
   }
   size = ends[N_VALUES - 1];
   intfstream_close(fd);
   free(fd);

   /* a window smaller than the long values, and one smaller still */
   read_back(intfstream_open_buffered(path, 4096), ends, "buffered, 4 KiB window");
   read_back(intfstream_open_buffered(path, 64), ends, "buffered, 64 octet window");
   read_back(intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE), ends, "file");
   read_back(intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS), ends, "file, mapped");

   /* a memory stream lends its bytes directly */
   if ((mem = (uint8_t*)malloc((size_t)size)))
   {
      FILE *f = fopen(path, "rb");
      if (f && fread(mem, 1, (size_t)size, f) == (size_t)size)
         read_back(intfstream_open_memory(mem, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE, (uint64_t)size), ends, "memory");
      else
      {
         fprintf(stderr, "FAIL: cannot read the file back\n");
         failures++;
      }
      if (f)
         fclose(f);
      free(mem);
   }
   split_reads(path);
   split_writes(path);
   remove(path);

   if (failures)
   {
      fprintf(stderr, "FAIL: %d checks\n", failures);
      return 1;
   }
   printf("ok: %u values through buffered, file, mapped and memory streams\n",
         N_VALUES);
   return 0;
}
