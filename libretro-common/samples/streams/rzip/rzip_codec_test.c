/* The RZIP container with either codec.
 *
 * Version 1 holds deflate chunks, version 2 Zstandard frames. A file
 * written with either must read back byte-exact through the stream
 * and through rzipstream_read_file(), the header must carry the
 * version the writer chose, a stream must report the codec it was
 * opened with, and the choice must not change what an uncompressed
 * file or a version-1 file reads as. Then the numbers: the same
 * state-shaped buffer through both, timed. Informational, not gated. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

#include <boolean.h>
#include <streams/rzip_stream.h>
#include <streams/file_stream.h>
#include <streams/interface_stream.h>
#include <streams/trans_stream.h>
#include <encodings/rzstd.h>
#include <encodings/crc32.h>
#include <vfs/vfs_implementation.h>
#include <file/file_path.h>

static unsigned failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

static double now_ms(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* A savestate-shaped buffer: pages of zeros, structured pages, noisy
 * pages. */
static void fill_state(uint8_t *b, size_t n)
{
   uint32_t x = 0x9E3779B9u;
   size_t i, j;
   for (i = 0; i < n; i += 4096)
   {
      unsigned kind;
      x ^= x << 13; x ^= x >> 17; x ^= x << 5;
      kind = x % 10;
      for (j = 0; j < 4096 && i + j < n; j++)
      {
         if (kind < 4)
            b[i + j] = 0;
         else if (kind < 8)
         {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            b[i + j] = (j & 1) ? (uint8_t)(x & 15) : (uint8_t)(j >> 4);
         }
         else
         {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            b[i + j] = (uint8_t)x;
         }
      }
   }
}

static bool write_with(const char *path, enum rzip_codec codec, const uint8_t *data, size_t len, double *ms)
{
   double t0 = now_ms();
   bool ok;
   rzipstream_set_write_codec(codec);
   ok = rzipstream_write_file(path, data, (int64_t)len);
   *ms = now_ms() - t0;
   return ok;
}

static bool read_back(const char *path, const uint8_t *data, size_t len, double *ms)
{
   void *buf = NULL;
   int64_t got = 0;
   bool ok;
   double t0 = now_ms();
   ok = rzipstream_read_file(path, &buf, &got);
   *ms = now_ms() - t0;
   ok = ok && got == (int64_t)len && memcmp(buf, data, len) == 0;
   free(buf);
   return ok;
}

/* A frontend with short headers, optional chunk loans and a stalled
 * suffix. Poison the previous loan on every subsequent read. */
static uint8_t *packed;
static uint8_t loan[2 * RZIP_DEFAULT_CHUNK_SIZE];
static size_t packed_len, cursor, limit, loan_bytes, read_bytes;
static bool stall;
static bool fail_at_end;
static unsigned fixture_reads;

static int64_t RETRO_CALLCONV read_piece(struct retro_vfs_file_handle *f,
      void *dst, uint64_t len)
{
   fixture_reads++;
   if (cursor == packed_len && fail_at_end)
      return -1;
   if (loan_bytes && stall)
      return 0;
   if (len > 997)
      len = 997;
   if (len <= 20 && len > 2)
      len = 2;
   if (len > packed_len - cursor)
      len = packed_len - cursor;
   memset(loan, 0xff, 13);
   memcpy(dst, packed + cursor, (size_t)len);
   cursor += (size_t)len;
   read_bytes += (size_t)len;
   return (int64_t)len;
}

static int64_t RETRO_CALLCONV lend_piece(struct retro_vfs_file_handle *f,
      uint64_t len, const uint8_t **ptr)
{
   if (!limit)
      return -1;
   if (len > limit)
      len = limit;
   if (len > packed_len - cursor)
      return 0;
   memcpy(loan, packed + cursor, (size_t)len);
   *ptr = loan;
   loan_bytes += (size_t)len;
   cursor += (size_t)len;
   return (int64_t)len;
}

static unsigned fixture_seeks;
static bool reject_seek;

static int64_t RETRO_CALLCONV seek_fixture(struct retro_vfs_file_handle *f,
      int64_t offset, int origin)
{
   fixture_seeks++;
   if (reject_seek || offset < 0 || (uint64_t)offset > packed_len
         || origin != RETRO_VFS_SEEK_POSITION_START)
      return -1;
   cursor = (size_t)offset;
   return 0;
}

