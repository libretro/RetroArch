/* libretro-common's RAR reader (formats/rar/rrar_archive.c) on real
 * archives.
 *
 *   rrar_archive_test [dir with the archives]
 *
 * Without an argument the archives are looked for in "archives", next to
 * this file, which is where they are when the test is run from here.
 *
 * Every member that the reader says it can unpack has to come out, which
 * means with the CRC-32 the archive gives for it: the reader checks that
 * itself. Sizes, checksums and names are checked here against what they
 * are known to be - for RAR 2.9 archives and for RAR 5 ones. Then each
 * archive is cut short and has bytes changed,
 * a few hundred times over: whatever the reader makes of that, it must
 * not read or write where it should not (the test is built with ASan and
 * UBSan), and what it does hand out still has the archive's CRC-32.
 *
 * Then RAR 5 archives rar5_write.h makes: members of 10 and 40 MB in
 * dictionaries of 4 and 32 MiB, with matches reaching back across the
 * dictionary and filters' blocks across where the ring the member
 * streams round comes round to its start, whole and streamed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rar/rrar_archive.h>
#include <encodings/crc32.h>

#include "rar5_write.h"

static int failures;

#define CHECK(cond, what) \
   do { if (!(cond)) { printf("FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #cond, what); failures++; } } while (0)

static uint8_t *read_file(const char *dir, const char *name, size_t *len)
{
   char     path[1024];
   FILE    *f;
   uint8_t *buf;
   long     n;

   snprintf(path, sizeof(path), "%s/%s", dir, name);
   if (!(f = fopen(path, "rb")))
      return NULL;
   fseek(f, 0, SEEK_END);
   n = ftell(f);
   fseek(f, 0, SEEK_SET);
   buf = (uint8_t *)malloc(n > 0 ? (size_t)n : 1);
   if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n)
   {
      free(buf);
      buf = NULL;
   }
   fclose(f);
   *len = (size_t)n;
   return buf;
}

struct expect
{
   const char *name;
   uint64_t    size;
   uint32_t    crc;
   int         is_dir;
   int         unsupported;   /* the reader is to say it cannot unpack it */
};

/* Opens the archive, unpacks everything in it that can be, and finds
 * each of @want in it. */
/* The archive as a file that is read, not one that is in memory. */
typedef struct
{
   const uint8_t *data;
   size_t         len;
   unsigned       calls;
   size_t         bytes;
} file_t;

static int64_t read_cb(void *ud, uint64_t off, void *dst, size_t len)
{
   const file_t *f = (const file_t*)ud;

   if (off > f->len)
      return -1;
   if (len > f->len - (size_t)off)
      len = f->len - (size_t)off;
   memcpy(dst, f->data + (size_t)off, len);
   return (int64_t)len;
}

static int64_t count_reads(void *ud, uint64_t off, void *dst, size_t len)
{
   file_t *f = (file_t *)ud;
   f->calls++;
   f->bytes += len;
   return read_cb(ud, off, dst, len);
}

/* A watcher of a member being decoded: what it is told is final has to
 * be the member's bytes then and there, and only ever more of them. */
typedef struct
{
   const uint8_t *want;      /* the member, extracted the plain way */
   const uint8_t *dst;       /* where it is being decoded to */
   size_t         size;
   size_t         done;
   unsigned       calls;
   unsigned       stop_after;   /* 0: never */
   int            bad;
} watched_t;

static int watch_cb(void *ud, size_t done)
{
   watched_t *w = (watched_t*)ud;

   w->calls++;
   if (done < w->done || done > w->size)
      w->bad = 1;
   else if (memcmp(w->dst + w->done, w->want + w->done, done - w->done))
      w->bad = 1;
   else
      w->done = done;
   return w->stop_after && w->calls >= w->stop_after;
}

