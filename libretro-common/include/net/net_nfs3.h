/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (net_nfs3.h).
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

#ifndef _LIBRETRO_NET_NFS3_H
#define _LIBRETRO_NET_NFS3_H

#include <stdint.h>
#include <stddef.h>
#include <boolean.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* NFSv3 client (RFC 1813) over ONC RPC on TCP with AUTH_UNIX: the
 * portmapper for the MOUNT and NFS ports unless given, MOUNT v3 for the
 * root handle, then LOOKUP / GETATTR / ACCESS / READ / WRITE / CREATE /
 * SETATTR / REMOVE / MKDIR / RENAME / READDIRPLUS. One server, one
 * export per context; calls are synchronous and bounded by the context
 * timeout. Paths are '/'-separated relative to the export. No Kerberos,
 * no NFSv4. */

struct rnfs_ctx;
struct rnfs_file;
struct rnfs_dir;

#define RNFS_O_RDONLY 0x0
#define RNFS_O_WRONLY 0x1
#define RNFS_O_RDWR   0x2
#define RNFS_O_CREAT  0x40
#define RNFS_O_TRUNC  0x200

struct rnfs_stat
{
   uint64_t size;
   uint64_t mtime;
   uint32_t mtime_nsec;
   int      is_dir;
};

struct rnfs_dirent
{
   struct rnfs_stat st;
   char name[256];
};

struct rnfs_ctx *rnfs_new(void);
void rnfs_free(struct rnfs_ctx *c);

/* Seconds for connect and each call; 0 restores the default of 10. */
void rnfs_set_timeout(struct rnfs_ctx *c, unsigned seconds);
/* AUTH_UNIX identity; defaults to the process's own on POSIX, 1000
 * elsewhere. */
void rnfs_set_identity(struct rnfs_ctx *c, uint32_t uid, uint32_t gid);
/* 3 (the default) or 4: NFSv4.0 needs no portmapper or MOUNT protocol,
 * the export is its pseudo-filesystem path (as the server names it,
 * e.g. "/export"), and the default port is 2049. */
void rnfs_set_version(struct rnfs_ctx *c, unsigned version);
unsigned rnfs_get_version(const struct rnfs_ctx *c);

/**
 * rnfs_set_readahead:
 * @bytes    : window per open file; 0 turns read-ahead off
 *
 * Reads smaller than the window are served from a window fetched with
 * pipelined READs, so a run of small sequential reads costs one round
 * trip per window instead of one per read. Defaults to 1 MiB; the
 * window is allocated on the first small read of each file and freed
 * with it.
 **/
void rnfs_set_readahead(struct rnfs_ctx *c, uint32_t bytes);
/* Explicit ports; 0 (the default) asks the portmapper. */
void rnfs_set_ports(struct rnfs_ctx *c, uint16_t nfs_port, uint16_t mount_port);

/**
 * rnfs_connect:
 * @export_path       : As the server exports it, e.g. "/export/roms".
 *
 * Returns: 0 on success, -1 with rnfs_get_error() set.
 **/
int rnfs_connect(struct rnfs_ctx *c, const char *server, const char *export_path);
void rnfs_disconnect(struct rnfs_ctx *c);

struct rnfs_file *rnfs_open(struct rnfs_ctx *c, const char *path, int flags);
int64_t rnfs_read(struct rnfs_ctx *c, struct rnfs_file *f, void *buf, size_t len);
int64_t rnfs_write(struct rnfs_ctx *c, struct rnfs_file *f, const void *buf, size_t len);
/**
 * rnfs_write_place:
 * @len     : how much there is to write; how much of it goes there
 *
 * Writing without a buffer and without waiting for each answer. Returns
 * where in the next request its content is to go, for the caller to fill;
 * rnfs_write_send() then sends @len octets of it to where @f is, and moves
 * that on. Several are under way together. rnfs_write_wait() says what came
 * of all since the last one, 0 or -1, and so does closing the file: nothing
 * but these may be asked of @c before. NULL when this is not to be had, or
 * one has failed: rnfs_write_wait(), and rnfs_write() from the start.
 **/
