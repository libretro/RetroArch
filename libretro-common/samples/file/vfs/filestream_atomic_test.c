/* Oracle for what an atomic write leaves behind when its rename into
 * place is refused: the old file whole, under its own name or an aside
 * one.
 *
 * Usage: filestream_atomic_test, with no arguments.
 *
 * vfs_implementation.c is compiled into this file so that its fopen
 * goes through a stand-in that can fail with EEXIST.
 */

/* The *_impl functions and the VFS interface's callbacks share a
 * handle type only under VFS_FRONTEND, as in file_stream.c. */
#define VFS_FRONTEND

#include <retro_posix_source.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

enum size_probe_fault
{
   SIZE_PROBE_NONE = 0,
   SIZE_PROBE_END,
   SIZE_PROBE_TELL,
   SIZE_PROBE_REWIND
};

static enum size_probe_fault size_probe_fault;
static unsigned size_probe_seeks;
static FILE *next_stream;

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <windows.h>
static HANDLE WINAPI test_create_file_w(LPCWSTR name, DWORD access,
      DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD create, DWORD flags,
      HANDLE template_file);
static int test_size_seek(FILE *fp, int64_t offset, int whence);
static int64_t test_size_tell(FILE *fp);
#define CreateFileW test_create_file_w
#define _fseeki64   test_size_seek
#define _ftelli64   test_size_tell
#else
#include <unistd.h>
#include <sys/stat.h>
static int test_size_fstat(int fd, struct stat *st);
static int test_size_seek(FILE *fp, off_t offset, int whence);
static off_t test_size_tell(FILE *fp);
#define fstat  test_size_fstat
#define fseeko test_size_seek
#define ftello test_size_tell
#endif

#include <compat/fopen_utf8.h>
void *test_fopen_utf8(const char *filename, const char *mode);
#undef fopen_utf8
#define fopen_utf8 test_fopen_utf8
#include "../../../vfs/vfs_implementation.c"
#undef fopen_utf8
#undef CreateFileW
#undef _fseeki64
#undef _ftelli64
#undef fstat
#undef fseeko
#undef ftello

#include <boolean.h>
#include <file/file_path.h>
#include <libretro.h>
#include <streams/file_stream.h>

static unsigned failures = 0;
static unsigned eexist_left;     /* opens still to fail with EEXIST */

void *test_fopen_utf8(const char *filename, const char *mode)
{
   if (next_stream)
   {
      FILE *fp   = next_stream;
      next_stream = NULL;
      return fp;
   }
   if (eexist_left)
   {
      eexist_left--;
      errno = EEXIST;
      return NULL;
   }
#if defined(_WIN32)
   return fopen_utf8(filename, mode);
#else
   return fopen(filename, mode);
#endif
}

#ifdef _WIN32
static HANDLE WINAPI test_create_file_w(LPCWSTR name, DWORD access,
      DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD create, DWORD flags,
      HANDLE template_file)
{
   if (size_probe_fault != SIZE_PROBE_NONE || next_stream)
   {
      /* A stale "not found" would fail the open instead of falling
       * back to the C runtime. */
      SetLastError(ERROR_ACCESS_DENIED);
      return INVALID_HANDLE_VALUE;
   }
   return CreateFileW(name, access, share, sa, create, flags, template_file);
}

static int test_size_seek(FILE *fp, int64_t offset, int whence)
#else
static int test_size_fstat(int fd, struct stat *st)
{
   if (size_probe_fault != SIZE_PROBE_NONE)
   {
      errno = EIO;
      return -1;
   }
   return fstat(fd, st);
}

static int test_size_seek(FILE *fp, off_t offset, int whence)
#endif
{
   size_probe_seeks++;
   if (     (whence == SEEK_END && size_probe_fault == SIZE_PROBE_END)
         || (whence == SEEK_SET && size_probe_fault == SIZE_PROBE_REWIND))
   {
      errno = EIO;
      return -1;
   }
#ifdef _WIN32
   return _fseeki64(fp, offset, whence);
#else
   return fseeko(fp, offset, whence);
#endif
}