static void check_watched(rrar_archive_t *a, uint32_t i, const uint8_t *want,
      size_t size, const char *name)
{
   uint8_t     *dst = (uint8_t *)malloc(size ? size : 1);
   watched_t    w;
   rrar_watch_t watch;

   if (!dst)
      return;
   memset(&w, 0, sizeof(w));
   memset(dst, 0xA5, size);
   w.want         = want;
   w.dst          = dst;
   w.size         = size;
   watch.progress = watch_cb;
   watch.ud       = &w;
   CHECK(rrar_archive_extract_to(a, i, dst, size, &watch) == RRAR_OK, name);
   CHECK(!w.bad, name);
   CHECK(w.done == size && w.calls > 0, name);
   CHECK(!memcmp(dst, want, size), name);
   /* too little room is refused, and without a watcher it is the same */
   if (size)
      CHECK(rrar_archive_extract_to(a, i, dst, size - 1, NULL) == RRAR_ERROR_PARAM, name);
   memset(dst, 0xA5, size);
   CHECK(rrar_archive_extract_to(a, i, dst, size, NULL) == RRAR_OK
         && !memcmp(dst, want, size), name);
   /* stopped by the watcher at its first call: a member long enough to
    * have more than one says so */
   if (w.calls > 1)
   {
      memset(&w, 0, sizeof(w));
      w.want       = want;
      w.dst        = dst;
      w.size       = size;
      w.stop_after = 1;
      CHECK(rrar_archive_extract_to(a, i, dst, size, &watch) == RRAR_ERROR_CANCELLED, name);
      CHECK(!w.bad && w.calls == 1, name);
   }
   free(dst);
}

/* What a member streamed out is held to: the octets of the whole
 * decode, in order, and how many came */
typedef struct
{
   const uint8_t *want;
   size_t         len;
   size_t         at;
   int            wrong;
   int            stop_at;       /* calls before it says stop, or -1 */
} sunk_t;

static int sunk_take(void *ud, const uint8_t *data, size_t len)
{
   sunk_t *k = (sunk_t *)ud;
   if (k->stop_at >= 0 && k->stop_at-- == 0)
      return 1;
   if (len > k->len - k->at || memcmp(data, k->want + k->at, len))
      k->wrong = 1;
   else
      k->at += len;
   return 0;
}

/* The member streamed out, through a buffer smaller than it where it is
 * big (this test builds the reader to stream every member, a piece at
 * a time): the same octets as whole; and stopped by the sink, stopped */
static void check_sunk(rrar_archive_t *a, uint32_t index,
      const uint8_t *want, size_t len, const char *name)
{
   sunk_t k;
   k.want    = want;
   k.len     = len;
   k.at      = 0;
   k.wrong   = 0;
   k.stop_at = -1;
   CHECK(rrar_archive_extract_sink(a, index, sunk_take, &k) == RRAR_OK
         && !k.wrong && k.at == len, name);
   if (len)
   {
      k.at      = 0;
      k.stop_at = 0;
      CHECK(rrar_archive_extract_sink(a, index, sunk_take, &k)
            == RRAR_ERROR_CANCELLED, name);
   }
}