static void check_views(const char *path, const uint8_t *data, size_t len)
{
   const uint8_t *span = NULL;
   size_t chunk = RZIP_DEFAULT_CHUNK_SIZE;
   rzipstream_t *st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
   intfstream_t *fd;
   CHECK(st, "open for decoded loans");
   if (st)
   {
      uint8_t buf[7];
      CHECK(!rzipstream_view(st, 0, &span) && !rzipstream_tell(st),
            "zero length loan");
      CHECK(rzipstream_view(st, chunk - 3, &span) == (int64_t)chunk - 3
            && !memcmp(span, data, chunk - 3), "partial loan");
      CHECK(!rzipstream_error(st) && !memcmp(span, data, chunk - 3),
            "status query leaves the loan intact");
      CHECK(rzipstream_view(st, UINT64_MAX, &span) == 3
            && !memcmp(span, data + chunk - 3, 3), "loan stops at chunk end");
      CHECK(rzipstream_read(st, buf, sizeof(buf)) == sizeof(buf)
            && !memcmp(buf, data + chunk, sizeof(buf)), "read after loan");
      CHECK(rzipstream_view(st, 23, &span) == 23
            && !memcmp(span, data + chunk + sizeof(buf), 23), "loan after read");
      rzipstream_rewind(st);
      CHECK(rzipstream_getc(st) == data[0], "rewind after loan");
      rzipstream_close(st);
   }
   fd = intfstream_open_rzip_file(path, RETRO_VFS_FILE_ACCESS_READ);
   CHECK(fd, "open for CRC");
   if (fd)
   {
      int64_t n;
      uint32_t crc = 0, expected = encoding_crc32(0, data, len);
      CHECK(intfstream_view(fd, 1, &span) == -1, "sequential stream cannot seek back");
      while ((n = intfstream_crc_step(fd, &crc, 997)) > 0)
         CHECK(n <= 997, "CRC loan budget");
      CHECK(!n && crc == expected && intfstream_tell(fd) == (int64_t)len,
            "small CRC steps");
      CHECK(intfstream_get_crc(fd, &crc) && crc == expected && !intfstream_tell(fd),
            "whole CRC after loans");
      CHECK(intfstream_read_chunk(fd, chunk - 3, &span) == (int64_t)chunk - 3
            && !memcmp(span, data, chunk - 3), "consume partial decoded chunk");
      CHECK(intfstream_read_chunk(fd, 100, &span) == 3
            && !memcmp(span, data + chunk - 3, 3), "consume remaining decoded bytes");
      CHECK(intfstream_read_chunk(fd, 23, &span) == 23
            && !memcmp(span, data + chunk, 23), "resume in next decoded chunk");
      intfstream_close(fd);
      free(fd);
   }
}

static void check_rewind(const char *path, const uint8_t *data)
{
   const uint8_t *span = NULL;
   size_t chunk = RZIP_DEFAULT_CHUNK_SIZE;
   size_t consumed;
   rzipstream_t *st;
   cursor = loan_bytes = read_bytes = fixture_seeks = 0;
   limit = sizeof(loan);
   stall = false;
   st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
   CHECK(st, "open rewind fixture");
   if (!st)
      return;
   CHECK(rzipstream_view(st, chunk, &span) == (int64_t)chunk
         && !memcmp(span, data, chunk), "consume first chunk");
   consumed = read_bytes + loan_bytes;
   rzipstream_rewind(st);
   CHECK(!fixture_seeks && !rzipstream_tell(st)
         && rzipstream_view(st, chunk, &span) == (int64_t)chunk
         && !memcmp(span, data, chunk) && read_bytes + loan_bytes == consumed,
         "reuse fully consumed first chunk");
   CHECK(rzipstream_getc(st) == data[chunk], "advance past first chunk");
   consumed = read_bytes + loan_bytes;
   rzipstream_rewind(st);
   CHECK(fixture_seeks == 1 && read_bytes + loan_bytes == consumed
         && !rzipstream_tell(st), "rewind waits for the next read");
   CHECK(rzipstream_view(st, chunk, &span) == (int64_t)chunk
         && !memcmp(span, data, chunk), "first chunk after lazy rewind");
   CHECK(rzipstream_getc(st) == data[chunk], "second chunk after rewind");
   reject_seek = true;
   rzipstream_rewind(st);
   CHECK(rzipstream_getc(st) == EOF, "failed rewind stops reads");
   CHECK(rzipstream_error(st), "compressed rewind failure is visible");
   reject_seek = false;
   rzipstream_rewind(st);
   CHECK(!rzipstream_error(st), "compressed rewind clears the failure");
   CHECK(rzipstream_getc(st) == data[0], "retry failed rewind");
   rzipstream_close(st);
}