#ifdef _WIN32
static int64_t test_size_tell(FILE *fp)
#else
static off_t test_size_tell(FILE *fp)
#endif
{
   if (size_probe_fault == SIZE_PROBE_TELL || size_probe_fault == SIZE_PROBE_REWIND)
   {
      errno = EIO;
      return -1;
   }
#ifdef _WIN32
   return _ftelli64(fp);
#else
   return ftello(fp);
#endif
}

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
         failures++; \
      } \
   } while (0)

#define TARGET   "atomic.bin"
#define ASIDE    TARGET ".prev"
#define ASIDE2   TARGET ".2.prev"
#define TEMP     TARGET ".tmp"

static void numbered_aside(char *s, size_t len, unsigned n)
{
   snprintf(s, len, TARGET ".%u.prev", n);
}

static bool exists(const char *path)
{
   FILE *f = fopen(path, "rb");
   if (!f)
      return false;
   fclose(f);
   return true;
}

static bool content_is(const char *path, const char *want)
{
   char   buf[64];
   size_t len;
   FILE  *f = fopen(path, "rb");
   if (!f)
      return false;
   len = fread(buf, 1, sizeof(buf), f);
   fclose(f);
   return len == strlen(want) && !memcmp(buf, want, len);
}

static void put(const char *path, const char *text)
{
   FILE *f = fopen(path, "wb");
   if (f)
   {
      fputs(text, f);
      fclose(f);
   }
}

static void clean(void)
{
   char     name[64];
   unsigned n;
   remove(TARGET);
   remove(ASIDE);
   remove(TEMP);
   for (n = 2; n <= 99; n++)
   {
      numbered_aside(name, sizeof(name), n);
      remove(name);
   }
}

/* A frontend VFS: the built-in one, except that rename refuses an
 * existing destination, the temporary when refuse_temp is set and the
 * put-back of the target's aside copy when refuse_put_back is. */
static struct retro_vfs_interface frontend_iface;
static bool refuse_temp;
static bool refuse_put_back;
static char aside_used[64];     /* where the target was last moved */

static int RETRO_CALLCONV frontend_rename(const char *old_path,
      const char *new_path)
{
   if (exists(new_path) || (refuse_temp && !strcmp(old_path, TEMP)))
      return -1;
   if (!strcmp(old_path, TARGET))
      snprintf(aside_used, sizeof(aside_used), "%s", new_path);
   else if (refuse_put_back && !strcmp(old_path, aside_used))
      return -1;
   return retro_vfs_file_rename_impl(old_path, new_path);
}

static void use_frontend_vfs(bool on)
{
   struct retro_vfs_interface_info info;

   memset(&frontend_iface, 0, sizeof(frontend_iface));
   frontend_iface.get_path = retro_vfs_file_get_path_impl;
   frontend_iface.open     = retro_vfs_file_open_impl;
   frontend_iface.close    = retro_vfs_file_close_impl;
   frontend_iface.size     = retro_vfs_file_size_impl;
   frontend_iface.tell     = retro_vfs_file_tell_impl;
   frontend_iface.seek     = retro_vfs_file_seek_impl;
   frontend_iface.read     = retro_vfs_file_read_impl;
   frontend_iface.write    = retro_vfs_file_write_impl;
   frontend_iface.flush    = retro_vfs_file_flush_impl;
   frontend_iface.remove   = retro_vfs_file_remove_impl;
   frontend_iface.rename   = frontend_rename;
   frontend_iface.truncate = retro_vfs_file_truncate_impl;

   info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   info.iface                      = on ? &frontend_iface : NULL;
   filestream_vfs_init(&info);
}