static void check_mode(const char *dir, const char *file,
      const struct expect *want, unsigned num_want, int through_reads)
{
   size_t          len = 0;
   uint8_t        *data = read_file(dir, file, &len);
   rrar_archive_t *a = NULL;
   file_t          f;
   uint32_t        i;
   unsigned        w;

   CHECK(data != NULL, file);
   if (!data)
      return;
   f.data = data;
   f.len  = len;
   if (through_reads)
      CHECK(rrar_archive_open_read(&a, len, read_cb, &f) == RRAR_OK, file);
   else
      CHECK(rrar_archive_open(&a, data, len) == RRAR_OK, file);
   if (a)
   {
      for (i = 0; i < rrar_archive_num_entries(a); i++)
      {
         const rrar_entry_t *e = rrar_archive_entry(a, i);
         uint8_t *out = NULL;
         size_t   out_len = 0;

         if (e->is_dir)
            continue;
         if (!e->supported)
         {
            /* said not to be, and refused as that */
            CHECK(rrar_archive_extract(a, i, &out, &out_len) == RRAR_ERROR_UNSUPPORTED
                  && out == NULL, e->name);
            continue;
         }
         CHECK(rrar_archive_extract(a, i, &out, &out_len) == RRAR_OK, e->name);
         CHECK(out != NULL && out_len == e->size, e->name);
         if (out && e->has_crc)
            CHECK(encoding_crc32(0, out, out_len) == e->crc, e->name);
         if (out)
         {
            check_watched(a, i, out, out_len, e->name);
            check_sunk(a, i, out, out_len, e->name);
            /* the octet to spare after it, which a sanitizer sees
             * written */
            out[out_len] = '\0';
         }
         free(out);
      }
      for (w = 0; w < num_want; w++)
      {
         const rrar_entry_t *e = NULL;
         for (i = 0; i < rrar_archive_num_entries(a); i++)
         {
            e = rrar_archive_entry(a, i);
            if (!strcmp(e->name, want[w].name))
               break;
            e = NULL;
         }
         CHECK(e != NULL, want[w].name);
         if (e)
         {
            CHECK((e->is_dir != 0) == (want[w].is_dir != 0), want[w].name);
            if (!e->is_dir)
            {
               CHECK(e->size == want[w].size, want[w].name);
               if (e->has_crc)
                  CHECK(e->crc == want[w].crc, want[w].name);
               else if (e->supported)
               {
                  /* no CRC-32 in the archive: the known one, of what
                   * comes out */
                  uint8_t *out = NULL;
                  size_t   out_len = 0;
                  CHECK(rrar_archive_extract(a, i, &out, &out_len) == RRAR_OK, want[w].name);
                  if (out)
                     CHECK(encoding_crc32(0, out, out_len) == want[w].crc, want[w].name);
                  free(out);
               }
               CHECK((e->supported != 0) == (want[w].unsupported == 0), want[w].name);
            }
         }
      }
      CHECK(rrar_archive_entry(a, rrar_archive_num_entries(a)) == NULL, file);
   }
   rrar_archive_close(a);
   free(data);
}

/* In memory, and read through the callback. */
static void check(const char *dir, const char *file,
      const struct expect *want, unsigned num_want)
{
   check_mode(dir, file, want, num_want, 0);
   check_mode(dir, file, want, num_want, 1);
}

/* A solid archive, its members taken in their order: each packed octet is
 * read once. Then from the last to the first, where each has to begin
 * again, and a few in no order. */
static void check_solid(const char *dir, const char *file)
{
   size_t          len  = 0;
   uint8_t        *data = read_file(dir, file, &len);
   rrar_archive_t *a    = NULL;
   file_t          f;
   uint32_t        i, n, pass, solid = 0;

   CHECK(data != NULL, file);
   if (!data)
      return;
   f.data  = data;
   f.len   = len;
   CHECK(rrar_archive_open_read(&a, len, count_reads, &f) == RRAR_OK, file);
   f.bytes = 0;
   n       = rrar_archive_num_entries(a);
   for (pass = 0; pass < 3; pass++)
   {
      for (i = 0; i < n; i++)
      {
         uint32_t k = pass == 0 ? i : pass == 1 ? n - 1 - i : (i * 5 + 3) % n;
         const rrar_entry_t *e = rrar_archive_entry(a, k);
         uint8_t *out     = NULL;
         size_t   out_len = 0;

         CHECK(e->supported, e->name);
         solid += e->solid;
         CHECK(rrar_archive_extract(a, k, &out, &out_len) == RRAR_OK
               && out_len == e->size
               && encoding_crc32(0, out, out_len) == e->crc, e->name);
         free(out);
      }
      if (!pass)
         CHECK(f.bytes <= len, "a member decoded again for the next");
   }
   CHECK(solid > 0, file);
   rrar_archive_close(a);
   free(data);
}