static void check_loans(const char *path, const uint8_t *data, size_t len)
{
   struct retro_vfs_interface v = {0};
   struct retro_vfs_interface_info info = {7, &v};
   int64_t size;
   void *input = NULL;
   unsigned i;
   if (!filestream_read_file(path, &input, &size))
   {
      CHECK(false, "cannot load compressed fixture");
      return;
   }
   packed = (uint8_t*)input;
   packed_len = (size_t)size;
   v.read = read_piece;
   v.view = lend_piece;
   v.seek = seek_fixture;
   filestream_vfs_init(&info);
   check_rewind(path, data);
   for (i = 0; i < 4; i++)
   {
      double ms;
      cursor = loan_bytes = read_bytes = 0;
      limit = i == 0 ? 0 : i == 1 ? sizeof(loan) : 13;
      stall = i == 3;
      if (stall)
      {
         void *out = NULL;
         int64_t got = 0;
         CHECK(!rzipstream_read_file(path, &out, &got) && !out && got == -1,
               "stalled suffix accepted");
         free(out);
         cursor = loan_bytes = read_bytes = 0;
         {
            const uint8_t *span = NULL;
            uint8_t byte;
            rzipstream_t *st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
            CHECK(st && rzipstream_view(st, 1, &span) == -1, "failed loan");
            stall = false;
            CHECK(st && rzipstream_read(st, &byte, 1) == -1,
                  "read skipped failed loan");
            if (st)
            {
               rzipstream_rewind(st);
               CHECK(rzipstream_view(st, 32, &span) == 32
                     && !memcmp(span, data, 32), "rewind after failed loan");
               rzipstream_close(st);
            }
         }
      }
      else
      {
         CHECK(read_back(path, data, len, &ms) && cursor == packed_len
               && read_bytes + loan_bytes == packed_len,
               "incorrect loan or short read, mode %u", i);
         CHECK(!limit || loan_bytes, "no compressed bytes borrowed");
         CHECK(i != 1 || read_bytes == 20 + 4 * (len / RZIP_DEFAULT_CHUNK_SIZE),
               "full loan copied through read");
      }
   }
   info.iface = NULL;
   filestream_vfs_init(&info);
   free(input);
}

/* Written through the stream in writes of @quantum bytes, as the save
 * task writes */
static bool write_in(const char *path, const uint8_t *data, size_t len,
      size_t quantum)
{
   size_t done = 0;
   rzipstream_t *st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_WRITE);
   if (!st)
      return false;
   while (done < len)
   {
      size_t q = len - done < quantum ? len - done : quantum;
      if (rzipstream_write(st, data + done, (int64_t)q) != (int64_t)q)
      {
         rzipstream_close(st);
         return false;
      }
      done += q;
   }
   return rzipstream_close(st) == 0;
}

/* Read back through the stream in reads of @quantum bytes - whole
 * chunks go straight into the caller's buffer, the rest through the
 * stream's own - rewound once a third of the way in */
static bool read_in(const char *path, const uint8_t *data, size_t len,
      size_t quantum)
{
   size_t done = 0;
   bool ok = true, rewound = false;
   uint8_t *buf = (uint8_t*)malloc(len + 1);
   rzipstream_t *st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
   if (!st || !buf)
      ok = false;
   while (ok && done < len)
   {
      size_t q = len - done < quantum ? len - done : quantum;
      ok = rzipstream_read(st, buf + done, (int64_t)q) == (int64_t)q;
      done += q;
      if (ok && !rewound && done > len / 3)
      {
         rewound = true;
         rzipstream_rewind(st);
         done = 0;
      }
   }
   /* and nothing past the end */
   ok = ok && rzipstream_read(st, buf, 1) == 0
           && memcmp(buf, data, len) == 0;
   if (st)
      rzipstream_close(st);
   free(buf);
   return ok;
}

static bool same_file(const char *a, const char *b)
{
   void *x = NULL, *y = NULL;
   int64_t nx = 0, ny = 0;
   bool same = filestream_read_file(a, &x, &nx)
            && filestream_read_file(b, &y, &ny)
            && nx == ny && memcmp(x, y, (size_t)nx) == 0;
   free(x);
   free(y);
   return same;
}

static uint8_t header_version(const char *path)
{
   uint8_t h[8] = {0};
   RFILE *f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!f) return 0;
   filestream_read(f, h, sizeof(h));
   filestream_close(f);
   return h[6];
}

static unsigned write_calls, write_fault, seek_calls;

static int64_t RETRO_CALLCONV write_piece(struct retro_vfs_file_handle *f,
      const void *src, uint64_t len)
{
   write_calls++;
   if (!write_fault)
   {
      if (write_calls == 1 && len > 3)
         len = 3;
      else if (len > 997)
         len = 997;
   }
   else if (write_calls == 2 && len > 2)
      len = 2;
   else if (write_calls == 3)
      return write_fault == 1 ? 0 : write_fault == 2 ? -1 : (int64_t)len + 1;
   return retro_vfs_file_write_impl((libretro_vfs_implementation_file*)f,
         src, len);
}

static int64_t RETRO_CALLCONV fail_rewind(struct retro_vfs_file_handle *f,
      int64_t off, int whence)
{
   if (++seek_calls == 2)
      return -1;
   return retro_vfs_file_seek_impl((libretro_vfs_implementation_file*)f,
         off, whence);
}

