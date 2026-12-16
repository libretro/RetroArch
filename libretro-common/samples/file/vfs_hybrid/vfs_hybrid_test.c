/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vfs_hybrid_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Regression test for the hybrid VFS dispatch.
 *
 * vfs_hybrid sits between filestream and two backends - the local
 * implementation and the frontend's interface - and picks per file.
 * Everything that can go wrong here is a mismatch between what it
 * believes about a backend and what that backend actually offers, so
 * the test supplies fake frontends and checks which side gets called.
 *
 * Three properties, each of which has been wrong:
 *
 * 1. Version discipline. The hybrid negotiates v1 through v3, so a
 *    frontend can hand back an interface where only the v1 members
 *    are filled. Calling a v2 or v3 member on that struct reads past
 *    what the frontend initialised. truncate is v2 and was called
 *    unconditionally; the v1 frontend below leaves its v2 and v3
 *    slots poisoned so any such call is caught rather than silently
 *    jumping through whatever happened to be there.
 *
 * 2. Cleanup symmetry. Both open paths allocate a small wrapper after
 *    the backend handle already exists, so both have to release that
 *    handle if the wrapper allocation fails. hyb_open did; hyb_opendir
 *    did not. The wrapper's calloc is failed deliberately here - the
 *    Makefile wraps calloc for this test - because that path is
 *    unreachable otherwise and would go on being untested.
 *
 * 3. Local-first dispatch, which is the entire point of the layer. A
 *    plain path must open through the local implementation, keep a
 *    real mapping, and never reach the frontend at all; a plain-path
 *    miss on a non-sandboxed build must not consult the frontend
 *    either, or the loose-file probe cost that the design promises to
 *    preserve is gone.
 *
 * 4. Positional I/O (v6). A local handle reads and writes at an offset
 *    without moving its position; a frontend handle reaches the
 *    frontend's read_at and write_at only when it advertised v6, and
 *    reports -1 otherwise so the caller seeks and reads.
 *
 * Build:  make            (SANITIZER=address,undefined for a checked run)
 * Run:    ./vfs_hybrid_test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_dirent.h>
#include <streams/file_stream.h>
#include <vfs/vfs_hybrid.h>

static int test_fails;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL: %s\n", msg); \
         test_fails++; \
      } \
      else \
         printf("ok:   %s\n", msg); \
   } while (0)

/* ---- bookkeeping for the fake frontends ---- */

static int fe_file_opens;
static int fe_files_live;
static int fe_dirs_live;
static int fe_above_version;   /* set when a member above the
                                  advertised version is reached */
static unsigned fe_advertise;

static void fe_reset(unsigned version)
{
   fe_file_opens    = 0;
   fe_files_live    = 0;
   fe_dirs_live     = 0;
   fe_above_version = 0;
   fe_advertise     = version;
}

/* ---- v1 members ---- */

static const char *fe_get_path(struct retro_vfs_file_handle *s)
{
   (void)s;
   return "frontend";
}

static struct retro_vfs_file_handle *fe_open(const char *path,
      unsigned mode, unsigned hints)
{
   (void)path; (void)mode; (void)hints;
   fe_file_opens++;
   fe_files_live++;
   return (struct retro_vfs_file_handle*)malloc(4);
}

static int fe_close(struct retro_vfs_file_handle *s)
{
   fe_files_live--;
   free(s);
   return 0;
}

static int64_t fe_size(struct retro_vfs_file_handle *s)  { (void)s; return 0; }
static int64_t fe_tell(struct retro_vfs_file_handle *s)  { (void)s; return 0; }
static int64_t fe_seek(struct retro_vfs_file_handle *s, int64_t o, int w)
{ (void)s; (void)o; (void)w; return 0; }
static int64_t fe_read(struct retro_vfs_file_handle *s, void *d, uint64_t l)
{ (void)s; memset(d, 'F', (size_t)l); return (int64_t)l; }
static int64_t fe_write(struct retro_vfs_file_handle *s, const void *d, uint64_t l)
{ (void)s; (void)d; return (int64_t)l; }
static int fe_flush(struct retro_vfs_file_handle *s)     { (void)s; return 0; }
static int fe_remove(const char *p)                      { (void)p; return 0; }
static int fe_rename(const char *a, const char *b)       { (void)a; (void)b; return 0; }

/* ---- v2, poisoned on the v1 interface ---- */