/* The archive cut short and with bytes changed. */
static void mangle(const char *dir, const char *file, unsigned rounds)
{
   size_t   len = 0;
   uint8_t *data = read_file(dir, file, &len);
   uint8_t *copy;
   unsigned round;
   uint32_t seed = 12345;

   if (!data || !(copy = (uint8_t *)malloc(len)))
   {
      free(data);
      return;
   }
   for (round = 0; round < rounds; round++)
   {
      rrar_archive_t *a = NULL;
      size_t          use = len;
      uint32_t        i;

      memcpy(copy, data, len);
      seed = seed * 1103515245u + 12345u;
      if (round % 3 == 0)
         use = (seed >> 8) % (len + 1);            /* cut short */
      else
      {
         unsigned k, changes = 1 + (seed >> 28);
         for (k = 0; k < changes; k++)
         {
            seed = seed * 1103515245u + 12345u;
            copy[(seed >> 8) % len] ^= (uint8_t)(1u << (seed & 7));
         }
      }
      {
         /* Whatever it is taken for in memory, it is taken for the same
          * when it is read: the same verdict, the same members, the same
          * bytes or the same refusal for each. */
         rrar_archive_t *b = NULL;
         file_t          f;
         int             res_a, res_b;

         f.data = copy;
         f.len  = use;
         res_a  = rrar_archive_open(&a, copy, use);
         res_b  = rrar_archive_open_read(&b, use, read_cb, &f);
         CHECK(res_a == res_b, file);
         CHECK((a != NULL) == (b != NULL), file);
         if (a && b)
         {
            CHECK(rrar_archive_num_entries(a) == rrar_archive_num_entries(b), file);
            for (i = 0; i < rrar_archive_num_entries(a)
                  && i < rrar_archive_num_entries(b); i++)
            {
               const rrar_entry_t *ea = rrar_archive_entry(a, i);
               const rrar_entry_t *eb = rrar_archive_entry(b, i);
               uint8_t *oa = NULL, *ob = NULL;
               size_t   la = 0, lb = 0;
               int      xa, xb;

               CHECK(ea->name_len == strlen(ea->name)
                     && eb->name_len == ea->name_len
                     && !strcmp(ea->name, eb->name) && ea->size == eb->size
                     && ea->supported == eb->supported && ea->is_dir == eb->is_dir, file);
               if (ea->is_dir || ea->size > 64u * 1024 * 1024)
                  continue;
               xa = rrar_archive_extract(a, i, &oa, &la);
               xb = rrar_archive_extract(b, i, &ob, &lb);
               CHECK(xa == xb && la == lb, file);
               if (oa && ob && la == lb)
                  CHECK(!memcmp(oa, ob, la), file);
               free(oa);
               free(ob);
            }
         }
         rrar_archive_close(b);
         if (res_a != RRAR_OK)
         {
            rrar_archive_close(a);
            continue;
         }
      }
      for (i = 0; i < rrar_archive_num_entries(a); i++)
      {
         const rrar_entry_t *e = rrar_archive_entry(a, i);
         uint8_t *out = NULL;
         size_t   out_len = 0;

         /* (a size that was changed into gigabytes is only refused for
          * want of memory: not what this is after) */
         if (e->is_dir || e->size > 64u * 1024 * 1024)
            continue;
         if (rrar_archive_extract(a, i, &out, &out_len) == RRAR_OK)
         {
            CHECK(out_len == e->size, file);
            /* (an archive with no CRC-32s has nothing to hold it to) */
            if (e->has_crc)
               CHECK(encoding_crc32(0, out, out_len) == e->crc, file);
         }
         else
            CHECK(out == NULL, file);
         free(out);
      }
      rrar_archive_close(a);
   }
   free(copy);
   free(data);
}

/* A member of @n octets in a dictionary of 128 KiB << @dict, written:
 * whole and streamed out, every way it is read, what was written */
