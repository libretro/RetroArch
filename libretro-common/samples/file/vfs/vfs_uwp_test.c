/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/* The UWP backend: files and copies on this machine, and smb:// and
 * nfs:// paths on a share kept in memory, where each call has to reach
 * the client of its scheme, and what that answers the caller. Windows
 * only: mingw-w64, run on Windows or under Wine. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <retro_dirent.h>
#include <streams/file_stream.h>

#include <windows.h>
#include <fileapifromapp.h>
#include <aclapi.h>
#include <sddl.h>

/* Nothing in the backend may count on what a new allocation holds */
static size_t largest_malloc;
static void *dirty_malloc(size_t len)
{
   void *p = malloc(len);
   if (p)
      memset(p, 0xA5, len);
   if (len > largest_malloc)
      largest_malloc = len;
   return p;
}
#define malloc(len) dirty_malloc(len)

/* File handles and events the backend has open */
static volatile LONG held;
static HANDLE held_event(void)
{
   HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
   if (ev)
      InterlockedIncrement(&held);
   return ev;
}

static BOOL held_close(HANDLE h)
{
   InterlockedDecrement(&held);
   return CloseHandle(h);
}

/* Opens, by kind, and one that is refused */
static volatile LONG opens, overlapped_opens;
static bool refuse_overlapped, refuse_second;
static HANDLE counted_open(const wchar_t *path, DWORD access, DWORD share,
      DWORD disposition, const CREATEFILE2_EXTENDED_PARAMETERS *params)
{
   HANDLE h;
   bool overlapped = params && (params->dwFileFlags & FILE_FLAG_OVERLAPPED);
   InterlockedIncrement(&opens);
   if (overlapped)
      InterlockedIncrement(&overlapped_opens);
   if ((overlapped && refuse_overlapped) || refuse_second)
   {
      SetLastError(ERROR_ACCESS_DENIED);
      return INVALID_HANDLE_VALUE;
   }
   h = uwp_sim_create_file2(path, access, share, disposition, params);
   if (h != INVALID_HANDLE_VALUE)
      InterlockedIncrement(&held);
   return h;
}

static HANDLE held_open(const wchar_t *path, DWORD access, DWORD share,
      SECURITY_ATTRIBUTES *security, DWORD disposition, DWORD flags,
      HANDLE like)
{
   HANDLE h = CreateFileW(path, access, share, security, disposition,
         flags, like);
   if (h != INVALID_HANDLE_VALUE)
      InterlockedIncrement(&held);
   return h;
}

#define CreateEventW(a, b, c, d) held_event()
#undef  CreateFileFromAppW
#define CreateFileFromAppW held_open
#define CloseHandle(h)           held_close(h)
#undef  CreateFile2FromAppW
#define CreateFile2FromAppW counted_open
#include "../../../vfs/vfs_implementation_uwp.c"
#undef malloc
#undef CreateEventW
#undef CloseHandle

#define NODES     16
#define NODE_CAP  64
#define NODE_TIME 1700000000

#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL line %d (%s): %s\n", __LINE__, scheme, #c); \
   failures++; } } while (0)

struct node
{
   int64_t size;
   char    path[64];
   uint8_t data[NODE_CAP];
   bool    used;
   bool    dir;
};

static struct node nodes[NODES];
static const char *scheme = "local";
static int     failures;
static int     closes;
static int     asked;
static int     reads;
static bool    silent;      /* the server answers nothing */
static bool    close_fails;
static bool    no_time;
static bool    lends;       /* the client has read ahead */

/* @rel on the share, by the scheme under test. Four may be in use. */
static const char *U(const char *rel)
{
   static char bufs[4][64];
   static unsigned next;
   char *s = bufs[next++ & 3];
   snprintf(s, sizeof(bufs[0]), "%s://server/share%s", scheme, rel);
   return s;
}

/* A separator @path ends in does not count, as with the clients */
static struct node *node_find(const char *path)
{
   int i;
   size_t len = strlen(path);
   if (len && path[len - 1] == '/')
      len--;
   for (i = 0; i < NODES; i++)
      if (     nodes[i].used && strlen(nodes[i].path) == len
            && !memcmp(nodes[i].path, path, len))
         return &nodes[i];
   return NULL;
}

static struct node *node_add(const char *path, const char *data, bool dir)
{
   int i;
   for (i = 0; i < NODES; i++)
      if (!nodes[i].used)
      {
         memset(&nodes[i], 0, sizeof(nodes[i]));
         nodes[i].used = true;
         nodes[i].dir  = dir;
         strlcpy(nodes[i].path, path, sizeof(nodes[i].path));
         if (data)
         {
            nodes[i].size = (int64_t)strlen(data);
            memcpy(nodes[i].data, data, strlen(data));
         }
         return &nodes[i];
      }
   abort();
   return NULL;
}

