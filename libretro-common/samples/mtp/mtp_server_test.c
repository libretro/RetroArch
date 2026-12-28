/* In-memory MTP host and single-file store. */
#include <mtp/mtp_server.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define SIZE 140000
static unsigned char input[SIZE + 128], output[SIZE + 128], file[SIZE],
    stage[SIZE];
static size_t pos, end, used, response;
static unsigned finals, aborts, commits;
static uint32_t tx;
static struct mtp_object current, pending;
static struct mtp_server *server;
static int fail_write, many;
static int recv_data(void *ctx, void *buf, size_t n)
{
   (void)ctx;
   if (n > end - pos)
      return 0;
   memcpy(buf, input + pos, n);
   pos += n;
   return 1;
}

static int send_data(void *ctx, const void *buf, size_t n, int final)
{
   (void)ctx;
   assert(n <= sizeof(output) - used);
   if (final)
   {
      finals++;
      response = used;
   }
   memcpy(output + used, buf, n);
   used += n;
   return 1;
}

static const struct mtp_io io = {NULL, recv_data, send_data};
static uint16_t space(void *ctx, uint64_t *total, uint64_t *avail)
{
   (void)ctx;
   *total = SIZE;
   *avail = SIZE - current.size;
   return MTP_OK;
}

static uint16_t list(void *ctx, mtp_visit_t visit, void *opaque)
{
   (void)ctx;
   if (many)
   {
      struct mtp_object o = current;
      for (o.handle = 1; o.handle <= 20000; o.handle++)
      {
         uint16_t rc = visit(opaque, &o);
         if (rc != MTP_OK)
            return rc;
      }
      return MTP_OK;
   }
   return current.handle ? visit(opaque, &current) : (uint16_t)MTP_OK;
}

static unsigned child_queries;
static uint16_t children(void *ctx, uint32_t parent, mtp_visit_t visit,
      void *opaque)
{
   assert(parent == 0);
   child_queries++;
   return list(ctx, visit, opaque);
}

static uint16_t info(void *ctx, uint32_t id, struct mtp_object *o)
{
   (void)ctx;
   if (id != current.handle)
      return MTP_BAD_HANDLE;
   *o = current;
   return MTP_OK;
}

static uint16_t read_file(void *ctx, uint32_t id, uint64_t off, void *buf,
                          size_t n)
{
   (void)ctx;
   assert(id == 7 && off + n <= current.size);
   memcpy(buf, file + (size_t)off, n);
   return MTP_OK;
}

static uint16_t create(void *ctx, struct mtp_object *o)
{
   (void)ctx;
   if (o->size > SIZE)
      return MTP_FULL;
   o->persistent_id = 123;
   o->handle = 7;
   pending = *o;
   return MTP_OK;
}

static uint16_t write_file(void *ctx, uint32_t id, uint64_t off,
                           const void *buf, size_t n)
{
   (void)ctx;
   assert(id == 7 && off + n <= pending.size);
   if (fail_write)
      return MTP_FULL;
   memcpy(stage + (size_t)off, buf, n);
   return MTP_OK;
}

static uint16_t finish(void *ctx, uint32_t id, int commit)
{
   (void)ctx;
   assert(id == 7 && pending.handle == 7);
   if (commit)
   {
      commits++;
      current = pending;
      memcpy(file, stage, (size_t)current.size);
   }
   else
      aborts++;
   pending.handle = 0;
   return MTP_OK;
}

static uint16_t erase(void *ctx, uint32_t id)
{
   (void)ctx;
   assert(id == 7);
   current.handle = 0;
   return MTP_OK;
}

static uint16_t rename_file(void *ctx, uint32_t id, const uint16_t *name)
{
   (void)ctx;
   assert(id == 7);
   current.name[0] = name[0];
   current.name[1] = 0;
   return MTP_OK;
}

static void put(size_t at, uint32_t x)
{
   unsigned i;
   for (i = 0; i < 4; i++)
   {
      input[at + i] = (unsigned char)x;
      x >>= 8;
   }
}

static uint32_t get(size_t at)
{
   unsigned i;
   uint32_t x = 0;
   assert(at + 4 <= used);
   for (i = 4; i; i--)
      x = (x << 8) | output[at + i - 1];
   return x;
}

