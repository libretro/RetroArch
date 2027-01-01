/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vfs_implementation_nfs.h).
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

#ifndef VFS_IMPLEMENTATION_NFS_H
#define VFS_IMPLEMENTATION_NFS_H

#include <stdint.h>
#include <boolean.h>
#include <vfs/vfs.h>
#include <retro_common_api.h>
#include "vfs_cancel.h"

RETRO_BEGIN_DECLS

/* nfs:// backend over the built-in NFSv3 client (net/net_nfs3.c).
 * URL shape: nfs://server/export/path, or nfs://server/path with the
 * export from the settings, the path relative to it. */

#define RETRO_NFS_DEFAULT_TIMEOUT      5
#define RETRO_NFS_DEFAULT_NUM_CONTEXTS 4

#define RETRO_NFS_DIRENT_FILE 0
#define RETRO_NFS_DIRENT_DIR  1

struct nfs_settings
{
   const char *server_address;
   const char *export_path;
   unsigned    timeout;         /* seconds */
   unsigned    num_contexts;    /* connection pool size */
   unsigned    nfs_port;        /* 0: ask the portmapper */
   unsigned    mount_port;      /* 0: ask the portmapper */
   unsigned    version;         /* 0/3: NFSv3; 4: NFSv4.0 (no portmapper,
                                 * export is the server's pseudo path) */
   unsigned    readahead;       /* KiB per open file; 0: the client's default */
};
typedef struct nfs_settings nfs_settings_t;

/* As smb_cancel_scope(): @scope, or NULL, for the calling thread's calls
 * from here; the one before. */
vfs_cancel_t *nfs_cancel_scope(vfs_cancel_t *scope);

/* @name is the listing's own, lent until the next readdir or closedir */
struct nfs_dirent
{
   int64_t     size;
   int64_t     mtime;           /* 0: the server listed no details */
   const char *name;
   int         type;            /* RETRO_NFS_DIRENT_* */
};

typedef struct
{
   void *ctx;                   /* struct rnfs_ctx, from the pool */
   void *dir;                   /* struct rnfs_dir */
   struct nfs_dirent ent;
   bool error;                  /* the listing stopped on a read error */
} nfs_dir_handle;

/* Hands the client new settings: they are copied, strings included,
 * so the caller may change or free @new_cfg once this returns. */
bool nfs_init_cfg(const struct nfs_settings *new_cfg);

/* File operations */
bool retro_vfs_file_open_nfs(libretro_vfs_implementation_file *stream,
      const char *path, unsigned mode, unsigned hints);
int64_t retro_vfs_file_read_nfs(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len);
int64_t retro_vfs_file_view_nfs(libretro_vfs_implementation_file *stream,
      uint64_t len, const uint8_t **ptr);
int64_t retro_vfs_file_write_nfs(libretro_vfs_implementation_file *stream,
      const void *s, uint64_t len);
int64_t retro_vfs_file_seek_nfs(libretro_vfs_implementation_file *stream,
      int64_t offset, int whence);
int64_t retro_vfs_file_tell_nfs(libretro_vfs_implementation_file *stream);
int retro_vfs_file_close_nfs(libretro_vfs_implementation_file *stream);
int retro_vfs_file_remove_nfs(const char *path);
/* Replaces @new_path. -1, with nothing changed, unless both URLs name
 * the same server and export. */
int retro_vfs_file_rename_nfs(const char *old_path, const char *new_path);
/* As retro_vfs_mkdir_impl(), and the removal of an empty directory */
int retro_vfs_mkdir_nfs(const char *path);
int retro_vfs_rmdir_nfs(const char *path);

/* Directory operations */
nfs_dir_handle *retro_vfs_opendir_nfs(const char *path, bool include_hidden);
struct nfs_dirent *retro_vfs_readdir_nfs(nfs_dir_handle *dh);
/* From the listing of @dir, or where the server listed no details for
 * the entry, from a request. Valid until readdir/close. */
int retro_vfs_dirent_stat_nfs(nfs_dir_handle *dh, const char *dir,
      int64_t *size, int64_t *mtime);
int retro_vfs_closedir_nfs(nfs_dir_handle *dh);

/* Stat / error / lifecycle */
int retro_vfs_stat_nfs(const char *path, int64_t *size, int64_t *mtime);
/* As retro_vfs_quiet_impl(). */
bool retro_vfs_quiet_nfs(const char *path, int waits);

/* As retro_vfs_presence_impl(). */
int retro_vfs_presence_nfs(const char *path);
int retro_vfs_file_error_nfs(libretro_vfs_implementation_file *stream);
void nfs_shutdown(void);

/* What read-ahead served from its windows and what it missed, in KiB,
 * over the files closed since the last call; the counts are then reset.
 * Both are 0 while read-ahead is off. */
void nfs_take_readahead_stats(unsigned *window_kib, unsigned *direct_kib);
bool nfs_probe_connection(void);
const char *nfs_get_last_error(void);

RETRO_END_DECLS

#endif /* VFS_IMPLEMENTATION_NFS_H */
