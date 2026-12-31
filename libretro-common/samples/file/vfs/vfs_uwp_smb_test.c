/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/* The UWP backend's smb:// paths, on a share kept in memory: each call
 * has to reach the SMB client, and what the client answers has to reach
 * the caller. Windows only: mingw-w64, run on Windows or under Wine. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <streams/file_stream.h>

#include <windows.h>
#include <fileapifromapp.h>
#include <aclapi.h>
#include <sddl.h>

/* Nothing in the backend may count on what a new allocation holds */
static void *dirty_malloc(size_t len)
{
   void *p = malloc(len);
   if (p)
      memset(p, 0xA5, len);
   return p;
}
#define malloc(len) dirty_malloc(len)
#include "../../../vfs/vfs_implementation_uwp.c"
#undef malloc

#define SHARE     "smb://server/share"
#define NODES     16
#define NODE_CAP  64
#define NODE_TIME 1700000000

#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

struct node
{
   int64_t size;
   char    path[64];
   uint8_t data[NODE_CAP];
   bool    used;
   bool    dir;
};

static struct node nodes[NODES];
static int     failures;
static int     closes;
static int     asked;
static bool    silent;      /* the server answers nothing */
static bool    close_fails;
static bool    no_time;

/* A separator @path ends in does not count, as with the client */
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

/* ---- the client ---------------------------------------------------- */

bool retro_vfs_file_open_smb(libretro_vfs_implementation_file *stream,
      const char *path, unsigned mode, unsigned hints)
{
   struct node *n = silent ? NULL : node_find(path);
   (void)hints;
   if (silent || (n && n->dir))
      return false;
   if (     (mode & RETRO_VFS_FILE_ACCESS_WRITE)
         && !(mode & RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING))
   {
      if (!n && parent_there(path))
         n = node_add(path, NULL, false);
      if (n)
         n->size = 0;
   }
   if (!n)
      return false;
   /* the slot holds the position */
   stream->smb_slot = 0;
   stream->smb_fh   = (intptr_t)n;
   stream->smb_ctx  = (intptr_t)n;
   return true;
}

int64_t retro_vfs_file_read_smb(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len)
{
   struct node *n = (struct node*)stream->smb_fh;
   int64_t left   = n->size - stream->smb_slot;
   if ((int64_t)len > left)
      len = (uint64_t)left;
   memcpy(s, n->data + stream->smb_slot, (size_t)len);
   stream->smb_slot += (intptr_t)len;
   return (int64_t)len;
}

int64_t retro_vfs_file_view_smb(libretro_vfs_implementation_file *stream,
      uint64_t len, const uint8_t **ptr)
{
   (void)stream;
   (void)len;
   (void)ptr;
   return -1;
}

int64_t retro_vfs_file_write_smb(libretro_vfs_implementation_file *stream,
      const void *s, uint64_t len)
{
   struct node *n = (struct node*)stream->smb_fh;
   if (stream->smb_slot + (int64_t)len > NODE_CAP)
      return -1;
   memcpy(n->data + stream->smb_slot, s, (size_t)len);
   stream->smb_slot += (intptr_t)len;
   if (stream->smb_slot > n->size)
      n->size = stream->smb_slot;
   return (int64_t)len;
}

int64_t retro_vfs_file_seek_smb(libretro_vfs_implementation_file *stream,
      int64_t offset, int whence)
{
   struct node *n = (struct node*)stream->smb_fh;
   if (whence == SEEK_CUR)
      offset += stream->smb_slot;
   else if (whence == SEEK_END)
      offset += n->size;
   stream->smb_slot = (intptr_t)offset;
   return 0;
}

int64_t retro_vfs_file_tell_smb(libretro_vfs_implementation_file *stream)
{
   return stream->smb_slot;
}

int retro_vfs_file_close_smb(libretro_vfs_implementation_file *stream)
{
   if (!stream->smb_ctx)
      return -1;
   if (stream->smb_ctx != stream->smb_fh)
   {
      fprintf(stderr, "FAIL: a stream that never opened is closed\n");
      failures++;
      return -1;
   }
   stream->smb_ctx = 0;
   closes++;
   return close_fails ? -1 : 0;
}

int retro_vfs_file_error_smb(libretro_vfs_implementation_file *stream)
{
   (void)stream;
   return 0;
}

int retro_vfs_file_remove_smb(const char *path)
{
   struct node *n = silent ? NULL : node_find(path);
   if (!n || n->dir)
      return -1;
   n->used = false;
   return 0;
}

int retro_vfs_file_rename_smb(const char *old_path, const char *new_path)
{
   struct node *n  = silent ? NULL : node_find(old_path);
   struct node *to = node_find(new_path);
   if (!n || strncmp(new_path, SHARE "/", sizeof(SHARE)))
      return -1;
   if (to)
      to->used = false;
   strlcpy(n->path, new_path, sizeof(n->path));
   return 0;
}

int retro_vfs_mkdir_smb(const char *path)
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

int retro_vfs_rmdir_smb(const char *path)
{
   struct node *n = silent ? NULL : node_find(path);
   if (!n || !n->dir)
      return -1;
   n->used = false;
   return 0;
}

int retro_vfs_stat_smb(const char *path, int64_t *size, int64_t *mtime)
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

int retro_vfs_presence_smb(const char *path)
{
   asked++;
   return silent ? -1 : node_find(path) ? 1 : 0;
}

bool retro_vfs_quiet_smb(int waits)
{
   return silent && waits == 2;
}

smb_dir_handle *retro_vfs_opendir_smb(const char *path, bool include_hidden)
{
   (void)path;
   (void)include_hidden;
   return NULL;
}

struct smbc_dirent *retro_vfs_readdir_smb(smb_dir_handle *dh)
{
   (void)dh;
   return NULL;
}