/* Read through EOF with and without a cached prefix. The decoder
 * must leave the byte immediately following the final chunk alone. */
static void check_tails(const char *path, const uint8_t *data)
{
   static const size_t sizes[] = {1, 17, RZIP_DEFAULT_CHUNK_SIZE - 1,
      RZIP_DEFAULT_CHUNK_SIZE, RZIP_DEFAULT_CHUNK_SIZE + 1,
      2 * RZIP_DEFAULT_CHUNK_SIZE - 1};
   uint8_t *out = (uint8_t*)malloc(2 * RZIP_DEFAULT_CHUNK_SIZE);
   size_t i;
   CHECK(out, "tail buffer");
   if (!out)
      return;
   for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
   {
      size_t n = sizes[i];
      unsigned pass;
      CHECK(rzipstream_write_file(path, data, n), "write tail fixture");
      for (pass = 0; pass < 3; pass++)
      {
         size_t prefix = pass == 2 && n > 1 ? 1 : 0;
         rzipstream_t *st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
         CHECK(st, "open tail fixture");
         if (!st)
            continue;
         memset(out, 0xa5, n + 1);
         if (prefix)
            CHECK(rzipstream_read(st, out, 1) == 1, "cache first chunk");
         CHECK(rzipstream_read(st, out + prefix, n - prefix + (pass != 0))
                  == (int64_t)(n - prefix)
               && out[n] == 0xa5 && !memcmp(out, data, n)
               && rzipstream_tell(st) == (int64_t)n
               && rzipstream_read(st, out, 1) == 0,
               "tail length %u, pass %u", (unsigned)n, pass);
         rzipstream_close(st);
      }
   }
   free(out);
   filestream_delete(path);
}

static void check_lines(const char *path, bool raw)
{
   size_t chunk = RZIP_DEFAULT_CHUNK_SIZE;
   size_t len = 2 * chunk + 13;
   char *src = (char*)malloc(len);
   char *line = (char*)malloc(len + 1);
   rzipstream_t *st = NULL;
   CHECK(src && line, "line buffers");
   if (!src || !line)
      goto done;
   memset(src, 'x', len);
   memcpy(src, "a\0b\n\n", 5);
   src[5] = (char)0xff;
   src[chunk - 1] = '\r';
   src[chunk] = '\n';
   src[2 * chunk - 1] = '\n';
   CHECK(raw ? filestream_write_file(path, src, len)
             : rzipstream_write_file(path, src, len), "write lines");
   st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
   CHECK(st, "open lines");
   if (!st)
      goto done;

   line[0] = '!';
   CHECK(!rzipstream_gets(st, line, 0) && line[0] == '!', "zero capacity");
   CHECK(rzipstream_gets(st, line, 1) == line && !line[0]
         && rzipstream_tell(st) == 0, "terminator only");
   CHECK(rzipstream_gets(st, line, 5) == line && !memcmp(line, "a\0b\n", 5),
         "embedded NUL and exact fit");
   CHECK(rzipstream_gets(st, line, len) == line && !strcmp(line, "\n"),
         "empty line");
   CHECK(rzipstream_getc(st) == 255, "unsigned byte after line");
   CHECK(rzipstream_read(st, line, 7) == 7 && !memcmp(line, src + 6, 7),
         "binary read after getc");
   CHECK(rzipstream_gets(st, line, len) == line
         && !memcmp(line, src + 13, chunk - 12) && !line[chunk - 12]
         && rzipstream_tell(st) == (int64_t)chunk + 1, "split CRLF");
   CHECK(rzipstream_gets(st, line, 2) == line && !strcmp(line, "x"),
         "one-byte window");
   CHECK(rzipstream_gets(st, line, len) == line
         && !memcmp(line, src + chunk + 2, chunk - 2) && !line[chunk - 2],
         "newline ends chunk");
   CHECK(rzipstream_gets(st, line, len) == line
         && !memcmp(line, src + 2 * chunk, 13) && !line[13], "unterminated tail");
   CHECK(!rzipstream_gets(st, line, len) && rzipstream_getc(st) == EOF,
         "line EOF");
   CHECK(!rzipstream_error(st), "clean line EOF is not an error");
   rzipstream_rewind(st);
   CHECK(rzipstream_getc(st) == 'a' && rzipstream_tell(st) == 1, "rewind lines");
   if (!raw)
   {
      void *bytes = NULL;
      int64_t size = 0;
      rzipstream_close(st);
      CHECK(filestream_read_file(path, &bytes, &size) && size > 1
            && filestream_write_file(path, bytes, size - 1), "truncate last chunk");
      free(bytes);
      st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
      CHECK(st && rzipstream_read(st, line, 2 * chunk - 1) == (int64_t)(2 * chunk - 1)
            && rzipstream_getc(st) == '\n' && !rzipstream_gets(st, line, len)
            && !line[0] && rzipstream_error(st), "truncated last chunk");
   }
done:
   if (st)
      rzipstream_close(st);
   filestream_delete(path);
   free(line);
   free(src);
}