/* Under a frontend VFS whose rename refuses an existing destination. */
static void lane_rename_cb_keeps_dest(void)
{
   char     name[64];
   unsigned n;
   RFILE   *f;

   clean();
   put(TARGET, "old");
   use_frontend_vfs(true);

   refuse_temp = true;
   CHECK((f = filestream_open_atomic(TARGET)) != NULL, "open_atomic failed");
   if (f)
   {
      filestream_write(f, "new", 3);
      CHECK(filestream_commit_atomic(f, TARGET, true) == 1,
            "a refused rename did not return 1");
   }
   CHECK(content_is(TARGET, "old"), "a refused rename lost the destination");
   CHECK(!exists(ASIDE), "a refused rename left the aside copy");
   CHECK(exists(TEMP), "commit_atomic removed the temporary it hands back");
   remove(TEMP);

   CHECK(!filestream_write_file_atomic(TARGET, "new", 3),
         "a refused rename reported success");
   CHECK(content_is(TARGET, "old"), "write_file_atomic lost the destination");
   CHECK(!exists(ASIDE) && !exists(TEMP),
         "write_file_atomic left a file beside the destination");
   refuse_temp = false;

   CHECK(filestream_write_file_atomic(TARGET, "new", 3),
         "a replacement through the aside copy failed");
   CHECK(content_is(TARGET, "new"), "replacement content wrong");
   CHECK(!exists(ASIDE) && !exists(TEMP),
         "the replacement left a file beside the destination");

   put(ASIDE, "stale");
   CHECK(filestream_write_file_atomic(TARGET, "newer", 5),
         "a replacement with a stale aside copy there failed");
   CHECK(content_is(TARGET, "newer"), "replacement content wrong");
   CHECK(content_is(ASIDE, "stale"), "a stale aside copy was changed");
   CHECK(!exists(ASIDE2) && !exists(TEMP),
         "the replacement left its own aside copy or the temporary");

   refuse_temp = true;
   CHECK(!filestream_write_file_atomic(TARGET, "lost", 4),
         "a refused rename reported success");
   refuse_temp = false;
   CHECK(content_is(TARGET, "newer"),
         "a refused rename beside a stale aside lost the destination");
   CHECK(content_is(ASIDE, "stale"), "a stale aside copy was changed");
   CHECK(!exists(ASIDE2) && !exists(TEMP),
         "a refused rename left its own aside copy or the temporary");

   for (n = 2; n <= 99; n++)
   {
      numbered_aside(name, sizeof(name), n);
      put(name, "taken");
   }
   CHECK(!filestream_write_file_atomic(TARGET, "lost", 4),
         "a replacement with every aside name taken succeeded");
   CHECK(content_is(TARGET, "newer"),
         "every aside name taken cost the destination");
   CHECK(content_is(ASIDE, "stale") && content_is(ASIDE2, "taken"),
         "an aside copy was changed");
   CHECK(!exists(TEMP), "the temporary was left behind");

   use_frontend_vfs(false);
   clean();
   printf("[rename_cb_keeps_dest] done\n");
}

static void lane_rename_cb_put_back_fails(void)
{
   RFILE *f;

   clean();
   put(TARGET, "old");
   use_frontend_vfs(true);
   refuse_temp = refuse_put_back = true;

   CHECK(!filestream_write_file_atomic(TARGET, "new", 3),
         "a failed put-back reported success");
   CHECK(!exists(TARGET), "a failed put-back left a file at the target");
   CHECK(content_is(ASIDE, "old"),
         "a failed put-back did not leave the old file under its aside name");
   CHECK(content_is(TEMP, "new"),
         "a failed put-back deleted the new contents");

   clean();
   put(TARGET, "old");
   CHECK((f = filestream_open_atomic(TARGET)) != NULL, "open_atomic failed");
   if (f)
   {
      filestream_write(f, "new", 3);
      CHECK(filestream_commit_atomic(f, TARGET, true) == 1,
            "a failed put-back did not return 1");
   }
   CHECK(!exists(TARGET) && content_is(ASIDE, "old"),
         "commit_atomic: the old file is not under its aside name");
   CHECK(content_is(TEMP, "new"),
         "commit_atomic removed the temporary it hands back");

   refuse_temp = refuse_put_back = false;
   use_frontend_vfs(false);
   clean();
   printf("[rename_cb_put_back_fails] done\n");
}