static bool node_holds(const char *path, const char *data)
{
   struct node *n = node_find(path);
   return n && n->size == (int64_t)strlen(data)
      && !memcmp(n->data, data, strlen(data));
}

static bool parent_there(const char *path)
{
   char dir[64];
   char *sep;
   struct node *n;
   strlcpy(dir, path, sizeof(dir));
   if (!(sep = strrchr(dir, '/')))
      return false;
   *sep = '\0';
   n    = node_find(dir);
   return n && n->dir;
}

/* ---- the clients --------------------------------------------------- */

static void reached(const char *client)
{
   if (strcmp(client, scheme))
   {
      fprintf(stderr, "FAIL: the %s client is asked, for %s\n", client, scheme);
      failures++;
   }
}

static struct node *share_open(const char *path, unsigned mode)
{
   struct node *n = silent ? NULL : node_find(path);
   if (silent || (n && n->dir))
      return NULL;
   if (     (mode & RETRO_VFS_FILE_ACCESS_WRITE)
         && !(mode & RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING))
   {
      if (!n && parent_there(path))
         n = node_add(path, NULL, false);
      if (n)
         n->size = 0;
   }
   return n;
}

static int64_t share_view(struct node *n, intptr_t *pos, uint64_t len,
      const uint8_t **ptr)
{
   int64_t left = n->size - *pos;
   if (!lends)
      return -1;
   if ((int64_t)len > left)
      len = (uint64_t)left;
   *ptr  = n->data + *pos;
   *pos += (intptr_t)len;
   return (int64_t)len;
}

static int64_t share_read(struct node *n, intptr_t *pos, void *s, uint64_t len)
{
   int64_t left = n->size - *pos;
   reads++;
   if ((int64_t)len > left)
      len = (uint64_t)left;
   memcpy(s, n->data + *pos, (size_t)len);
   *pos += (intptr_t)len;
   return (int64_t)len;
}

static int64_t share_write(struct node *n, intptr_t *pos, const void *s,
      uint64_t len)
{
   if (*pos + (int64_t)len > NODE_CAP)
      return -1;
   memcpy(n->data + *pos, s, (size_t)len);
   *pos += (intptr_t)len;
   if (*pos > n->size)
      n->size = *pos;
   return (int64_t)len;
}

static int64_t share_seek(struct node *n, intptr_t *pos, int64_t offset,
      int whence)
{
   *pos = (intptr_t)(offset + (whence == SEEK_CUR ? *pos
         : whence == SEEK_END ? n->size : 0));
   return 0;
}

static int share_close(intptr_t *fh)
{
   if (!*fh)
      return -1;
   if (*fh < (intptr_t)nodes || *fh >= (intptr_t)(nodes + NODES))
   {
      fprintf(stderr, "FAIL: a stream that never opened is closed\n");
      failures++;
      return -1;
   }
   *fh = 0;
   closes++;
   return close_fails ? -1 : 0;
}

static int share_remove(const char *path, bool dir)
{
   struct node *n = silent ? NULL : node_find(path);
   if (!n || n->dir != dir)
      return -1;
   n->used = false;
   return 0;
}

static int share_rename(const char *old_path, const char *new_path)
{
   struct node *n  = silent ? NULL : node_find(old_path);
   struct node *to = node_find(new_path);
   if (!n || strncmp(new_path, U("/"), strlen(U("/"))))
      return -1;
   if (to)
      to->used = false;
   strlcpy(n->path, new_path, sizeof(n->path));
   return 0;
}

static int share_mkdir(const char *path)
{
   if (silent)
      return -1;
   if (node_find(path))
      return -2;
   if (!parent_there(path))
      return -1;
   node_add(path, NULL, true);
   return 0;
}

static int share_stat(const char *path, int64_t *size, int64_t *mtime)
{
   struct node *n;
   asked++;
   if (silent || !(n = node_find(path)))
      return 0;
   if (size)
      *size  = n->size;
   if (mtime && !no_time)
      *mtime = NODE_TIME;
   return RETRO_VFS_STAT_IS_VALID | (n->dir ? RETRO_VFS_STAT_IS_DIRECTORY : 0);
}

static int share_presence(const char *path)
{
   asked++;
   return silent ? -1 : node_find(path) ? 1 : 0;
}

/* The next of what is directly under @dir, from *@at on */
static struct node *share_next(const char *dir, int *at)
{
   size_t len = strlen(dir);
   while (*at < NODES)
   {
      struct node *n = &nodes[(*at)++];
      if (     n->used && !strncmp(n->path, dir, len) && n->path[len] == '/'
            && !strchr(n->path + len + 1, '/'))
         return n;
   }
   return NULL;
}