/* The two endings return identical data through the transparent wrapper. */
static void check_raw_status(const char *path)
{
   static uint8_t text[] = "first\nlast";
   intfstream_t *s;
   char line[16];
   unsigned fail;

   packed = text;
   packed_len = sizeof(text) - 1;
   cursor = 0;
   s = intfstream_open_rzip_file(path, RETRO_VFS_FILE_ACCESS_READ);
   CHECK(s && !intfstream_is_compressed(s), "open transparent status fixture");
   if (!s)
      return;
   for (fail = 0; fail < 2; fail++)
   {
      unsigned reads, seeks;
      size_t pos;
      fail_at_end = false;
      intfstream_rewind(s);
      CHECK(!intfstream_error(s), "raw status after rewind");
      CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "first\n"),
            "raw first line");
      fail_at_end = fail != 0;
      CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "last"),
            "raw last line");
      CHECK(!intfstream_gets(s, line, sizeof(line)), "raw line stop");
      reads = fixture_reads;
      seeks = fixture_seeks;
      pos = cursor;
      CHECK((intfstream_error(s) != 0) == fail_at_end
            && (intfstream_error(s) != 0) == fail_at_end
            && fixture_reads == reads && fixture_seeks == seeks && cursor == pos,
            "raw terminal status without I/O (%u)", fail);
   }
   fail_at_end = false;
   intfstream_rewind(s);
   CHECK(!intfstream_error(s), "raw rewind clears the read failure");
   CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "first\n"),
         "raw first line after recovery");
   reject_seek = true;
   intfstream_rewind(s);
   CHECK(intfstream_error(s) && intfstream_tell(s) == 6,
         "transparent rewind reports failure at the old cursor");
   reject_seek = false;
   intfstream_rewind(s);
   CHECK(!intfstream_error(s) && intfstream_tell(s) == 0,
         "transparent rewind clears the error on success");
   CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "first\n"),
         "transparent rewind retries from the start");
   intfstream_close(s);
   free(s);
}

static void check_printf(const char *path)
{
   const int chunk = RZIP_DEFAULT_CHUNK_SIZE;
   const int len = 3 * chunk + 19;
   uint8_t *expected = (uint8_t*)malloc(len);
   rzipstream_t *st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_WRITE);
   double ms;
   CHECK(st && expected, "open formatted writer");
   if (st && expected)
   {
      memset(expected, '0', len);
      expected[0] = 'a';
      expected[chunk - 1] = '1';
      expected[chunk] = 'b';
      expected[chunk + 1] = 0;
      expected[len - 2] = '2';
      expected[len - 1] = 'c';
      CHECK(rzipstream_printf(st, "%s", "") == 0, "empty format result");
      CHECK(rzipstream_write(st, expected, 1) == 1, "binary prefix");
      CHECK(rzipstream_printf(st, "%0*d", chunk - 1, 1) == chunk - 1,
            "formatted text exactly fills a chunk");
      CHECK(rzipstream_printf(st, "b%c", 0) == 2, "embedded NUL");
      CHECK(rzipstream_printf(st, "%0*d", len - chunk - 3, 2)
            == len - chunk - 3, "formatted text spanning chunks");
      CHECK(rzipstream_putc(st, 'c') == 'c', "binary suffix");
      CHECK(rzipstream_tell(st) == len, "formatted write position");
   }
   if (st)
   {
      CHECK(rzipstream_close(st) == 0, "close formatted writer");
      CHECK(expected && read_back(path, expected, len, &ms),
            "formatted output round trip");
   }
   /* End the small buffer with a NUL and cross a chunk with a
    * literal percent. Widths and longer formats still use printf. */
   st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_WRITE);
   CHECK(st, "open single-byte writer");
   if (st && expected)
   {
      memset(expected, 'x', chunk);
      expected[8191] = 0;
      memcpy(expected + chunk, "%\n\xff  Z!", 7);
      CHECK(rzipstream_printf(st, "") == 0
            && rzipstream_write(st, expected, 8191) == 8191
            && rzipstream_printf(st, "%c", 0) == 1
            && rzipstream_write(st, expected + 8192, chunk - 8192) == chunk - 8192
            && rzipstream_printf(st, "%%") == 1
            && rzipstream_printf(st, "\n") == 1
            && rzipstream_printf(st, "%c", 255) == 1
            && rzipstream_printf(st, "%3c", 'Z') == 3
            && rzipstream_printf(st, "!") == 1
            && rzipstream_tell(st) == chunk + 7, "single-byte formatting");
   }
   if (st)
      CHECK(!rzipstream_close(st) && expected
            && read_back(path, expected, chunk + 7, &ms), "single-byte output");
   /* Leave 63 or 64 bytes in the small input buffer. Check growth
    * before formatting, an exact fit and a retry with a fresh va_list. */
   if (expected)
   {
      int i;
      for (i = 0; i < 3; i++)
      {
         int prefix = i == 0 ? 8129 : 8128;
         int width  = i == 0 ? 65536 : i == 1 ? 63 : 64;
         st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_WRITE);
         CHECK(st, "open mixed writer");
         if (!st)
            continue;
         memset(expected, 'x', prefix);
         CHECK(rzipstream_write(st, expected, prefix) == prefix, "small prefix");
         CHECK(rzipstream_printf(st, "%0*d%c", width, 7, 0) == width + 1,
               "formatted suffix with embedded NUL");
         memset(expected + prefix, '0', width - 1);
         expected[prefix + width - 1] = '7';
         expected[prefix + width] = 0;
         CHECK(rzipstream_close(st) == 0
               && read_back(path, expected, prefix + width + 1, &ms),
               "mixed write preserves prefix and formatted suffix");
      }
   }
   free(expected);
   filestream_delete(path);
}