uint8_t *rnfs_write_place(struct rnfs_ctx *c, struct rnfs_file *f, size_t *len);
int rnfs_write_send(struct rnfs_ctx *c, struct rnfs_file *f, size_t len);
int rnfs_write_wait(struct rnfs_ctx *c, struct rnfs_file *f);
int64_t rnfs_seek(struct rnfs_ctx *c, struct rnfs_file *f, int64_t off, int whence);
int64_t rnfs_tell(const struct rnfs_file *f);
int rnfs_ftruncate(struct rnfs_ctx *c, struct rnfs_file *f, uint64_t size);
int rnfs_close(struct rnfs_ctx *c, struct rnfs_file *f);
/* And says what the file is then, for no request more: 0, or 1 when it is
 * closed and the server did not say. */
int rnfs_close_stat(struct rnfs_ctx *c, struct rnfs_file *f,
      struct rnfs_stat *st);
/**
 * rnfs_open_read:
 *
 * Opens the file at @path to read it, with its size and date in @st. Over
 * NFSv4 the first of its content comes along: *@len octets at *@data,
 * which are the connection's and good until the next call on it, other
 * than an rnfs_close() of this file. They are the whole of a small one. An
 * rnfs_read() goes on after them.
 **/
struct rnfs_file *rnfs_open_read(struct rnfs_ctx *c, const char *path,
      struct rnfs_stat *st, const uint8_t **data, size_t *len);
/**
 * rnfs_dup:
 * @f       : a file opened to be read
 *
 * The same file once more, from its start, to be read over any connection
 * to its export. No request is made: its name may be another file's by
 * now. Closed on its own. NULL when out of memory, or when @f is open to
 * be written over NFSv4.
 **/
struct rnfs_file *rnfs_dup(const struct rnfs_file *f);
/**
 * rnfs_put_begin:
 * @path    : the file, made or replaced
 * @len     : its size, up to RNFS_PUT_MAX
 *
 * Writes a whole file with one request, over NFSv4.1 and later. Returns
 * where its content is to go, @len octets of the request itself, for the
 * caller to fill before rnfs_put_end() sends it: nothing else may be asked
 * of @c between the two. It may be left at that, too. NULL when the file
 * is too large for it, or the server or its version does not do this.
 *
 * rnfs_put_end() returns 0 with @st what the file is then; 1 when it is to
 * be written with rnfs_open() and the others; or -1.
 **/
#define RNFS_PUT_MAX (64 * 1024)
uint8_t *rnfs_put_begin(struct rnfs_ctx *c, const char *path, size_t len);
int rnfs_put_end(struct rnfs_ctx *c, struct rnfs_stat *st);

int rnfs_stat(struct rnfs_ctx *c, const char *path, struct rnfs_stat *st);
int rnfs_unlink(struct rnfs_ctx *c, const char *path);
int rnfs_mkdir(struct rnfs_ctx *c, const char *path);
/* Replaces a file at @to, in one step. */
int rnfs_rename(struct rnfs_ctx *c, const char *from, const char *to);
/* Gives the file at @from the name @to as well (a hard link). Never
 * replaces: RNFS_STATUS_EXIST when the name is taken. Not every server
 * or file system can. */
int rnfs_link(struct rnfs_ctx *c, const char *from, const char *to);
int rnfs_rmdir(struct rnfs_ctx *c, const char *path);
/* As rnfs_rename() of @from to @to, but only if the file at @to is still
 * @was, by its size and date: the server looks right before it does it, in
 * the same request (NFSv4). With @keep the old one is given that name
 * first, as rnfs_link() does. There is a directory at @lock meanwhile, for
 * others who make one of that name to find it taken. All in one directory.
 *
 * rnfs_remove_same() removes the file at @path likewise, or with @aside
 * renames it to that.
 *
 * Returns: 0; -1, with a status of RNFS_STATUS_NOT_SAME when it is another,
 * RNFS_STATUS_NOENT when there is none, RNFS_STATUS_EXIST when @keep is
 * taken and RNFS_STATUS_LOCKED when @lock is; or 1 when this server or its version does not do this. */