static void lane_rename_cb_aside_name(void)
{
   char     name[64];
   unsigned n;

   clean();
   put(TARGET, "old");
   put(ASIDE, "stale");
   use_frontend_vfs(true);

   aside_used[0] = '\0';
   CHECK(filestream_write_file_atomic(TARGET, "new", 3),
         "a replacement with <target>.prev taken failed");
   CHECK(!strcmp(aside_used, ASIDE2),
         "the target was not moved to <target>.2.prev");

   for (n = 2; n <= 9; n++)
   {
      numbered_aside(name, sizeof(name), n);
      put(name, "taken");
   }
   aside_used[0] = '\0';
   CHECK(filestream_write_file_atomic(TARGET, "newer", 5),
         "a replacement with <target>.9.prev taken failed");
   numbered_aside(name, sizeof(name), 10);
   CHECK(!strcmp(aside_used, name),
         "the target was not moved to <target>.10.prev");

   CHECK(!fill_pathname_aside(name, TARGET, 0, sizeof(name))
         && !fill_pathname_aside(name, TARGET, 100, sizeof(name)),
         "an aside name outside 1 to 99 was built");
   CHECK(!fill_pathname_aside(name, TARGET, 1, sizeof(ASIDE) - 1),
         "an aside name was built into a buffer too small for it");

   use_frontend_vfs(false);
   clean();
   printf("[rename_cb_aside_name] done\n");
}