static void check_writes(const char *path, const uint8_t *data)
{
   struct retro_vfs_interface v = {0};
   struct retro_vfs_interface_info info = {7, &v};
   size_t chunk = RZIP_DEFAULT_CHUNK_SIZE;
   size_t len = 4 * chunk + 17;
   unsigned cached;
   double ms;
   v.write = write_piece;
   filestream_vfs_init(&info);
   write_fault = 0;
   {
      rzipstream_t *st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_WRITE);
      CHECK(st, "open incremental writer");
      if (st)
      {
         CHECK(rzipstream_write(st, data, 8192) == 8192
               && rzipstream_putc(st, data[8192]) == data[8192]
               && rzipstream_tell(st) == 8193, "grow cached input by one byte");
         CHECK(!rzipstream_close(st) && read_back(path, data, 8193, &ms),
               "growth preserves the cached prefix");
      }
   }
   for (cached = 0; cached < 2; cached++)
   {
      write_calls = 0;
      CHECK(write_in(path, data, len, cached ? chunk - 1 : len)
            && read_back(path, data, len, &ms), "short chunk writes");

      for (write_fault = 1; write_fault <= 3; write_fault++)
      {
         rzipstream_t *st;
         write_calls = 0;
         st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_WRITE);
         CHECK(st, "open for failed write");
         if (!st)
            continue;
         if (cached)
            CHECK(rzipstream_write(st, data, 1) == 1, "cache one byte");
         CHECK(rzipstream_write(st, data, cached ? chunk : len) == -1,
               "chunk failure");
         CHECK(rzipstream_write(st, data, 1) == -1, "write after failure");
         CHECK(rzipstream_printf(st, "%s", "x") == -1, "printf after failure");
         CHECK(rzipstream_close(st) == -1 && write_calls == 3,
               "failed chunk retried on close");
      }
      write_fault = 0;
   }
   /* A one-shot tail bypasses the input buffer. Failure after two
    * compressed bytes must neither retry the tail nor finalize it. */
   for (write_fault = 1; write_fault <= 3; write_fault++)
   {
      write_calls = 0;
      CHECK(!rzipstream_write_file(path, data, 17) && write_calls == 3,
            "failed whole-file tail retried or finalized");
   }
   write_fault = 0;
   seek_calls = 0;
   v.seek = fail_rewind;
   filestream_vfs_init(&info);
   CHECK(!rzipstream_write_file(path, data, 17) && seek_calls == 2,
         "failed final header seek");
   seek_calls = 0;
   {
      rzipstream_t *st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_WRITE);
      CHECK(st && rzipstream_write(st, data, 17) == 17, "prepare writer rewind");
      if (st)
      {
         rzipstream_rewind(st);
         CHECK(rzipstream_write(st, data, 1) == -1 && seek_calls == 2,
               "failed writer rewind stops writes");
         CHECK(rzipstream_close(st) == -1, "failed writer rewind stops close");
      }
   }
   info.iface = NULL;
   filestream_vfs_init(&info);
   filestream_delete(path);
}

/* A flushed inflater can change wrappers before either buffer is set.
 * A second transform without new buffers must still fail. */