static void command(unsigned op, unsigned args, uint32_t a, uint32_t b,
                    uint32_t c)
{
   used = pos = response = finals = 0;
   end = 12 + args * 4;
   put(0, (uint32_t)end);
   put(4, 1u + (op << 16));
   put(8, ++tx);
   put(12, a);
   put(16, b);
   put(20, c);
   put(24, 0);
   put(28, 0);
}

static size_t data(unsigned len)
{
   size_t start = end + 12;
   put(end, len + 12);
   put(end + 4, 2u + ((unsigned)input[6] << 16) + ((unsigned)input[7] << 24));
   put(end + 8, tx);
   end = start + len;
   assert(end <= sizeof(input));
   memset(input + start, 0, len);
   return start;
}

static void run(unsigned code)
{
   assert(mtp_server_step(server, &io));
   assert(pos == end && (finals == 1 || finals == 2));
   assert(get(response) == used - response);
   if (get(response + 4) != 3u + (code << 16))
      fprintf(stderr, "tx %u got %x expected %x\n", tx, get(response + 4) >> 16,
              code);
   assert(get(response + 4) == 3u + (code << 16));
   assert(get(response + 8) == tx);
   if (finals == 2)
   {
      assert(get(0) == response && get(8) == tx);
      assert(output[4] == 2 && output[6] == input[6] && output[7] == input[7]);
   }
}

static void reserve(unsigned size, unsigned ch, unsigned code)
{
   size_t p;
   command(0x100c, 2, MTP_STORE_ID, MTP_ROOT, 0);
   p = data(60);
   put(p + 4, MTP_FILE);
   put(p + 8, size);
   input[p + 52] = 2;
   input[p + 53] = (unsigned char)ch;
   input[p + 54] = (unsigned char)(ch >> 8);
   run(code);
   if (code == MTP_OK)
      assert(get(12) == MTP_STORE_ID && get(20) == 7);
}

static uint16_t begin_edit(void *ctx, uint32_t id)
{
   (void)ctx;
   assert(id == 7);
   pending = current;
   memcpy(stage, file, SIZE);
   return MTP_OK;
}

static uint16_t truncate_file(void *ctx, uint32_t id, uint64_t size)
{
   (void)ctx;
   assert(id == 7);
   if (size > SIZE)
      return MTP_FULL;
   pending.size = size;
   return MTP_OK;
}

static uint16_t relocate(void *ctx, uint32_t id, uint32_t parent,
                         uint32_t *copy)
{
   (void)ctx;
   assert(id == 7 && !parent);
   if (copy)
      *copy = 8;
   return MTP_OK;
}