static int64_t fe_truncate_poison(struct retro_vfs_file_handle *s, int64_t l)
{
   (void)s; (void)l;
   fe_above_version = 1;
   return -1;
}

static int64_t fe_truncate(struct retro_vfs_file_handle *s, int64_t l)
{ (void)s; (void)l; return 0; }

/* ---- v3 ---- */

static int fe_stat(const char *p, int32_t *sz)   { (void)p; (void)sz; return 0; }
static int fe_mkdir(const char *d)               { (void)d; return 0; }

static struct retro_vfs_dir_handle *fe_opendir(const char *d, bool hidden)
{
   (void)d; (void)hidden;
   fe_dirs_live++;
   return (struct retro_vfs_dir_handle*)malloc(4);
}

static bool fe_readdir(struct retro_vfs_dir_handle *d)  { (void)d; return false; }
static const char *fe_dirent_name(struct retro_vfs_dir_handle *d)
{ (void)d; return "entry"; }
static bool fe_dirent_is_dir(struct retro_vfs_dir_handle *d) { (void)d; return false; }

static int fe_closedir(struct retro_vfs_dir_handle *d)
{
   fe_dirs_live--;
   free(d);
   return 0;
}

/* ---- v6 ---- */

static int fe_read_ats;

static int64_t fe_read_at(struct retro_vfs_file_handle *s, void *d,
      uint64_t l, int64_t o)
{
   (void)s; (void)o;
   fe_read_ats++;
   memset(d, 'P', (size_t)l);
   return (int64_t)l;
}

static int64_t fe_write_at(struct retro_vfs_file_handle *s, const void *d,
      uint64_t l, int64_t o)
{
   (void)s; (void)d; (void)o;
   return (int64_t)l;
}

static int64_t fe_read_at_poison(struct retro_vfs_file_handle *s, void *d,
      uint64_t l, int64_t o)
{
   (void)s; (void)d; (void)l; (void)o;
   fe_above_version = 1;
   return 0;
}

static int64_t fe_write_at_poison(struct retro_vfs_file_handle *s,
      const void *d, uint64_t l, int64_t o)
{
   (void)s; (void)d; (void)l; (void)o;
   fe_above_version = 1;
   return 0;
}

/* A frontend that filled only its v1 members.  Everything above is
 * poisoned rather than left NULL, so a version-gating slip is a
 * reported failure and not a NULL check that happens to save us. */