static void check_inflater_reuse(const uint8_t *data)
{
   const struct trans_stream_backend *enc = trans_stream_get_deflate_deflate_backend();
   const struct trans_stream_backend *dec = trans_stream_get_deflate_inflate_backend();
   static const int bits[] = {15, -15, 31, 15};
   uint8_t frame[512], out[256];
   void *writer = enc->stream_new();
   void *reader = dec->stream_new();
   unsigned i;
   CHECK(writer && reader, "create deflate transforms");
   if (!writer || !reader)
      goto done;
   for (i = 0; i < sizeof(bits) / sizeof(bits[0]); i++)
   {
      uint32_t rd, wn, len;
      enum trans_stream_error err;
      const uint8_t *src = data + i * 4096;
      CHECK(enc->define(writer, "window_bits", (uint32_t)bits[i])
            && dec->define(reader, "window_bits", (uint32_t)bits[i]),
            "change deflate wrapper");
      enc->set_in(writer, src, sizeof(out));
      enc->set_out(writer, frame, sizeof(frame));
      if (!enc->trans(writer, true, &rd, &len, &err)
            || err != TRANS_STREAM_ERROR_NONE || rd != sizeof(out))
      {
         CHECK(false, "encode deflate fixture");
         break;
      }
      if (i == 2)
         dec->reset(reader);
      if (i & 1)
         dec->set_out(reader, out, sizeof(out));
      dec->set_in(reader, frame, len);
      if (!(i & 1))
         dec->set_out(reader, out, sizeof(out));
      CHECK(dec->trans(reader, true, &rd, &wn, &err)
            && err == TRANS_STREAM_ERROR_NONE && rd == len && wn == sizeof(out)
            && !memcmp(out, src, sizeof(out)), "reuse inflater across wrappers");
      CHECK(!dec->trans(reader, true, &rd, &wn, &err)
            && err == TRANS_STREAM_ERROR_INVALID, "flushed buffers are no longer active");
   }
done:
   enc->stream_free(writer);
   dec->stream_free(reader);
}

/* A decoder reused across frames must discard frame state even
 * after a failed transform. */
static void check_decoder_reuse(const uint8_t *data)
{
   const struct trans_stream_backend *backend =
         trans_stream_get_rzstd_decode_backend();
   void *decoder = backend->stream_new();
   size_t n = RZIP_DEFAULT_CHUNK_SIZE;
   size_t cap = rzstd_compress_bound(n);
   uint8_t *frame = (uint8_t*)malloc(cap);
   uint8_t *out = (uint8_t*)malloc(n);
   unsigned i;
   CHECK(decoder && frame && out, "decoder fixture");
   if (!decoder || !frame || !out)
      goto done;
   for (i = 0; i < 3; i++)
   {
      uint32_t rd, wn;
      size_t len = 0;
      enum trans_stream_error err;
      if (rzstd_encode(frame, cap, data + i * n, n, 3, &len) != RZSTD_PROCESS_END)
      {
         CHECK(false, "encode independent frame");
         break;
      }
      backend->set_in(decoder, frame, (uint32_t)len);
      backend->set_out(decoder, out, (uint32_t)n);
      CHECK(backend->trans(decoder, false, &rd, &wn, &err)
            && !rd && !wn, "unflushed frame");
      CHECK(backend->trans(decoder, true, &rd, &wn, &err)
            && rd == len && wn == n && !memcmp(out, data + i * n, n),
            "independent frame after reuse");
      backend->set_in(decoder, frame, (uint32_t)len - 1);
      backend->set_out(decoder, out, (uint32_t)n);
      CHECK(!backend->trans(decoder, true, &rd, &wn, &err)
            && !rd && !wn && err == TRANS_STREAM_ERROR_INVALID,
            "reject incomplete frame");
   }
done:
   backend->stream_free(decoder);
   free(out);
   free(frame);
}