int rnfs_replace_same(struct rnfs_ctx *c, const char *from, const char *to,
      const char *keep, const char *lock, const struct rnfs_stat *was);
int rnfs_remove_same(struct rnfs_ctx *c, const char *path,
      const char *aside, const char *lock, const struct rnfs_stat *was);
/* As rnfs_rename() of @from to @to in the same directory, but never
 * replaces a file: rnfs_link() and rnfs_unlink() in one request (NFSv4).
 * Returns: 0; 2 when @from could not be removed, and the file has both
 * names; -1, with a status of RNFS_STATUS_EXIST when @to is taken; or 1
 * when it is to be done with those two, nothing having been done. */
int rnfs_place_new(struct rnfs_ctx *c, const char *from, const char *to);

struct rnfs_dir *rnfs_opendir(struct rnfs_ctx *c, const char *path);
const struct rnfs_dirent *rnfs_readdir(struct rnfs_ctx *c, struct rnfs_dir *d);
/* Whether rnfs_readdir() came to the end, once it has returned NULL; if
 * not, there may be more. */
int rnfs_dir_ended(const struct rnfs_dir *d);
void rnfs_closedir(struct rnfs_ctx *c, struct rnfs_dir *d);

/* NULL procedure round trip. */
int rnfs_ping(struct rnfs_ctx *c);
const char *rnfs_get_error(const struct rnfs_ctx *c);

/* Remote calls this connection has made, for tests that count round
 * trips. */
uint32_t rnfs_get_call_count(const struct rnfs_ctx *c);

/* For NFSv4: the minor version in use - the newest of 2, 1 and 0 the
 * server speaks, chosen when connecting. */
unsigned rnfs_get_minor_version(const struct rnfs_ctx *c);

/* Octets of replies received, and whether reads go as NFSv4.2
 * READ_PLUS (holes sent as their extent): for tests. */
uint64_t rnfs_get_rx_bytes(const struct rnfs_ctx *c);
int rnfs_get_read_plus(const struct rnfs_ctx *c);
/* The status the server gave the last request a call sent (nfsstat3,
 * or nfsstat4 for NFSv4), for callers that map them. A call that got
 * no answer - no connection, a timeout, a path the client refused
 * before sending - leaves RNFS_STATUS_NONE, so an earlier answer never
 * stands in for it. RNFS_STATUS_NOENT is NFS3ERR_NOENT and
 * NFS4ERR_NOENT alike, and so is RNFS_STATUS_EXIST. */
#define RNFS_STATUS_NOENT 2
#define RNFS_STATUS_EXIST 17
#define RNFS_STATUS_LOCKED 10012
#define RNFS_STATUS_NOT_SAME 10027
#define RNFS_STATUS_NONE  ((uint32_t)0xFFFFFFFFUL)
uint32_t rnfs_get_status(const struct rnfs_ctx *c);
/* How many times so far a request got no answer, or the server could not be
 * connected to again: whether that was so in between two looks. */
unsigned rnfs_get_unanswered(const struct rnfs_ctx *c);
int rnfs_get_fd(const struct rnfs_ctx *c);
/* The last dial or call had no answer in time. */
int rnfs_timed_out(const struct rnfs_ctx *c);
/* While it waits, @c asks @cancelled whether to give the call up, which
 * then fails. NULL: it waits out its timeout. */
void rnfs_set_cancel(struct rnfs_ctx *c, bool (*cancelled)(void *),
      void *userdata);
/* The directories known so far are looked up again when next needed, as
 * another computer may have moved them. */
void rnfs_forget_dirs(struct rnfs_ctx *c);
/* Around a create, presence check, rename or delete, on and off again:
 * they are forgotten as well, and one whose lookup had no answer in time
 * is not looked up again over a new connection. */
void rnfs_set_change(struct rnfs_ctx *c, int on);
/* The export as rnfs_connect() was given it. */
const char *rnfs_get_export(const struct rnfs_ctx *c);

RETRO_END_DECLS

#endif