#define CLIENT(name, fh, pos) \
bool retro_vfs_file_open_##name(libretro_vfs_implementation_file *stream, \
      const char *path, unsigned mode, unsigned hints) \
{ \
   (void)hints; \
   reached(#name); \
   stream->pos = 0; \
   stream->fh  = (intptr_t)share_open(path, mode); \
   return stream->fh != 0; \
} \
int64_t retro_vfs_file_read_##name(libretro_vfs_implementation_file *stream, \
      void *s, uint64_t len) \
{ \
   return share_read((struct node*)stream->fh, &stream->pos, s, len); \
} \
int64_t retro_vfs_file_view_##name(libretro_vfs_implementation_file *stream, \
      uint64_t len, const uint8_t **ptr) \
{ \
   return share_view((struct node*)stream->fh, &stream->pos, len, ptr); \
} \
int64_t retro_vfs_file_write_##name(libretro_vfs_implementation_file *stream, \
      const void *s, uint64_t len) \
{ \
   return share_write((struct node*)stream->fh, &stream->pos, s, len); \
} \
int64_t retro_vfs_file_seek_##name(libretro_vfs_implementation_file *stream, \
      int64_t offset, int whence) \
{ \
   return share_seek((struct node*)stream->fh, &stream->pos, offset, whence); \
} \
int64_t retro_vfs_file_tell_##name(libretro_vfs_implementation_file *stream) \
{ \
   return stream->pos; \
} \
int retro_vfs_file_close_##name(libretro_vfs_implementation_file *stream) \
{ \
   return share_close(&stream->fh); \
} \
int retro_vfs_file_error_##name(libretro_vfs_implementation_file *stream) \
{ \
   (void)stream; \
   return 0; \
} \
int retro_vfs_file_remove_##name(const char *path) \
{ \
   reached(#name); \
   return share_remove(path, false); \
} \
int retro_vfs_file_rename_##name(const char *old_path, const char *new_path) \
{ \
   reached(#name); \
   return share_rename(old_path, new_path); \
} \
int retro_vfs_mkdir_##name(const char *path) \
{ \
   reached(#name); \
   return share_mkdir(path); \
} \
int retro_vfs_rmdir_##name(const char *path) \
{ \
   reached(#name); \
   return share_remove(path, true); \
} \
int retro_vfs_stat_##name(const char *path, int64_t *size, int64_t *mtime) \
{ \
   reached(#name); \
   return share_stat(path, size, mtime); \
} \
int retro_vfs_presence_##name(const char *path) \
{ \
   reached(#name); \
   return share_presence(path); \
}

CLIENT(smb, smb_fh, smb_slot)
CLIENT(nfs, nfs_fh, nfs_ctx)

bool retro_vfs_quiet_smb(int waits)
{
   reached("smb");
   return silent && waits == 2;
}

bool retro_vfs_quiet_nfs(const char *path, int waits)
{
   reached("nfs");
   return silent && waits == 2 && node_find(path);
}

/* Both keep what they list in the handle's own fields */
smb_dir_handle *retro_vfs_opendir_smb(const char *path, bool include_hidden)
{
   smb_dir_handle *dh = node_find(path)
      ? (smb_dir_handle*)calloc(1, sizeof(*dh)) : NULL;
   (void)include_hidden;
   reached("smb");
   if (dh)
      dh->slot = node_find(path);
   return dh;
}

struct smbc_dirent *retro_vfs_readdir_smb(smb_dir_handle *dh)
{
   int at          = (int)dh->share_index;
   const char *dir = ((struct node*)dh->slot)->path;
   struct node *n  = silent ? NULL : share_next(dir, &at);
   dh->share_index = (unsigned)at;
   dh->entry_valid = n != NULL;
   dh->error       = silent;
   if (!n)
      return NULL;
   dh->ent.name    = n->path + strlen(dir) + 1;
   dh->ent.size    = n->size;
   dh->ent.type    = n->dir ? RETRO_SMB_DIRENT_DIR : RETRO_SMB_DIRENT_FILE;
   return &dh->ent;
}

int retro_vfs_dirent_stat_smb(smb_dir_handle *dh, int64_t *size, int64_t *mtime)
{
   *size  = dh->ent.size;
   *mtime = NODE_TIME;
   return RETRO_VFS_STAT_IS_VALID;
}

int retro_vfs_closedir_smb(smb_dir_handle *dh)
{
   closes++;
   free(dh);
   return 0;
}

nfs_dir_handle *retro_vfs_opendir_nfs(const char *path, bool include_hidden)
{
   nfs_dir_handle *dh = node_find(path)
      ? (nfs_dir_handle*)calloc(1, sizeof(*dh)) : NULL;
   (void)include_hidden;
   reached("nfs");
   if (dh)
      dh->dir = node_find(path);
   return dh;
}

struct nfs_dirent *retro_vfs_readdir_nfs(nfs_dir_handle *dh)
{
   int at          = (int)(intptr_t)dh->ctx;
   const char *dir = ((struct node*)dh->dir)->path;
   struct node *n  = silent ? NULL : share_next(dir, &at);
   dh->ctx         = (void*)(intptr_t)at;
   dh->ent.name    = NULL;
   dh->error       = silent;
   if (!n)
      return NULL;
   dh->ent.name    = n->path + strlen(dir) + 1;
   dh->ent.size    = n->size;
   dh->ent.type    = n->dir ? RETRO_NFS_DIRENT_DIR : RETRO_NFS_DIRENT_FILE;
   return &dh->ent;
}

int retro_vfs_dirent_stat_nfs(nfs_dir_handle *dh, const char *dir,
      int64_t *size, int64_t *mtime)
{
   if (strcmp(dir, ((struct node*)dh->dir)->path))
      return 0;
   *size  = dh->ent.size;
   *mtime = NODE_TIME;
   return RETRO_VFS_STAT_IS_VALID;
}

int retro_vfs_closedir_nfs(nfs_dir_handle *dh)
{
   closes++;
   free(dh);
   return 0;
}

/* ---- the lanes ----------------------------------------------------- */

static void share_reset(void)
{
   memset(nodes, 0, sizeof(nodes));
   silent = close_fails = no_time = lends = false;
   node_add(U(""), NULL, true);
   node_add(U("/dir"), NULL, true);
   node_add(U("/file"), "contents", false);
}

static void check_stat(void)
{
   int64_t size  = -7;
   int64_t mtime = -7;
   share_reset();
   CHECK(retro_vfs_stat_64_impl(U("/file"), &size) == RETRO_VFS_STAT_IS_VALID);
   CHECK(size == 8);
   CHECK(path_is_directory(U("/dir")));
   CHECK(!path_is_valid(U("/none")));
   CHECK(retro_vfs_presence_impl(U("/file")) == 1);
   CHECK(retro_vfs_presence_impl(U("/none")) == 0);
   CHECK(retro_vfs_get_mtime_impl(U("/file"), &mtime) == 0);
   CHECK(mtime == NODE_TIME);
   mtime   = -7;
   no_time = true;
   CHECK(retro_vfs_get_mtime_impl(U("/file"), &mtime) == -1);
   CHECK(mtime == -7);
   CHECK(!retro_vfs_quiet_impl(U("/file"), 2));
   silent  = true;
   CHECK(retro_vfs_presence_impl(U("/file")) == -1);
   CHECK(retro_vfs_quiet_impl(U("/file"), 2));
   CHECK(!retro_vfs_quiet_impl("local", 2));
}

static void check_open(void)
{
   libretro_vfs_implementation_file *f;
   const unsigned update = RETRO_VFS_FILE_ACCESS_READ_WRITE
      | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING;
   char buf[8];
   share_reset();
   closes = 0;
   f = retro_vfs_file_open_impl(U("/file"), RETRO_VFS_FILE_ACCESS_READ, 0);
   CHECK(f);
   if (f)
   {
      CHECK(!strcmp(retro_vfs_file_get_path_impl(f), U("/file")));
      CHECK(retro_vfs_file_size_impl(f) == 8);
      CHECK(retro_vfs_file_read_at_impl(f, buf, 8, 0) == -1);
      CHECK(retro_vfs_file_tell_impl(f) == 0);
      CHECK(retro_vfs_file_read_impl(f, buf, 8) == 8 && !memcmp(buf, "contents", 8));
      CHECK(retro_vfs_file_close_impl(f) == 0);
   }
   f = retro_vfs_file_open_impl(U("/file"), update, 0);
   CHECK(f);
   if (f)
   {
      CHECK(retro_vfs_file_size_impl(f) == 8);
      CHECK(retro_vfs_file_write_impl(f, "CO", 2) == 2);
      CHECK(retro_vfs_file_size_impl(f) == 8);
      CHECK(retro_vfs_file_flush_impl(f) == 0);
      CHECK(retro_vfs_file_truncate_impl(f, 2) == -1);
      CHECK(retro_vfs_file_close_impl(f) == 0);
   }
   CHECK(node_holds(U("/file"), "COntents"));
   CHECK(closes == 2);
   /* No such mode, and no such file */
   CHECK(!retro_vfs_file_open_impl(U("/file"), 0, 0));
   CHECK(!retro_vfs_file_open_impl(U("/none"), RETRO_VFS_FILE_ACCESS_READ, 0));
   CHECK(closes == 2);
}

static void check_list(void)
{
   struct RDIR *d;
   int files = 0, dirs = 0;
   share_reset();
   closes = 0;
   CHECK((d = retro_opendir(U(""))) != NULL);
   while (d && retro_readdir(d))
   {
      int64_t size = 0, mtime = 0;
      if (retro_dirent_is_dir(d, NULL))
      {
         CHECK(!strcmp(retro_dirent_get_name(d), "dir"));
         dirs++;
         continue;
      }
      files++;
      CHECK(!strcmp(retro_dirent_get_name(d), "file"));
      CHECK(retro_dirent_stat(d, &size, &mtime) == RETRO_VFS_STAT_IS_VALID);
      CHECK(size == 8 && mtime == NODE_TIME);
      CHECK(!retro_vfs_dirent_is_link_impl((libretro_vfs_implementation_dir*)d));
   }
   CHECK(files == 1 && dirs == 1);
   if (d)
   {
      CHECK(!retro_vfs_dirent_error_impl((libretro_vfs_implementation_dir*)d));
      silent = true;
      CHECK(!retro_readdir(d));
      CHECK(retro_vfs_dirent_error_impl((libretro_vfs_implementation_dir*)d));
      retro_closedir(d);
   }
   CHECK(closes == 1);
   CHECK(!retro_opendir(U("/none")));
}

static void check_change(void)
{
   share_reset();
   CHECK(path_mkdir(U("/dir")));
   CHECK(path_mkdir(U("/new")));
   CHECK(node_find(U("/new")) != NULL);
   CHECK(retro_vfs_mkdir_impl(U("/new")) == -2);
   CHECK(retro_vfs_rmdir_impl(U("/new")) == 0);
   CHECK(!node_find(U("/new")));
   CHECK(filestream_write_file_atomic(U("/file"), "newer", 5));
   CHECK(node_holds(U("/file"), "newer"));
   CHECK(!node_find(U("/file.tmp")));
   CHECK(filestream_write_file_atomic(U("/other"), "first", 5));
   CHECK(node_holds(U("/other"), "first"));
   CHECK(retro_vfs_file_rename_impl(U("/other"), "local") == -1);
   CHECK(filestream_delete(U("/other")) == 0);
   CHECK(!node_find(U("/other")));
   CHECK(!retro_vfs_file_remove_if_exists_impl(U("/none")));
   /* A write the server only refuses at the close replaces nothing */
   close_fails = true;
   CHECK(!filestream_write_file_atomic(U("/file"), "lost", 4));
   CHECK(node_holds(U("/file"), "newer"));
   CHECK(!node_find(U("/file.tmp")));
}

static int copy(const char *src, const char *dst, unsigned flags)
{
   int status = RETRO_VFS_COPY_RUNNING;
   struct retro_vfs_copy_handle *h = retro_vfs_copy_begin_impl(src, dst, flags);
   if (!h)
      return RETRO_VFS_COPY_FAILED;
   while (status == RETRO_VFS_COPY_RUNNING)
      status = retro_vfs_copy_step_impl(h, 0, NULL, NULL);
   retro_vfs_copy_close_impl(h);
   return status;
}

/* The backend opens a whole path only */
static void local_path(char *s, size_t len, const char *name)
{
   DWORD _len = GetTempPathA(MAX_PATH, s);
   CHECK(_len && _len < MAX_PATH);
   strlcpy(s + _len, name, len - _len);
}

static void check_copy(void)
{
   char local[MAX_PATH + 32];
   local_path(local, sizeof(local), "vfs_uwp_copy.bin");
   share_reset();
   CHECK(copy(U("/file"), U("/a/b/file"), 0) == RETRO_VFS_COPY_DONE);
   CHECK(node_holds(U("/a/b/file"), "contents"));
   node_add(U("/old"), "old", false);
   CHECK(copy(U("/file"), U("/old"), 0) == RETRO_VFS_COPY_FAILED);
   CHECK(node_holds(U("/old"), "old"));
   CHECK(copy(U("/file"), U("/old"), RETRO_VFS_COPY_OVERWRITE)
         == RETRO_VFS_COPY_DONE);
   CHECK(node_holds(U("/old"), "contents"));
   /* What the client has read ahead is written from there: no buffer is
    * made and nothing read into one */
   lends          = true;
   reads          = 0;
   largest_malloc = 0;
   CHECK(copy(U("/file"), local, RETRO_VFS_COPY_OVERWRITE)
         == RETRO_VFS_COPY_DONE);
   CHECK(!reads);
   CHECK(largest_malloc < UWP_COPY_BUF_MIN);
   CHECK(path_get_size(local) == 8);
   /* A silent server is not asked about each directory in turn: the
    * destination, then its parent */
   silent = true;
   asked  = 0;
   CHECK(copy(local, U("/c/d/e/f"), 0) == RETRO_VFS_COPY_FAILED);
   CHECK(asked == 2);
   CHECK(retro_vfs_file_remove_impl(local) == 0);
}

/* A file of this machine: position, size and errors are the stream's */
static void check_local(void)
{
   libretro_vfs_implementation_file *f;
   char path[MAX_PATH + 32], twin[MAX_PATH + 32];
   uint8_t *big = (uint8_t*)calloc(1, 300000);
   void *back   = NULL;
   int64_t len  = 0;
   char buf[16];
   int i;
   scheme = "local";
   if (!big)
      abort();
   for (i = 0; i < 300000; i++)
      big[i] = (uint8_t)(i * 7 + (i >> 8));
   local_path(path, sizeof(path), "vfs_uwp_local.bin");
   local_path(twin, sizeof(twin), "vfs_uwp_twin.bin");
   f = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ_WRITE, 0);
   CHECK(f);
   if (f)
   {
      CHECK(retro_vfs_file_size_impl(f) == 0);
      CHECK(retro_vfs_file_write_impl(f, "0123456789", 10) == 10);
      CHECK(retro_vfs_file_size_impl(f) == 10);
      CHECK(retro_vfs_file_tell_impl(f) == 10);
      CHECK(retro_vfs_file_seek_impl(f, 2, SEEK_SET) == 0);
      CHECK(retro_vfs_file_seek_impl(f, 1, SEEK_CUR) == 0);
      CHECK(retro_vfs_file_read_impl(f, buf, 4) == 4 && !memcmp(buf, "3456", 4));
      CHECK(retro_vfs_file_write_impl(f, "xy", 2) == 2);
      CHECK(retro_vfs_file_size_impl(f) == 10);
      CHECK(retro_vfs_file_seek_impl(f, -4, SEEK_END) == 0);
      CHECK(retro_vfs_file_read_impl(f, buf, 16) == 4 && !memcmp(buf, "6xy9", 4));
      CHECK(retro_vfs_file_read_impl(f, buf, 16) == 0);
      CHECK(retro_vfs_file_seek_impl(f, -1, SEEK_SET) == -1);
      CHECK(retro_vfs_file_seek_impl(f, 0, 9) == -1);
      CHECK(retro_vfs_file_tell_impl(f) == 10);
      CHECK(retro_vfs_file_truncate_impl(f, 5) == 0);
      CHECK(retro_vfs_file_size_impl(f) == 5);
      CHECK(retro_vfs_file_tell_impl(f) == 10);
      CHECK(retro_vfs_file_seek_impl(f, 0, SEEK_END) == 0);
      CHECK(retro_vfs_file_tell_impl(f) == 5);
      CHECK(retro_vfs_file_flush_impl(f) == 0);
      CHECK(retro_vfs_file_error_impl(f) == 0);
      CHECK(retro_vfs_file_close_impl(f) == 0);
   }
   CHECK(path_get_size(path) == 5);
   f = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ, 0);
   CHECK(f);
   if (f)
   {
      CHECK(!strcmp(retro_vfs_file_get_path_impl(f), path));
      CHECK(retro_vfs_file_write_impl(f, "no", 2) == -1);
      CHECK(retro_vfs_file_error_impl(f) != 0);
      CHECK(retro_vfs_file_close_impl(f) == 0);
   }
   f = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_WRITE
         | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, 0);
   CHECK(f && retro_vfs_file_size_impl(f) == 5);
   if (f)
   {
      CHECK(retro_vfs_file_write_impl(f, "9", 1) == 1);
      CHECK(retro_vfs_file_close_impl(f) == 0);
   }
   CHECK(filestream_read_file(path, &back, &len) && len == 5
         && !memcmp(back, "91234", 5));
   free(back);
   back = NULL;
   CHECK(filestream_write_file_atomic(path, big, 300000));
   CHECK(copy(path, twin, RETRO_VFS_COPY_OVERWRITE) == RETRO_VFS_COPY_DONE);
   CHECK(filestream_read_file(twin, &back, &len) && len == 300000
         && !memcmp(back, big, 300000));
   free(back);
   CHECK(retro_vfs_file_remove_impl(twin) == 0);
   CHECK(retro_vfs_file_remove_impl(path) == 0);
   CHECK(!retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ, 0));
   CHECK(!retro_vfs_file_open_impl("", RETRO_VFS_FILE_ACCESS_READ, 0));
   CHECK(!retro_vfs_file_open_impl(NULL, RETRO_VFS_FILE_ACCESS_READ, 0));
   free(big);
}

#define AT_BYTES   1000000
#define AT_THREADS 12
#define AT_READS   400

static uint8_t at_byte(int64_t at)
{
   return (uint8_t)(at * 31 + (at >> 8) * 7);
}

struct at_job
{
   libretro_vfs_implementation_file *f;
   unsigned seed;
   int      wrong;
};

static DWORD WINAPI at_worker(LPVOID arg)
{
   static const unsigned lens[] = { 1, 2048, 19584, 65536 };
   struct at_job *j = (struct at_job*)arg;
   uint8_t *buf     = (uint8_t*)calloc(1, 65536);
   unsigned x       = j->seed;
   int i;
   if (!buf)
      abort();
   for (i = 0; i < AT_READS; i++)
   {
      int64_t at, want, k;
      unsigned len = lens[i & 3];
      x    = x * 1664525u + 1013904223u;
      at   = (x >> 4) % AT_BYTES;
      want = AT_BYTES - at < (int64_t)len ? AT_BYTES - at : (int64_t)len;
      if (retro_vfs_file_read_at_impl(j->f, buf, len, at) != want)
         j->wrong++;
      else
         for (k = 0; k < want; k++)
            if (buf[k] != at_byte(at + k))
            {
               j->wrong++;
               break;
            }
   }
   free(buf);
   return 0;
}

/* One stream read by many threads at once, each where it asks */
static void at_threads(const char *path)
{
   struct at_job jobs[AT_THREADS];
   HANDLE t[AT_THREADS];
   libretro_vfs_implementation_file *f = retro_vfs_file_open_impl(path,
         RETRO_VFS_FILE_ACCESS_READ, 0);
   int i;
   CHECK(f);
   if (!f)
      return;
   for (i = 0; i < AT_THREADS; i++)
   {
      jobs[i].f     = f;
      jobs[i].seed  = (unsigned)i * 7919u + 1u;
      jobs[i].wrong = 0;
      if (!(t[i] = CreateThread(NULL, 0, at_worker, &jobs[i], 0, NULL)))
         abort();
   }
   WaitForMultipleObjects(AT_THREADS, t, TRUE, INFINITE);
   for (i = 0; i < AT_THREADS; i++)
   {
      CloseHandle(t[i]);
      CHECK(!jobs[i].wrong);
   }
   CHECK(retro_vfs_file_tell_impl(f) == 0);
   CHECK(retro_vfs_file_close_impl(f) == 0);
}

static void check_read_at(void)
{
   libretro_vfs_implementation_file *f;
   char path[MAX_PATH + 32];
   uint8_t *big = (uint8_t*)calloc(1, AT_BYTES);
   uint8_t buf[16];
   int i;
   scheme = "local";
   if (!big)
      abort();
   for (i = 0; i < AT_BYTES; i++)
      big[i] = at_byte(i);
   local_path(path, sizeof(path), "vfs_uwp_at.bin");
   CHECK(filestream_write_file(path, big, AT_BYTES));

   opens = 0;
   CHECK((f = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ, 0))
         != NULL);
   if (f)
   {
      CHECK(opens == 1);
      CHECK(retro_vfs_file_seek_impl(f, 100, SEEK_SET) == 0);
      CHECK(retro_vfs_file_read_at_impl(f, buf, 16, 5000) == 16
            && !memcmp(buf, big + 5000, 16));
      CHECK(retro_vfs_file_read_at_impl(f, buf, 16, AT_BYTES - 4) == 4
            && !memcmp(buf, big + AT_BYTES - 4, 4));
      CHECK(retro_vfs_file_read_at_impl(f, buf, 16, AT_BYTES) == 0);
      CHECK(retro_vfs_file_read_at_impl(f, buf, 16, (int64_t)AT_BYTES * 9) == 0);
      CHECK(retro_vfs_file_read_at_impl(f, buf, 0, 0) == 0);
      CHECK(retro_vfs_file_read_at_impl(f, buf, 16, -1) == -1);
      CHECK(opens == 2);
      /* The stream's own position is not theirs */
      CHECK(retro_vfs_file_tell_impl(f) == 100);
      CHECK(retro_vfs_file_read_impl(f, buf, 16) == 16
            && !memcmp(buf, big + 100, 16));
      CHECK(retro_vfs_file_error_impl(f) == 0);
      CHECK(retro_vfs_file_close_impl(f) == 0);
   }

   /* What a stream has written is there to read */
   CHECK((f = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ_WRITE
               | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, 0)) != NULL);
   if (f)
   {
      CHECK(retro_vfs_file_read_at_impl(f, buf, 4, 0) == 4);
      CHECK(retro_vfs_file_write_impl(f, big, 4) == 4);
      CHECK(retro_vfs_file_write_impl(f, "wxyz", 4) == 4);
      CHECK(retro_vfs_file_read_at_impl(f, buf, 4, 4) == 4
            && !memcmp(buf, "wxyz", 4));
      CHECK(retro_vfs_file_seek_impl(f, 4, SEEK_SET) == 0);
      CHECK(retro_vfs_file_write_impl(f, big + 4, 4) == 4);
      CHECK(retro_vfs_file_close_impl(f) == 0);
   }

   overlapped_opens  = 0;
   at_threads(path);
   CHECK(overlapped_opens > 0);
   /* Calls in flight together have an event each */
   CHECK((f = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ, 0))
         != NULL);
   if (f)
   {
      HANDLE ev[10];
      int slot[10], k;
      for (i = 0; i < 10; i++)
      {
         ev[i] = uwp_event_take(f, &slot[i]);
         CHECK(ev[i] && (slot[i] >= 0) == (i < 8));
         for (k = 0; k < i; k++)
            CHECK(ev[k] != ev[i]);
      }
      for (i = 0; i < 10; i++)
         uwp_event_give(f, ev[i], slot[i]);
      CHECK(uwp_event_take(f, &slot[0]) == ev[0] && slot[0] == 0);
      uwp_event_give(f, ev[0], 0);
      CHECK(retro_vfs_file_close_impl(f) == 0);
   }

   CHECK(!held);
   /* No overlapped handle to be had: the same, in turn */
   refuse_overlapped = true;
   at_threads(path);
   refuse_overlapped = false;

   /* No second handle at all: the caller seeks, and it is asked once */
   CHECK((f = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ, 0))
         != NULL);
   refuse_second = true;
   opens = 0;
   if (f)
   {
      CHECK(retro_vfs_file_read_at_impl(f, buf, 4, 0) == -1);
      CHECK(retro_vfs_file_read_at_impl(f, buf, 4, 0) == -1);
      CHECK(opens == 1);
      CHECK(retro_vfs_file_close_impl(f) == 0);
   }
   refuse_second = false;
   CHECK(retro_vfs_file_remove_impl(path) == 0);
   free(big);
}