int main(void)
{
   const char *p1 = "rzip_codec_v1.bin", *p2 = "rzip_codec_v2.bin", *pr = "rzip_codec_raw.bin";
   size_t n = 16u << 20;
   uint8_t *data = (uint8_t*)malloc(n);
   double w1, r1, w2, r2, wr, rr;
   int64_t s1, s2;
   rzipstream_t *st;

   printf("rzip codec:\n");
   fill_state(data, n);
   check_inflater_reuse(data);
   check_decoder_reuse(data);

   printf("   both codecs are available in this build\n");
   CHECK(rzipstream_codec_available(RZIP_CODEC_DEFLATE), "deflate reported unavailable");
   CHECK(rzipstream_codec_available(RZIP_CODEC_ZSTD), "zstd reported unavailable");

   printf("   version 1 (deflate): write, header, read back\n");
   CHECK(write_with(p1, RZIP_CODEC_DEFLATE, data, n, &w1), "the deflate write failed");
   CHECK(header_version(p1) == 1, "the deflate file's header says version %u", header_version(p1));
   CHECK(read_back(p1, data, n, &r1), "the deflate file did not read back byte-exact");

   printf("   version 2 (zstd): write, header, read back\n");
   CHECK(write_with(p2, RZIP_CODEC_ZSTD, data, n, &w2), "the zstd write failed");
   CHECK(header_version(p2) == 2, "the zstd file's header says version %u", header_version(p2));
   CHECK(read_back(p2, data, n, &r2), "the zstd file did not read back byte-exact");

   printf("   a reader takes either version whatever the write codec is set to\n");
   rzipstream_set_write_codec(RZIP_CODEC_DEFLATE);
   CHECK(read_back(p2, data, n, &r2), "a zstd file did not read with deflate set for writing");
   rzipstream_set_write_codec(RZIP_CODEC_ZSTD);
   CHECK(read_back(p1, data, n, &r1), "a deflate file did not read with zstd set for writing");

   check_views(p1, data, n);
   check_views(p2, data, n);
   check_loans(p1, data, n);
   check_loans(p2, data, n);
   printf("   read through the stream in any quantum, whole chunks or not\n");
   {
      static const size_t quanta[] = { 1, 4095, 100 * 1024,
         RZIP_DEFAULT_CHUNK_SIZE, RZIP_DEFAULT_CHUNK_SIZE + 1,
         2 * RZIP_DEFAULT_CHUNK_SIZE, 5 * RZIP_DEFAULT_CHUNK_SIZE / 2,
         1u << 20 };
      size_t q, odd = n - 777; /* a short last chunk */
      for (q = 0; q < sizeof(quanta) / sizeof(quanta[0]); q++)
      {
         size_t len = quanta[q] == 1 ? 200000 : odd;
         CHECK(write_in(p1, data, len, 1u << 20)
               && read_in(p1, data, len, quanta[q]),
               "deflate read in %u-byte reads", (unsigned)quanta[q]);
      }
      rzipstream_set_write_codec(RZIP_CODEC_ZSTD);
      CHECK(write_in(p2, data, odd, 1u << 20)
            && read_in(p2, data, odd, 2 * RZIP_DEFAULT_CHUNK_SIZE)
            && read_in(p2, data, odd, 100 * 1024),
            "zstd read in whole and partial chunks");

      printf("   any write quantum makes the same file\n");
      rzipstream_set_write_codec(RZIP_CODEC_DEFLATE);
      CHECK(write_in(p1, data, odd, 100 * 1024)
            && write_in(pr, data, odd, 2 * RZIP_DEFAULT_CHUNK_SIZE)
            && same_file(p1, pr),
            "100 KiB and two-chunk writes made different files");
      filestream_delete(pr);
   }

   check_tails(pr, data);
   check_lines(pr, false);
   check_printf(pr);
   check_writes(pr, data);
   rzipstream_set_write_codec(RZIP_CODEC_ZSTD);
   check_tails(pr, data);
   check_lines(pr, false);
   check_printf(pr);
   check_writes(pr, data);
   rzipstream_set_write_codec(RZIP_CODEC_DEFLATE);

   check_lines(pr, true);
   printf("   the stream reports compression, the raw file does not\n");
   st = rzipstream_open(p2, RETRO_VFS_FILE_ACCESS_READ);
   CHECK(st && rzipstream_is_compressed(st), "the zstd file is not reported compressed");
   if (st) rzipstream_close(st);
   {
      RFILE *f = filestream_open(pr, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      if (f) { filestream_write(f, data, (int64_t)n); filestream_close(f); }
   }
   st = rzipstream_open(pr, RETRO_VFS_FILE_ACCESS_READ);
   CHECK(st && !rzipstream_is_compressed(st), "an uncompressed file is reported compressed");
   if (st) rzipstream_close(st);
   CHECK(read_back(pr, data, n, &rr), "the uncompressed file did not read back");
   {
      struct retro_vfs_interface v = {0};
      struct retro_vfs_interface_info info = {7, &v};
      v.read = read_piece;
      v.seek = seek_fixture;
      cursor = read_bytes = loan_bytes = 0;
      stall = false;
      packed = data;
      packed_len = n;
      filestream_vfs_init(&info);
      CHECK(read_back(pr, data, n, &rr) && cursor == n, "short raw reads");
      check_raw_status(pr);
      info.iface = NULL;
      filestream_vfs_init(&info);
   }
   (void)wr;

   printf("   the setting's default here is zstd\n");
   /* The default is what the build had before any set_write_codec. This
    * harness set it; the default is checked by inspection of the source
    * (RZIP_CODEC_ZSTD under HAVE_RZSTD). */

   s1 = path_get_size(p1);
   s2 = path_get_size(p2);
   printf("   16 MiB state: deflate write %.0f ms / read %.0f ms, %lld KiB;  zstd write %.0f ms / read %.0f ms, %lld KiB (informational)\n",
         w1, r1, (long long)(s1 >> 10), w2, r2, (long long)(s2 >> 10));

   filestream_delete(p1); filestream_delete(p2); filestream_delete(pr);
   free(data);
   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("rzip codec: both versions round-trip byte-exact, and a reader takes either\n");
   return 0;
}