int retro_vfs_dirent_stat_smb(smb_dir_handle *dh, int64_t *size, int64_t *mtime)
{
   (void)dh;
   (void)size;
   (void)mtime;
   return 0;
}

int retro_vfs_closedir_smb(smb_dir_handle *dh)
{
   (void)dh;
   return 0;
}

/* ---- the lanes ----------------------------------------------------- */

static void share_reset(void)
{
   memset(nodes, 0, sizeof(nodes));
   silent = close_fails = no_time = false;
   node_add(SHARE, NULL, true);
   node_add(SHARE "/dir", NULL, true);
   node_add(SHARE "/file", "contents", false);
}

static void check_stat(void)
{
   int64_t size  = -7;
   int64_t mtime = -7;
   share_reset();
   CHECK(retro_vfs_stat_64_impl(SHARE "/file", &size) == RETRO_VFS_STAT_IS_VALID);
   CHECK(size == 8);
   CHECK(path_is_directory(SHARE "/dir"));
   CHECK(!path_is_valid(SHARE "/none"));
   CHECK(retro_vfs_presence_impl(SHARE "/file") == 1);
   CHECK(retro_vfs_presence_impl(SHARE "/none") == 0);
   CHECK(retro_vfs_get_mtime_impl(SHARE "/file", &mtime) == 0);
   CHECK(mtime == NODE_TIME);
   mtime   = -7;
   no_time = true;
   CHECK(retro_vfs_get_mtime_impl(SHARE "/file", &mtime) == -1);
   CHECK(mtime == -7);
   CHECK(!retro_vfs_quiet_impl(SHARE "/file", 2));
   silent  = true;
   CHECK(retro_vfs_presence_impl(SHARE "/file") == -1);
   CHECK(retro_vfs_quiet_impl(SHARE "/file", 2));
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
   f = retro_vfs_file_open_impl(SHARE "/file", RETRO_VFS_FILE_ACCESS_READ, 0);
   CHECK(f);
   if (f)
   {
      CHECK(retro_vfs_file_size_impl(f) == 8);
      CHECK(retro_vfs_file_tell_impl(f) == 0);
      CHECK(retro_vfs_file_read_impl(f, buf, 8) == 8 && !memcmp(buf, "contents", 8));
      CHECK(retro_vfs_file_close_impl(f) == 0);
   }
   f = retro_vfs_file_open_impl(SHARE "/file", update, 0);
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
   CHECK(node_holds(SHARE "/file", "COntents"));
   CHECK(closes == 2);
   /* No such mode: refused before the client is asked */
   CHECK(!retro_vfs_file_open_impl(SHARE "/file", 0, 0));
   CHECK(closes == 2);
}

static void check_change(void)
{
   share_reset();
   CHECK(path_mkdir(SHARE "/dir"));
   CHECK(path_mkdir(SHARE "/new"));
   CHECK(node_find(SHARE "/new") != NULL);
   CHECK(retro_vfs_mkdir_impl(SHARE "/new") == -2);
   CHECK(retro_vfs_rmdir_impl(SHARE "/new") == 0);
   CHECK(!node_find(SHARE "/new"));
   CHECK(filestream_write_file_atomic(SHARE "/file", "newer", 5));
   CHECK(node_holds(SHARE "/file", "newer"));
   CHECK(!node_find(SHARE "/file.tmp"));
   CHECK(filestream_write_file_atomic(SHARE "/other", "first", 5));
   CHECK(node_holds(SHARE "/other", "first"));
   CHECK(retro_vfs_file_rename_impl(SHARE "/other", "local") == -1);
   CHECK(filestream_delete(SHARE "/other") == 0);
   CHECK(!node_find(SHARE "/other"));
   /* A write the server only refuses at the close replaces nothing */
   close_fails = true;
   CHECK(!filestream_write_file_atomic(SHARE "/file", "lost", 4));
   CHECK(node_holds(SHARE "/file", "newer"));
   CHECK(!node_find(SHARE "/file.tmp"));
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

static void check_copy(void)
{
   /* The backend opens a whole path only */
   char local[MAX_PATH + 32];
   DWORD len = GetTempPathA(MAX_PATH, local);
   CHECK(len && len < MAX_PATH);
   strlcpy(local + len, "uwp_smb_copy.bin", sizeof(local) - len);
   share_reset();
   CHECK(copy(SHARE "/file", SHARE "/a/b/file", 0) == RETRO_VFS_COPY_DONE);
   CHECK(node_holds(SHARE "/a/b/file", "contents"));
   node_add(SHARE "/old", "old", false);
   CHECK(copy(SHARE "/file", SHARE "/old", 0) == RETRO_VFS_COPY_FAILED);
   CHECK(node_holds(SHARE "/old", "old"));
   CHECK(copy(SHARE "/file", SHARE "/old", RETRO_VFS_COPY_OVERWRITE)
         == RETRO_VFS_COPY_DONE);
   CHECK(node_holds(SHARE "/old", "contents"));
   CHECK(copy(SHARE "/file", local, RETRO_VFS_COPY_OVERWRITE)
         == RETRO_VFS_COPY_DONE);
   CHECK(path_get_size(local) == 8);
   /* A silent server is not asked about each directory in turn: the
    * destination, then its parent */
   silent = true;
   asked  = 0;
   CHECK(copy(local, SHARE "/c/d/e/f", 0) == RETRO_VFS_COPY_FAILED);
   CHECK(asked == 2);
   CHECK(retro_vfs_file_remove_impl(local) == 0);
}

int main(void)
{
   check_stat();
   check_open();
   check_change();
   check_copy();
   if (failures)
      return 1;
   puts("PASS UWP backend: smb:// paths");
   return 0;
}