int main(void)
{
   struct mtp_store fs = {NULL,          space,       list,       info,
                          read_file,     create,      write_file, finish,
                          erase,         rename_file, relocate,   begin_edit,
                          truncate_file, NULL,        NULL, children};
   size_t i, p;
   server = mtp_server_new(&fs);
   assert(server);
   command(0x1004, 0, 0, 0, 0);
   run(0x2003);
   command(0x1001, 0, 0, 0, 0);
   run(MTP_OK);
   assert(finals == 2);
   command(0x1002, 1, 1, 0, 0);
   run(MTP_OK);
   command(0x1002, 1, 2, 0, 0);
   run(0x201e);
   assert(get(12) == 1);
   command(0x1004, 0, 0, 0, 0);
   run(MTP_OK);
   assert(get(16) == MTP_STORE_ID);
   command(0x1005, 1, MTP_STORE_ID, 0, 0);
   run(MTP_OK);
   assert(get(18) == SIZE);
   reserve(1, '/', MTP_BAD_NAME);
   reserve(1, '.', MTP_BAD_NAME);
   reserve(1, 0xd800, MTP_BAD_NAME);
   reserve(SIZE, 0x732b, MTP_OK);
   command(0x100d, 0, 0, 0, 0);
   p = data(SIZE);
   for (i = 0; i < SIZE; i++)
      input[p + i] = (unsigned char)i;
   run(MTP_OK);
   assert(commits == 1 && !memcmp(file, input + p, SIZE));
   command(0x1007, 3, MTP_STORE_ID, 0, MTP_ROOT);
   run(MTP_OK);
   assert(get(12) == 1 && get(16) == 7 && child_queries == 1);
   command(0x9805, 5, 0, 0, 0xdc07);
   put(28, 1);
   run(MTP_OK);
   assert(get(12) == 1 && get(16) == 7 && child_queries == 2);
   command(0x1008, 1, 7, 0, 0);
   run(MTP_OK);
   assert(get(20) == SIZE && get(64) == 0x732b02);
   command(0x1009, 1, 7, 0, 0);
   run(MTP_OK);
   assert(response == SIZE + 12 && !memcmp(output + 12, file, SIZE));
   command(0x101b, 3, 7, SIZE - 3, 10);
   run(MTP_OK);
   assert(get(response + 12) == 3 && !memcmp(output + 12, file + SIZE - 3, 3));
   command(0x95c1, 4, 7, 0, 1);
   put(24, 10);
   run(MTP_OK);
   assert(get(response + 12) == 0);
   command(0x9805, 5, 7, 0, MTP_ROOT);
   run(MTP_OK);
   assert(get(12) == 8);
   command(0x9804, 2, 7, 0xdc07, 0);
   p = data(5);
   input[p] = 2;
   input[p + 1] = 'z';
   run(MTP_OK);
   command(0x9803, 2, 7, 0xdc07, 0);
   run(MTP_OK);
   assert(get(12) == 0x7a02);
   many = 1;
   command(0x1007, 3, MTP_STORE_ID, 0, MTP_ROOT);
   run(MTP_OK);
   assert(get(12) == 20000 && get(80012) == 20000);
   many = 0;
   command(0x1015, 1, 0xd402, 0, 0);
   run(MTP_OK);
   assert(output[12] == 12);
   command(0x1019, 3, 7, MTP_STORE_ID, 0);
   run(MTP_OK);
   command(0x101a, 3, 7, MTP_STORE_ID, 0);
   run(MTP_OK);
   assert(get(12) == 8);
   command(0x95c4, 1, 7, 0, 0);
   run(MTP_OK);
   command(0x95c2, 4, 7, 1, 0);
   put(24, 2);
   p = data(2);
   input[p] = 42;
   input[p + 1] = 43;
   run(MTP_OK);
   assert(file[1] == 1 && get(12) == 2);
   command(0x95c3, 3, 7, 3, 0);
   run(MTP_OK);
   command(0x95c5, 1, 7, 0, 0);
   run(MTP_OK);
   assert(file[1] == 42 && file[2] == 43 && current.size == 3);
   reserve(9, 'a', MTP_OK);
   command(0x100d, 0, 0, 0, 0);
   data(8);
   run(MTP_INCOMPLETE);
   assert(aborts == 1 && current.size == 3);
   reserve(SIZE, 'a', MTP_OK);
   command(0x100d, 0, 0, 0, 0);
   data(SIZE);
   fail_write = 1;
   run(MTP_FULL);
   assert(aborts == 2);
   fail_write = 0;
   reserve(0, 'a', MTP_OK);
   command(0x100d, 0, 0, 0, 0);
   data(0);
   run(MTP_OK);
   assert(current.size == 0 && commits == 3);
   reserve(9, 'a', MTP_OK);
   command(0x100d, 0, 0, 0, 0);
   data(9);
   end--;
   assert(!mtp_server_step(server, &io));
   assert(aborts == 3);
   command(0x1004, 0, 0, 0, 0);
   run(0x2003);
   command(0x1002, 1, 1, 0, 0);
   run(MTP_OK);
   command(0x100b, 1, 7, 0, 0);
   run(MTP_OK);
   command(0x1009, 1, 7, 0, 0);
   run(MTP_BAD_HANDLE);
   reserve(1, 'x', MTP_OK);
   command(0x1003, 0, 0, 0, 0);
   run(MTP_OK);
   assert(aborts == 4);
   mtp_server_free(server);
   fs.begin_edit = NULL;
   fs.relocate = NULL;
   fs.create = NULL;
   fs.erase = NULL;
   fs.rename_object = NULL;
   server = mtp_server_new(&fs);
   assert(server);
   command(0x1002, 1, 9, 0, 0);
   run(MTP_OK);
   command(0x100c, 2, 0, 0, 0);
   run(0x2005);
   command(0x1005, 1, MTP_STORE_ID, 0, 0);
   run(MTP_OK);
   assert(output[16] == 1);
   mtp_server_free(server);
   puts("MTP server tests passed");
   return 0;
}