static void written(const char *what, unsigned dict, size_t n,
      const r5_filter_t *f, unsigned nf)
{
   r5_bits_t       b;
   uint8_t        *d = (uint8_t*)malloc(n);
   uint8_t        *arc, *out = NULL;
   size_t          len, out_len = 0;
   rrar_archive_t *a = NULL;
   file_t          file;
   int             mode;

   memset(&b, 0, sizeof(b));
   r5_rng = 1;
   r5_member(&b, d, n, ((uint32_t)0x20000 << dict) - 1, f, nf);
   r5_expect(d, f, nf);
   arc = r5_archive(&b, "written.bin", n, encoding_crc32(0, d, n), dict,
         &len);
   free(b.d);
   file.data = arc;
   file.len  = len;
   for (mode = 0; mode < 2; mode++)
   {
      a = NULL;
      if (mode)
         CHECK(rrar_archive_open_read(&a, len, read_cb, &file) == RRAR_OK, what);
      else
         CHECK(rrar_archive_open(&a, arc, len) == RRAR_OK, what);
      if (!a)
         continue;
      CHECK(rrar_archive_num_entries(a) == 1
            && rrar_archive_entry(a, 0)->size == n
            && rrar_archive_entry(a, 0)->supported, what);
      CHECK(rrar_archive_extract(a, 0, &out, &out_len) == RRAR_OK
            && out_len == n && !memcmp(out, d, n), what);
      free(out);
      out = NULL;
      check_sunk(a, 0, d, n, what);
      rrar_archive_close(a);
   }
   free(arc);
   free(d);
}

/* Grow the entry array and name storage repeatedly, with one header
 * larger than the read-ahead buffer between runs of short headers. */
static void check_header_walk(void)
{
   static const uint8_t sig[] = { 'R', 'a', 'r', '!', 0x1a, 7, 1, 0 };
   r5_bits_t o = {0}, h = {0};
   rrar_archive_t *a = NULL;
   file_t file;
   unsigned i, j;
   for (i = 0; i < sizeof(sig); i++)
      r5_byte(&o, sig[i]);
   r5_vint(&h, 1);
   r5_vint(&h, 0);
   r5_vint(&h, 0);
   r5_header(&o, &h);
   for (i = 0; i < 512; i++)
   {
      char name[32];
      unsigned pad = i == 256 ? 5000 : 0;
      snprintf(name, sizeof(name), "images\\%04u.jpg", i);
      h.len = 0;
      r5_vint(&h, 2);
      /* Common flags, file flags, size, attributes, method, host. */
      for (j = 0; j < 6; j++)
         r5_vint(&h, 0);
      r5_vint(&h, strlen(name) + pad);
      for (j = 0; j < pad; j++)
         r5_byte(&h, 'x');
      for (j = 0; name[j]; j++)
         r5_byte(&h, name[j]);
      r5_header(&o, &h);
      if (i == 0)
      {
         size_t saved = o.len;
         h.len = 0;
         r5_vint(&h, 5);
         r5_vint(&h, 0);
         r5_vint(&h, 0);
         r5_header(&o, &h);
         file.data = o.d;
         file.len = o.len;
         file.calls = 0;
         file.bytes = 0;
         CHECK(rrar_archive_open_read(&a, file.len, count_reads, &file) == RRAR_OK,
               "read small archive");
         CHECK(file.calls == 1, "read signature and directory together");
         rrar_archive_close(a);
         a = NULL;
         o.len = saved;
      }
   }
   h.len = 0;
   r5_vint(&h, 5);
   r5_vint(&h, 0);
   r5_vint(&h, 0);
   r5_header(&o, &h);
   file.data = o.d;
   file.len = o.len;
   file.calls = 0;
   file.bytes = 0;
   CHECK(rrar_archive_open_read(&a, file.len, count_reads, &file) == RRAR_OK,
         "read dense headers");
   if (a)
   {
      CHECK(file.calls < 32, "reuse nearby headers");
      CHECK(file.bytes <= file.len, "avoid rereading partial headers");
      CHECK(rrar_archive_num_entries(a) == 512, "all headers");
      for (i = 0; i < 512; i++)
      {
         const rrar_entry_t *e = rrar_archive_entry(a, i);
         char name[32];
         unsigned pad = i == 256 ? 5000 : 0;
         snprintf(name, sizeof(name), "images/%04u.jpg", i);
         CHECK(e && strlen(e->name) == pad + strlen(name)
               && !strcmp(e->name + pad, name), "stable member name");
      }
      rrar_archive_close(a);
   }
   free(h.d);
   free(o.d);
}