/* A target held open without FILE_SHARE_DELETE. */
static void lane_windows_locked_rename(void)
{
#if defined(_WIN32) && !defined(_XBOX)
   HANDLE h;

   clean();
   put(TARGET, "old");
   h = CreateFileA(TARGET, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
         NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
   CHECK(h != INVALID_HANDLE_VALUE, "could not hold the target open");
   CHECK(!filestream_write_file_atomic(TARGET, "new", 3),
         "a rename over a locked target reported success");
   CHECK(!exists(TEMP), "the temporary was left behind");
   if (h != INVALID_HANDLE_VALUE)
      CloseHandle(h);
   CHECK(content_is(TARGET, "old"), "the locked target was changed");
   clean();
   printf("[windows_locked_rename] done\n");
#else
   printf("[windows_locked_rename] skipped: Windows only\n");
#endif
}

static bool open_write(unsigned mode, const char *text)
{
   RFILE *f = filestream_open(TARGET, mode, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!f)
      return false;
   filestream_write(f, text, strlen(text));
   return filestream_close(f) == 0;
}

/* An open for writing that fails with EEXIST, as iOS has been seen to
 * do, moves the file aside for the reopen and puts it back when that
 * fails too. */
static void lane_ios_eexist_moves_aside(void)
{
#ifdef VFS_NATIVE
   /* A native stream opens with CreateFileW, never the fopen that fails. */
   printf("[ios_eexist_moves_aside] skipped: native streams\n");
   return;
#endif
   clean();
   put(TARGET, "old");

   eexist_left = 1;
   CHECK(open_write(RETRO_VFS_FILE_ACCESS_WRITE, "new"),
         "the reopen after EEXIST failed");
   CHECK(content_is(TARGET, "new"), "the reopened file has the wrong content");
   CHECK(!exists(ASIDE), "the aside copy was left after a reopen");

   eexist_left = 2;
   CHECK(!open_write(RETRO_VFS_FILE_ACCESS_WRITE, "newer"),
         "a failed reopen returned a file");
   CHECK(content_is(TARGET, "new"), "a failed reopen lost the file");
   CHECK(!exists(ASIDE), "a failed reopen left the aside copy");

   /* a retry would take the second EEXIST */
   eexist_left = 2;
   CHECK(!filestream_open(TARGET, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE), "a read open after EEXIST worked");
   CHECK(eexist_left == 1, "a read open was retried");
   eexist_left = 2;
   CHECK(!open_write(RETRO_VFS_FILE_ACCESS_WRITE
         | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, "x"),
         "an update open after EEXIST worked");
   CHECK(eexist_left == 1, "an update open was retried");
   CHECK(content_is(TARGET, "new"), "a read or update open moved the file");
   CHECK(!exists(ASIDE), "a read or update open left an aside copy");

   eexist_left = 1;
   CHECK(open_write(RETRO_VFS_FILE_ACCESS_READ_WRITE, "rw"),
         "the read-write reopen after EEXIST failed");
   CHECK(content_is(TARGET, "rw"),
         "the read-write reopened file has the wrong content");
   CHECK(!exists(ASIDE), "the aside copy was left after a read-write reopen");

   eexist_left = 1;
   put(ASIDE, "stale");
   CHECK(open_write(RETRO_VFS_FILE_ACCESS_WRITE, "newer"),
         "a reopen with a stale aside copy there failed");
   CHECK(content_is(TARGET, "newer"), "the reopened file has the wrong content");
   CHECK(content_is(ASIDE, "stale"), "a stale aside copy was changed");
   CHECK(!exists(ASIDE2), "the reopen left its own aside copy");

   eexist_left = 2;
   CHECK(!open_write(RETRO_VFS_FILE_ACCESS_WRITE, "lost"),
         "a failed reopen returned a file");
   CHECK(content_is(TARGET, "newer"),
         "a failed reopen beside a stale aside lost the file");
   CHECK(content_is(ASIDE, "stale"), "a stale aside copy was changed");
   CHECK(!exists(ASIDE2), "a failed reopen left its own aside copy");

   eexist_left = 0;
   clean();
   printf("[ios_eexist_moves_aside] done\n");
}

static void lane_open_size(void)
{
   RFILE *f;
   char buf[3];
   unsigned i;
   int fds[2];

   put(TARGET, "old");
   size_probe_seeks = 0;
   f = filestream_open(TARGET, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(f && filestream_get_size(f) == 3, "regular open knows the size");
#if defined(VFS_OPEN_FSTAT) || defined(VFS_NATIVE)
   CHECK(size_probe_seeks == 0, "known size needs no seeks on open");
#endif
   if (f)
      filestream_close(f);

   for (i = SIZE_PROBE_END; i <= SIZE_PROBE_REWIND; i++)
   {
      size_probe_fault = (enum size_probe_fault)i;
      f = filestream_open(TARGET, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      size_probe_fault = SIZE_PROBE_NONE;
      if (i == SIZE_PROBE_REWIND)
         CHECK(!f, "open must fail if an end seek cannot be rewound");
      else
         CHECK(f && filestream_get_size(f) == -1
               && filestream_read(f, buf, sizeof(buf)) == sizeof(buf)
               && !memcmp(buf, "old", sizeof(buf)),
               i == SIZE_PROBE_END ? "failed end seek leaves a readable unknown size"
                  : "failed tell after a successful rewind leaves a readable unknown size");
      if (f)
         filestream_close(f);
   }
   clean();

#ifdef _WIN32
   if (_pipe(fds, 512, _O_BINARY) == 0)
#else
   if (pipe(fds) == 0)
#endif
   {
      CHECK(write(fds[1], "old", 3) == 3, "wrote the pipe fixture");
      close(fds[1]);
      next_stream = fdopen(fds[0], "rb");
      if (!next_stream)
         close(fds[0]);
      CHECK(next_stream != NULL, "opened the pipe fixture");
      size_probe_seeks = 0;
      f = next_stream ? filestream_open(TARGET, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE) : NULL;
      CHECK(f && filestream_get_size(f) == -1
            && filestream_read(f, buf, sizeof(buf)) == sizeof(buf)
            && !memcmp(buf, "old", sizeof(buf)),
            "nonseekable open keeps its bytes and has no size");
#if defined(_WIN32) && !defined(_XBOX)
      CHECK(size_probe_seeks == 0,
            "non-disk Windows open does not seek-probe the pipe");
#endif
      if (f)
         filestream_close(f);
      if (next_stream)
         fclose(next_stream);
      next_stream = NULL;
   }
   else
      CHECK(false, "created the pipe fixture");
}

int main(void)
{
   lane_open_size();
   lane_rename_cb_keeps_dest();
   lane_rename_cb_put_back_fails();
   lane_rename_cb_aside_name();
   lane_windows_locked_rename();
   lane_ios_eexist_moves_aside();

   if (failures)
   {
      fprintf(stderr, "%u check(s) failed\n", failures);
      return 1;
   }
   printf("[pass] filestream_atomic_test\n");
   return 0;
}