/* A file being read can be opened to be written, and the reverse; what
 * is open can't be renamed away or replaced */
static void check_sharing(void)
{
   libretro_vfs_implementation_file *r, *w;
   char path[MAX_PATH + 32], other[MAX_PATH + 32];
   char buf[8];
   scheme = "local";
   local_path(path, sizeof(path), "vfs_uwp_share.bin");
   local_path(other, sizeof(other), "vfs_uwp_other.bin");
   CHECK(filestream_write_file(path, "01234567", 8));
   CHECK(filestream_write_file(other, "other", 5));
   r = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ, 0);
   w = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ_WRITE
         | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, 0);
   CHECK(r && w);
   if (r && w)
   {
      CHECK(retro_vfs_file_write_impl(w, "xy", 2) == 2);
      CHECK(retro_vfs_file_read_impl(r, buf, 4) == 4 && !memcmp(buf, "xy23", 4));
      CHECK(retro_vfs_file_read_at_impl(r, buf, 2, 0) == 2 && !memcmp(buf, "xy", 2));
      CHECK(retro_vfs_file_truncate_impl(w, 6) == 0);
      CHECK(retro_vfs_file_read_impl(r, buf, 8) == 2 && !memcmp(buf, "45", 2));
   }
   if (r)
      retro_vfs_file_close_impl(r);
   if (w)
      retro_vfs_file_close_impl(w);
   w = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_WRITE, 0);
   CHECK(w && retro_vfs_file_write_impl(w, "log", 3) == 3);
   r = retro_vfs_file_open_impl(path, RETRO_VFS_FILE_ACCESS_READ, 0);
   CHECK(r && retro_vfs_file_read_impl(r, buf, 8) == 3 && !memcmp(buf, "log", 3));
   if (w)
      retro_vfs_file_close_impl(w);
   CHECK(retro_vfs_file_rename_impl(path, other) != 0);
   CHECK(retro_vfs_file_rename_impl(other, path) != 0);
   CHECK(retro_vfs_file_remove_impl(path) != 0);
   if (r)
      retro_vfs_file_close_impl(r);
   CHECK(path_get_size(path) == 3 && path_get_size(other) == 5);
   CHECK(retro_vfs_file_remove_impl(path) == 0);
   CHECK(retro_vfs_file_remove_impl(other) == 0);
}

int main(void)
{
   static const char *const schemes[] = { "smb", "nfs" };
   int i;
   check_local();
   check_read_at();
   check_sharing();
   for (i = 0; i < 2; i++)
   {
      scheme = schemes[i];
      check_stat();
      check_open();
      check_list();
      check_change();
      check_copy();
   }
   if (failures)
      return 1;
   puts("PASS UWP backend: local files, smb:// and nfs:// paths");
   return 0;
}