int main(int argc, char **argv)
{
   static const struct expect lowdist[] = {
      { "lowdist-reset.bin", 64, 0x6ff838dcu, 0 },
   };
   static const struct expect best[] = {
      { "LibarchiveAddingTest.html", 20111, 0x5e05a663u, 0 },
      { "testlink", 25, 0x11fcd3f1u, 0 },
      { "testdir/test.txt", 20, 0xbec8a242u, 0 },
      { "testdir/LibarchiveAddingTest.html", 20111, 0x5e05a663u, 0 },
      { "testdir", 0, 0, 1 },
      { "testemptydir", 0, 0, 1 },
   };
   static const struct expect filter[] = {
      { "bsdcat.exe", 204288, 0x4db10349u, 0 },
   };
   static const struct expect unicode[] = {
      { "\xe8\xa1\xa8\xe3\x81\xa0\xe3\x82\x88/\xe6\x96\xb0\xe3\x81\x97\xe3\x81\x84\xe3\x83\x95\xe3\x82\xa9\xe3\x83\xab\xe3\x83\x80/"
        "\xe6\x96\xb0\xe8\xa6\x8f\xe3\x83\x86\xe3\x82\xad\xe3\x82\xb9\xe3\x83\x88 \xe3\x83\x89\xe3\x82\xad\xe3\x83\xa5\xe3\x83\xa1\xe3\x83\xb3\xe3\x83\x88.txt",
        0, 0, 0 },
      { "\xe8\xa1\xa8\xe3\x81\xa0\xe3\x82\x88/\xe3\x83\x95\xe3\x82\xa1\xe3\x82\xa4\xe3\x83\xab", 54, 0x5dfb8225u, 0 },
      { "abcdefghijklmnopqrs\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88.txt", 16, 0x15b6d005u, 0 },
      { "\xe8\xa1\xa8\xe3\x81\xa0\xe3\x82\x88", 0, 0, 1 },
   };
   static const struct expect conversion[] = {
      /* PPMd blocks between LZ blocks, the reading handed over each way */
      { "ppmd_lzss_conversion_test.txt", 241647978, 0xf72b4477u, 0 },
   };
   /* RAR 5 */
   static const struct expect five_stored[] = {
      { "helloworld.txt", 29, 0x95a043b4u, 0, 0 },
   };
   static const struct expect five_compressed[] = {
      { "test.bin", 1200, 0x7cca70cdu, 0, 0 },
   };
   static const struct expect five_arm[] = {
      { "elf-Linux-ARMv7-ls", 90808, 0x886f91ebu, 0, 0 },
   };
   static const struct expect five_solid[] = {
      { "test1.bin", 4096, 0x7e13b2c6u, 0, 0 },
      { "test2.bin", 4096, 0xf166afcbu, 0, 0 },
      { "test4.bin", 4096, 0x10c43ed4u, 0, 0 },
   };
   /* the same files in each: what goes on from one member to the next */
   static const struct expect solid[] = {
      { "1.txt", 60000, 0x4f252823u, 0, 0 },
      { "2.exe", 60000, 0x9954c332u, 0, 0 },
      { "3.empty", 0, 0, 0, 0 },
      { "4.sto", 900, 0xd4c87a57u, 0, 0 },
      { "5.wav", 24044, 0x2c032a39u, 0, 0 },
      { "6.dat", 5900000, 0x9172bc55u, 0, 0 },
      { "7.exe", 59000, 0x948825e9u, 0, 0 },
      { "8.txt", 69999, 0x31acb271u, 0, 0 },
   };
   static const char *const solids[] = {
      "solid_lz.rar", "solid_ppmd.rar", "rar5_solid_filters.rar"
   };
   static const struct expect five_blake2[] = {
      { "cebula.txt", 814, 0x7e5ec49eu, 0, 0 },
   };
   const char *dir;
   unsigned    i;

   if (argc > 2)
   {
      fprintf(stderr, "usage: rrar_archive_test [dir]\n");
      return 2;
   }
   dir = argc == 2 ? argv[1] : "archives";

   check_header_walk();
   check(dir, "lowdist_reset.rar", lowdist, sizeof(lowdist) / sizeof(lowdist[0]));
   check(dir, "compress_best.rar", best, sizeof(best) / sizeof(best[0]));
   check(dir, "filter.rar", filter, sizeof(filter) / sizeof(filter[0]));
   check(dir, "unicode.rar", unicode, sizeof(unicode) / sizeof(unicode[0]));
   check(dir, "ppmd_lzss_conversion.rar", conversion, sizeof(conversion) / sizeof(conversion[0]));

   check(dir, "rar5_stored.rar", five_stored, sizeof(five_stored) / sizeof(five_stored[0]));
   check(dir, "rar5_compressed.rar", five_compressed, sizeof(five_compressed) / sizeof(five_compressed[0]));
   check(dir, "rar5_arm.rar", five_arm, sizeof(five_arm) / sizeof(five_arm[0]));
   check(dir, "rar5_multiple_files_solid.rar", five_solid, sizeof(five_solid) / sizeof(five_solid[0]));
   check(dir, "rar5_blake2.rar", five_blake2, sizeof(five_blake2) / sizeof(five_blake2[0]));

   for (i = 0; i < sizeof(solids) / sizeof(solids[0]); i++)
   {
      check(dir, solids[i], solid, sizeof(solid) / sizeof(solid[0]));
      check_solid(dir, solids[i]);
      mangle(dir, solids[i], 30);
   }
   check_solid(dir, "rar5_multiple_files_solid.rar");

   mangle(dir, "rar5_stored.rar", 300);
   mangle(dir, "rar5_compressed.rar", 300);
   mangle(dir, "rar5_arm.rar", 300);
   mangle(dir, "rar5_multiple_files_solid.rar", 300);
   mangle(dir, "rar5_blake2.rar", 300);
   mangle(dir, "lowdist_reset.rar", 300);
   mangle(dir, "compress_best.rar", 300);
   mangle(dir, "filter.rar", 300);
   mangle(dir, "unicode.rar", 300);

   {
      /* what is no RAR, and what is one of a kind not read */
      rrar_archive_t *a = (rrar_archive_t *)1;
      static const uint8_t rar6[] = { 'R', 'a', 'r', '!', 0x1a, 0x07, 0x02, 0x00, 0, 0, 0, 0 };
      static const uint8_t rar5[] = { 'R', 'a', 'r', '!', 0x1a, 0x07, 0x01, 0x00, 0, 0, 0, 0 };
      CHECK(rrar_archive_open(&a, (const uint8_t *)"PK\3\4....", 8) == RRAR_ERROR_DATA && !a, "zip");
      CHECK(rrar_archive_open(&a, rar6, sizeof(rar6)) == RRAR_ERROR_UNSUPPORTED && !a, "a later container");
      CHECK(rrar_archive_open(&a, rar5, sizeof(rar5)) == RRAR_ERROR_DATA && !a, "rar5 with no headers");
      CHECK(rrar_archive_open(&a, rar5, 3) == RRAR_ERROR_PARAM && !a, "short");
   }

   {
      /* delta over three channels and E8, each across where the ring
       * of a 4 MiB dictionary comes round */
      static const r5_filter_t four[] = {
         { 3500000, 1000000, 0, 3 },
         { 7600000, 1000000, 1, 0 },
      };
      /* the same round a 32 MiB one */
      static const r5_filter_t big[] = {
         { 33500000, 1200000, 1, 0 },
      };
      written("written, 4 MiB dictionary", 5, 10000000, four, 2);
      written("written, 32 MiB dictionary", 8, 40000000, big, 1);
   }

   if (failures)
   {
      printf("%d checks failed\n", failures);
      return 1;
   }
   printf("rrar_archive_test: PASS\n");
   return 0;
}