static struct retro_vfs_interface iface_v1 =
{
   fe_get_path, fe_open, fe_close, fe_size, fe_tell, fe_seek,
   fe_read, fe_write, fe_flush, fe_remove, fe_rename,
   fe_truncate_poison,
   NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

static struct retro_vfs_interface iface_v3 =
{
   fe_get_path, fe_open, fe_close, fe_size, fe_tell, fe_seek,
   fe_read, fe_write, fe_flush, fe_remove, fe_rename,
   fe_truncate,
   fe_stat, fe_mkdir, fe_opendir, fe_readdir,
   fe_dirent_name, fe_dirent_is_dir, fe_closedir
};

/* v5 with its v6 slots poisoned, and v6 */
static struct retro_vfs_interface iface_v5 =
{
   fe_get_path, fe_open, fe_close, fe_size, fe_tell, fe_seek,
   fe_read, fe_write, fe_flush, fe_remove, fe_rename,
   fe_truncate,
   fe_stat, fe_mkdir, fe_opendir, fe_readdir,
   fe_dirent_name, fe_dirent_is_dir, fe_closedir,
   NULL,
   NULL, NULL, NULL, NULL, NULL, NULL, NULL,
   fe_read_at_poison, fe_write_at_poison
};

static struct retro_vfs_interface iface_v6 =
{
   fe_get_path, fe_open, fe_close, fe_size, fe_tell, fe_seek,
   fe_read, fe_write, fe_flush, fe_remove, fe_rename,
   fe_truncate,
   fe_stat, fe_mkdir, fe_opendir, fe_readdir,
   fe_dirent_name, fe_dirent_is_dir, fe_closedir,
   NULL,
   NULL, NULL, NULL, NULL, NULL, NULL, NULL,
   fe_read_at, fe_write_at
};

/* ---- v7 members: each answers with a mark of its own ---- */

static int fe_v7_calls;
static const uint8_t fe_bytes[4] = { 'P', 'Q', 'R', 'S' };

static int64_t fe_view(struct retro_vfs_file_handle *s, uint64_t l,
      const uint8_t **p)
{ (void)s; fe_v7_calls++; *p = fe_bytes; return l < 4 ? (int64_t)l : 4; }
static const uint8_t *fe_map(struct retro_vfs_file_handle *s, int64_t *l)
{ (void)s; fe_v7_calls++; if (l) *l = 4; return fe_bytes; }
static bool fe_identity(struct retro_vfs_file_handle *s,
      struct retro_vfs_file_identity *id)
{ (void)s; fe_v7_calls++; memset(id, 0, sizeof(*id)); id->size = 77; return true; }
static int fe_stat_identity(const char *p, struct retro_vfs_file_identity *id)
{ (void)p; fe_v7_calls++; memset(id, 0, sizeof(*id)); id->size = 78; return 1; }
static bool fe_volume(struct retro_vfs_file_handle *s, unsigned w,
      struct retro_vfs_volume *v)
{ (void)s; (void)w; fe_v7_calls++; memset(v, 0, sizeof(*v));
  v->kind = RETRO_VFS_VOLUME_REMOTE; return true; }
static int fe_stat_volume(const char *p, unsigned w, struct retro_vfs_volume *v)
{ (void)p; (void)w; fe_v7_calls++; memset(v, 0, sizeof(*v));
  v->flags = RETRO_VFS_VOLUME_READ_ONLY; return 1; }
static size_t fe_verity_measure(struct retro_vfs_file_handle *s, uint8_t *d,
      size_t cap)
{ (void)s; fe_v7_calls++; if (cap < 4) return 0; memcpy(d, fe_bytes, 4); return 4; }
static int fe_verity_enable(struct retro_vfs_file_handle *s)
{ (void)s; fe_v7_calls++; return 1; }

/* The same members marking a call above the advertised version */
static int64_t fe_view_poison(struct retro_vfs_file_handle *s, uint64_t l,
      const uint8_t **p)
{ fe_above_version = 1; return fe_view(s, l, p); }
static const uint8_t *fe_map_poison(struct retro_vfs_file_handle *s, int64_t *l)
{ fe_above_version = 1; return fe_map(s, l); }
static bool fe_identity_poison(struct retro_vfs_file_handle *s,
      struct retro_vfs_file_identity *id)
{ fe_above_version = 1; return fe_identity(s, id); }
static int fe_stat_identity_poison(const char *p,
      struct retro_vfs_file_identity *id)
{ fe_above_version = 1; return fe_stat_identity(p, id); }
static bool fe_volume_poison(struct retro_vfs_file_handle *s, unsigned w,
      struct retro_vfs_volume *v)
{ fe_above_version = 1; return fe_volume(s, w, v); }
static int fe_stat_volume_poison(const char *p, unsigned w,
      struct retro_vfs_volume *v)
{ fe_above_version = 1; return fe_stat_volume(p, w, v); }
static size_t fe_verity_measure_poison(struct retro_vfs_file_handle *s,
      uint8_t *d, size_t cap)
{ fe_above_version = 1; return fe_verity_measure(s, d, cap); }
static int fe_verity_enable_poison(struct retro_vfs_file_handle *s)
{ fe_above_version = 1; return fe_verity_enable(s); }

static struct retro_vfs_interface iface_v7 =
{
   fe_get_path, fe_open, fe_close, fe_size, fe_tell, fe_seek,
   fe_read, fe_write, fe_flush, fe_remove, fe_rename,
   fe_truncate,
   fe_stat, fe_mkdir, fe_opendir, fe_readdir,
   fe_dirent_name, fe_dirent_is_dir, fe_closedir,
   NULL,
   NULL, NULL, NULL, NULL, NULL, NULL, NULL,
   fe_read_at, fe_write_at,
   fe_view, fe_map, fe_identity, fe_stat_identity,
   fe_volume, fe_stat_volume, fe_verity_measure, fe_verity_enable
};

/* v6 advertised, v7 members present: none may be called */
static struct retro_vfs_interface iface_v6_v7poison =
{
   fe_get_path, fe_open, fe_close, fe_size, fe_tell, fe_seek,
   fe_read, fe_write, fe_flush, fe_remove, fe_rename,
   fe_truncate,
   fe_stat, fe_mkdir, fe_opendir, fe_readdir,
   fe_dirent_name, fe_dirent_is_dir, fe_closedir,
   NULL,
   NULL, NULL, NULL, NULL, NULL, NULL, NULL,
   fe_read_at, fe_write_at,
   fe_view_poison, fe_map_poison, fe_identity_poison,
   fe_stat_identity_poison, fe_volume_poison, fe_stat_volume_poison,
   fe_verity_measure_poison, fe_verity_enable_poison
};

static struct retro_vfs_interface *iface_in_use;

static bool env_cb(unsigned cmd, void *data)
{
   struct retro_vfs_interface_info *info =
      (struct retro_vfs_interface_info*)data;

   if (cmd != RETRO_ENVIRONMENT_GET_VFS_INTERFACE)
      return false;
   if (info->required_interface_version > fe_advertise)
      return false;
   /* The frontend writes back the version it actually supports, the
    * way RetroArch's own handler does. */
   info->required_interface_version = fe_advertise;
   info->iface                      = iface_in_use;
   return true;
}

/* ---- wrapper-allocation failure injection (see the Makefile) ---- */

static int fail_next_calloc;

void *__real_calloc(size_t n, size_t size);

void *__wrap_calloc(size_t n, size_t size)
{
   if (fail_next_calloc)
   {
      fail_next_calloc = 0;
      return NULL;
   }
   return __real_calloc(n, size);
}

static int prefetch_local;

void __real_retro_vfs_file_prefetch_impl(
      libretro_vfs_implementation_file *stream, uint64_t offset,
      uint64_t len);

void __wrap_retro_vfs_file_prefetch_impl(
      libretro_vfs_implementation_file *stream, uint64_t offset,
      uint64_t len)
{
   prefetch_local++;
   __real_retro_vfs_file_prefetch_impl(stream, offset, len);
}

static unsigned optical_attempts;
libretro_vfs_implementation_file *__real_retro_vfs_file_open_impl(
      const char *path, unsigned mode, unsigned hints);
libretro_vfs_implementation_file *__wrap_retro_vfs_file_open_impl(
      const char *path, unsigned mode, unsigned hints)
{
   if (!strncmp(path, "cdrom://test/", 13))
   {
      optical_attempts++;
      if (!strcmp(path, "cdrom://test/drive.iso"))
         return __real_retro_vfs_file_open_impl("hybrid_optical.bin", mode, hints);
      return NULL;
   }
   return __real_retro_vfs_file_open_impl(path, mode, hints);
}

int main(void)
{
   /* ---- 1: a v1 frontend must not have its v2 members called ---- */
   {
      RFILE *f;

      fe_reset(1);
      iface_in_use = &iface_v1;
      vfs_hybrid_init(env_cb, NULL);

      /* URI-shaped, so this is forced down the frontend branch on
       * every platform rather than only the sandboxed ones. */
      f = filestream_open("content://media/item",
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(f != NULL, "v1: uri path opens through the frontend");
      if (f)
      {
         int64_t rc = filestream_truncate(f, 3);
         CHECK(!fe_above_version,
               "v1: truncate does not reach the frontend's v2 member");
         CHECK(rc == -1, "v1: truncate reports failure rather than pretending");
         filestream_close(f);
      }
      CHECK(fe_files_live == 0, "v1: frontend file handle released on close");
   }

   /* ---- 2: the backend handle survives a wrapper allocation failure ---- */
   {
      struct RDIR *d;

      fe_reset(3);
      iface_in_use = &iface_v3;
      vfs_hybrid_init(env_cb, NULL);

      fail_next_calloc = 1;
      d = retro_opendir("content://tree/docs");
      CHECK(d == NULL, "opendir: reports failure when its wrapper cannot be allocated");
      CHECK(fe_dirs_live == 0,
            "opendir: frontend dir handle released rather than leaked");
      if (d)
         retro_closedir(d);
      fail_next_calloc = 0;

      /* and the same for a file, which already behaved */
      {
         RFILE *f;
         fail_next_calloc = 1;
         f = filestream_open("content://media/item",
               RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
         CHECK(f == NULL, "open: reports failure when its wrapper cannot be allocated");
         CHECK(fe_files_live == 0,
               "open: frontend file handle released rather than leaked");
         if (f)
            filestream_close(f);
         fail_next_calloc = 0;
      }
   }

   /* ---- 3: local-first dispatch ---- */
   {
      RFILE *f;
      const char *body = "HELLOHELLO";
      size_t      len  = 10;

      {
         FILE *w = fopen("hybrid_plain.bin", "wb");
         fwrite(body, 1, len, w);
         fclose(w);
      }

      fe_reset(3);
      iface_in_use = &iface_v3;
      vfs_hybrid_init(env_cb, NULL);

      f = filestream_open("hybrid_plain.bin", RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
      CHECK(f != NULL, "local: plain path opens");
      CHECK(fe_file_opens == 0, "local: plain path never reaches the frontend");
      if (f)
      {
         char buf[16];
         int64_t got;
         const uint8_t *map;
         int64_t map_len = -1;

         memset(buf, 0, sizeof(buf));
         got = filestream_read(f, buf, (int64_t)len);
         CHECK(got == (int64_t)len && memcmp(buf, body, len) == 0,
               "local: read returns the file's own bytes");

         /* The zero-copy sideband has to keep working through the
          * hybrid, or the reason for local-first dispatch is lost. */
         map = filestream_get_mapped_ptr(f, &map_len);
         if (map)
         {
            CHECK(map_len == (int64_t)len && memcmp(map, body, len) == 0,
                  "local: mapped view survives the hybrid layer");
         }
         else
            printf("skip: no mapping available on this build\n");

         prefetch_local = 0;
         filestream_prefetch(f, 0, len);
         CHECK(prefetch_local == 1,
               "local: the read-ahead hint reaches the local handle");
         CHECK(fe_file_opens == 0, "local: and not the frontend");

         filestream_close(f);
      }

      /* A miss on a plain path must not consult the frontend on a
       * non-sandboxed build; that cost is what the design promises to
       * leave alone. */
      f = filestream_open("hybrid_absent.bin", RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(f == NULL, "local: missing plain path fails");
#if !defined(ANDROID) && !defined(__ANDROID__)
      CHECK(fe_file_opens == 0,
            "local: plain-path miss does not consult the frontend");
#else
      printf("skip: sandboxed build, a plain-path miss falls through by design\n");
#endif
      if (f)
         filestream_close(f);

      remove("hybrid_plain.bin");
   }

   /* ---- 4: positional I/O ---- */
   {
      RFILE *f;
      char buf[8];
      int64_t got;

      {
         FILE *w = fopen("hybrid_at.bin", "wb");
         fwrite("0123456789", 1, 10, w);
         fclose(w);
      }

      fe_reset(6);
      iface_in_use = &iface_v6;
      vfs_hybrid_init(env_cb, NULL);

      f = filestream_open("hybrid_at.bin",
            RETRO_VFS_FILE_ACCESS_READ | RETRO_VFS_FILE_ACCESS_WRITE
            | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(f != NULL, "v6 local: plain path opens");
      if (f)
      {
         memset(buf, 0, sizeof(buf));
         got = filestream_read_at(f, buf, 3, 6);
#if defined(_WIN32) || defined(__unix__) || defined(__APPLE__)
         CHECK(got == 3 && memcmp(buf, "678", 3) == 0,
               "v6 local: read_at reads at the offset");
         CHECK(filestream_write_at(f, "AB", 2, 2) == 2,
               "v6 local: write_at writes at the offset");
         memset(buf, 0, sizeof(buf));
         got = filestream_read_at(f, buf, 4, 0);
         CHECK(got == 4 && memcmp(buf, "01AB", 4) == 0,
               "v6 local: the write is on disk");
         CHECK(filestream_tell(f) == 0,
               "v6 local: the position is where it was");
#else
         printf("skip: no positional I/O on this platform (%d)\n", (int)got);
#endif
         CHECK(fe_read_ats == 0, "v6 local: the frontend is not called");
         filestream_close(f);
      }

      f = filestream_open("content://media/item",
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(f != NULL, "v6: uri path opens through the frontend");
      if (f)
      {
         memset(buf, 0, sizeof(buf));
         got = filestream_read_at(f, buf, 2, 4);
         CHECK(got == 2 && buf[0] == 'P' && fe_read_ats == 1,
               "v6: read_at reaches the frontend's read_at");
         CHECK(filestream_write_at(f, "x", 1, 0) == 1,
               "v6: write_at reaches the frontend's write_at");
         filestream_close(f);
      }

      fe_reset(5);
      iface_in_use = &iface_v5;
      vfs_hybrid_init(env_cb, NULL);

      f = filestream_open("content://media/item",
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(f != NULL, "v5: uri path opens through the frontend");
      if (f)
      {
         got = filestream_read_at(f, buf, 2, 4);
         CHECK(got == -1 && !fe_above_version,
               "v5: read_at reports -1 without calling a v6 member");
         got = filestream_write_at(f, "x", 1, 0);
         CHECK(got == -1 && !fe_above_version,
               "v5: write_at reports -1 without calling a v6 member");
         filestream_close(f);
      }
      CHECK(fe_files_live == 0, "v6: frontend file handles released");

      remove("hybrid_at.bin");
   }

   /* v7: lent reads, mappings, identity, volume, fs-verity */
   {
      RFILE *f;
      const uint8_t *p;
      int64_t len;
      uint8_t d[RETRO_VFS_VERITY_MAX];
      struct retro_vfs_file_identity id;
      struct retro_vfs_volume vol;
      {
         FILE *w = fopen("hybrid_v7.bin", "wb");
         fwrite("0123456789", 1, 10, w);
         fclose(w);
      }
      fe_reset(7);
      fe_v7_calls  = 0;
      iface_in_use = &iface_v7;
      vfs_hybrid_init(env_cb, NULL);

      /* A plain path: the local implementation answers, never the
       * frontend */
      f = filestream_open("hybrid_v7.bin", RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
      CHECK(f != NULL, "v7 local: plain path opens");
      if (f)
      {
         CHECK(filestream_identity(f, &id) && id.size == 10
               && id.type == RETRO_VFS_IDENTITY_REGULAR,
               "v7 local: identity from the open file");
         CHECK(filestream_volume(f, RETRO_VFS_VOLUME_WANT_KIND, &vol),
               "v7 local: volume answers");
         CHECK(!filestream_verity_measure(f, d, sizeof(d)),
               "v7 local: an unsealed file has no digest");
         p = filestream_map(f, &len);
#if defined(HAVE_MMAP) || defined(_WIN32)
         CHECK(p && len == 10 && !memcmp(p, "0123456789", 10),
               "v7 local: the mapping is the file");
#else
         CHECK(!p && !len, "v7 local: no mapping without mmap");
#endif
         filestream_close(f);
      }
      memset(&id, 0xaa, sizeof(id));
      CHECK(filestream_stat_identity("hybrid_v7.bin", &id) == 1
            && id.size == 10, "v7 local: identity by path");
      CHECK(filestream_stat_identity("hybrid_v7_none.bin", &id) == 0
            && !id.size, "v7 local: nothing there by path");
      CHECK(filestream_stat_volume("hybrid_v7.bin",
               RETRO_VFS_VOLUME_WANT_KIND, &vol) == 1,
            "v7 local: volume by path");
      f = filestream_open("hybrid_v7.bin", RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
      if (f)
      {
         len = filestream_view(f, 4, &p);
#if defined(HAVE_MMAP) || defined(_WIN32)
         CHECK(len == 4 && !memcmp(p, "0123", 4)
               && filestream_tell(f) == 4,
               "v7 local: view lends the mapped bytes and moves on");
#else
         CHECK(len == -1, "v7 local: nothing to lend without mmap");
#endif
         filestream_close(f);
      }
      CHECK(fe_v7_calls == 0, "v7 local: the frontend is not called");

      /* A frontend path: the frontend's own answers */
      f = filestream_open("content://media/item",
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(f != NULL, "v7: uri path opens through the frontend");
      if (f)
      {
         CHECK(filestream_identity(f, &id) && id.size == 77,
               "v7: identity reaches the frontend's");
         CHECK(filestream_volume(f, RETRO_VFS_VOLUME_WANT_KIND, &vol)
               && vol.kind == RETRO_VFS_VOLUME_REMOTE,
               "v7: volume reaches the frontend's");
         CHECK(filestream_verity_measure(f, d, sizeof(d)) == 4
               && !memcmp(d, fe_bytes, 4),
               "v7: verity_measure reaches the frontend's");
         CHECK(filestream_verity_enable(f) == 1,
               "v7: verity_enable reaches the frontend's");
         p = filestream_map(f, &len);
         CHECK(p == fe_bytes && len == 4, "v7: map reaches the frontend's");
         len = filestream_view(f, 2, &p);
         CHECK(len == 2 && p == fe_bytes, "v7: view reaches the frontend's");
         filestream_close(f);
      }
      CHECK(filestream_stat_identity("content://media/item", &id) == 1
            && id.size == 78, "v7: identity by path reaches the frontend's");
      /* filestream_get_mapped_ptr: the frontend's mapping of a file
       * opened to be mapped, none of any other */
      f = filestream_open("content://media/item",
            RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
      if (f)
      {
         p = filestream_get_mapped_ptr(f, &len);
         CHECK(p == fe_bytes && len == 4,
               "v7: a frontend file opened to be mapped lends its mapping");
         filestream_close(f);
      }
      f = filestream_open("content://media/item",
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      if (f)
      {
         int calls = fe_v7_calls;
         CHECK(!filestream_get_mapped_ptr(f, &len) && !len
               && fe_v7_calls == calls,
               "v7: one opened plainly is never mapped");
         filestream_close(f);
      }
      CHECK(filestream_stat_volume("content://media/item",
               RETRO_VFS_VOLUME_WANT_FLAGS, &vol) == 1
            && (vol.flags & RETRO_VFS_VOLUME_READ_ONLY),
            "v7: volume by path reaches the frontend's");

      /* A v6 frontend: can't be told, and no member above v6 called */
      fe_reset(6);
      iface_in_use = &iface_v6_v7poison;
      vfs_hybrid_init(env_cb, NULL);
      f = filestream_open("content://media/item",
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(f != NULL, "v6: uri path opens through the frontend");
      if (f)
      {
         CHECK(!filestream_identity(f, &id) && !id.size,
               "v6: no identity");
         CHECK(!filestream_volume(f, RETRO_VFS_VOLUME_WANT_KIND, &vol),
               "v6: no volume");
         CHECK(!filestream_verity_measure(f, d, sizeof(d))
               && filestream_verity_enable(f) == 0, "v6: no fs-verity");
         CHECK(!filestream_map(f, &len) && !len, "v6: no mapping");
         CHECK(!filestream_get_mapped_ptr(f, &len) && !len,
               "v6: no mapped pointer either");
         CHECK(filestream_view(f, 2, &p) == -1, "v6: nothing lent");
         filestream_close(f);
      }
      CHECK(filestream_stat_identity("content://media/item", &id) == -1
            && filestream_stat_volume("content://media/item",
               RETRO_VFS_VOLUME_WANT_FLAGS, &vol) == -1,
            "v6: nothing by path");
      CHECK(!fe_above_version, "v6: no v7 member is called");
      /* The local branch still answers in full */
      CHECK(filestream_stat_identity("hybrid_v7.bin", &id) == 1,
            "v6: a plain path still answers locally");
      CHECK(fe_files_live == 0, "v7: frontend file handles released");
      remove("hybrid_v7.bin");
   }

   {
      FILE *plain = fopen("hybrid_optical.bin", "wb");
      RFILE *f;
      char bytes[5];
      CHECK(plain != NULL, "optical: create local payload fixture");
      if (plain) { fwrite("LOCAL", 1, 5, plain); fclose(plain); }
      fe_reset(7);
      iface_in_use = &iface_v7;
      vfs_hybrid_init(env_cb, NULL);
      f = filestream_open("cdrom://test/drive.iso", RETRO_VFS_FILE_ACCESS_READ, 0);
      CHECK(f != NULL && optical_attempts == 1 && fe_file_opens == 0,
            "optical: locally supported URI bypasses frontend VFS");
      if (f)
      {
         CHECK(filestream_read(f, bytes, 5) == 5 && !memcmp(bytes, "LOCAL", 5),
               "optical: reads use the owning local handle");
         filestream_close(f);
      }
      f = filestream_open("cdrom://test/missing.iso", RETRO_VFS_FILE_ACCESS_READ, 0);
      CHECK(f != NULL && optical_attempts == 2 && fe_file_opens == 1,
            "optical: unavailable local drive falls back to frontend");
      if (f) filestream_close(f);
      f = filestream_open("content://media/item", RETRO_VFS_FILE_ACCESS_READ, 0);
      CHECK(f != NULL && optical_attempts == 2 && fe_file_opens == 2,
            "optical: other URI schemes retain frontend routing");
      if (f) filestream_close(f);
      CHECK(fe_files_live == 0, "optical: all frontend handles released");
      remove("hybrid_optical.bin");
   }
   if (test_fails)
   {
      printf("== %d FAILURES ==\n", test_fails);
      return 1;
   }
   printf("== vfs_hybrid_test: all tests pass ==\n");
   return 0;
}
