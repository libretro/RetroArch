/* An in-memory stand-in for the libsmb2 calls network/cloud_sync/smb.c
 * makes: a flat table of files and directories, with switches the test
 * flips to make a write, rename or unlink fail.  Enough of libsmb2's
 * contract to exercise the driver as shipped: negative errno returns,
 * ENOENT from stat on a missing path, rename refusing an existing
 * destination (as SMB2 does without ReplaceIfExists). */

#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

/* Each of these is a request, that fake_link() may leave without an answer:
 * see the end */
#define smb2_stat do_stat
#define smb2_mkdir do_mkdir
#define smb2_rmdir do_rmdir
#define smb2_mkdir_held do_mkdir_held
#define smb2_open do_open
#define smb2_open_read do_open_read
#define smb2_close_later do_close_later
#define smb2_close do_close
#define smb2_ftruncate do_ftruncate
#define smb2_read do_read
#define smb2_write do_write
#define smb2_close_stat do_close_stat
#define smb2_put_end do_put_end
#define smb2_write_wait do_write_wait
#define smb2_unlink do_unlink
#define smb2_rename do_rename
#define smb2_copy do_copy
#define smb2_rename_over do_rename_over
#define smb2_opendir do_opendir
#define smb2_readdir do_readdir
#define smb2_connect_share do_connect_share

int do_stat(struct smb2_context *smb2, const char *path, struct smb2_stat_64 *st);
int do_mkdir(struct smb2_context *smb2, const char *path);
int do_rmdir(struct smb2_context *smb2, const char *path);
struct smb2fh *do_mkdir_held(struct smb2_context *smb2, const char *path, struct smb2_stat_64 *st, int *error);
struct smb2fh *do_open(struct smb2_context *smb2, const char *path, int flags);
struct smb2fh *do_open_read(struct smb2_context *smb2, const char *path, struct smb2_stat_64 *st, const uint8_t **data, size_t *len, int *error);
int do_ftruncate(struct smb2_context *smb2, struct smb2fh *fh, uint64_t length);
int do_read(struct smb2_context *smb2, struct smb2fh *fh, uint8_t *buf, uint32_t count);
int do_write(struct smb2_context *smb2, struct smb2fh *fh, const uint8_t *buf, uint32_t count);
int do_put_end(struct smb2_context *smb2, struct smb2_stat_64 *st);
int do_unlink(struct smb2_context *smb2, const char *path);
int do_rename(struct smb2_context *smb2, const char *oldpath, const char *newpath);
int do_copy(struct smb2_context *smb2, const char *from, const char *to);
int do_rename_over(struct smb2_context *smb2, const char *oldpath, const char *newpath);
struct smb2dir *do_opendir(struct smb2_context *smb2, const char *path);
struct smb2dirent *do_readdir(struct smb2_context *smb2, struct smb2dir *dir);
void do_close_later(struct smb2_context *smb2, struct smb2fh *fh);
int do_close(struct smb2_context *smb2, struct smb2fh *fh);
int do_close_stat(struct smb2_context *smb2, struct smb2fh *fh, struct smb2_stat_64 *st);
int do_write_wait(struct smb2_context *smb2);
int do_connect_share(struct smb2_context *smb2, const char *server, const char *share, const char *user);

#include "fake_smb.h"

fake_smb_t fake_smb;

struct smb2_context { int unused; };
struct smb2fh       { fake_node_t *node; };

static struct smb2_context the_ctx;

bool fake_smb_no_over;
bool fake_smb_no_copy;
bool fake_smb_no_put;
bool fake_smb_plain_locks;

/* Whether there is a directory for @path */
static bool fake_parent_ok(const char *path)
{
   char         buf[512];
   char        *slash;
   fake_node_t *n;
   snprintf(buf, sizeof(buf), "%s", path);
   if (!(slash = strrchr(buf, '/')))
      return true;
   *slash = '\0';
   return (n = fake_smb_find(buf)) && n->dir;
}

static void fake_look(void)
{
   if (fake_smb.gap_of && !fake_smb_find(fake_smb.gap_of))
      fake_smb.gaps++;
}

void fake_smb_reset(void)
{
   int i;
   for (i = 0; i < FAKE_SMB_MAX_NODES; i++)
      free(fake_smb.nodes[i].data);
   memset(&fake_smb, 0, sizeof(fake_smb));
   fake_smb.fail_write_after = -1;
   fake_smb.read_ends_at     = -1;
   fake_smb.clock      = (uint64_t)1700000000u * 1000000000u;
   fake_smb.clock_step = 100;
}

fake_node_t *fake_smb_find(const char *path)
{
   int i;
   for (i = 0; i < FAKE_SMB_MAX_NODES; i++)
      if (fake_smb.nodes[i].used && !strcmp(fake_smb.nodes[i].path, path))
         return &fake_smb.nodes[i];
   return NULL;
}

static fake_node_t *fake_smb_add(const char *path, bool dir)
{
   int i;
   for (i = 0; i < FAKE_SMB_MAX_NODES; i++)
      if (!fake_smb.nodes[i].used)
      {
         fake_node_t *n = &fake_smb.nodes[i];
         memset(n, 0, sizeof(*n));
         n->used = true;
         n->dir  = dir;
         snprintf(n->path, sizeof(n->path), "%s", path);
         return n;
      }
   return NULL;
}

void fake_smb_add_dir(const char *path)
{
   fake_smb_add(path, true);
}

void fake_smb_put(const char *path, const char *text)
{
   fake_node_t *n = fake_smb_find(path);
   if (!n)
      n = fake_smb_add(path, false);
   free(n->data);
   n->len  = strlen(text);
   n->data = (uint8_t*)malloc(n->len + 1);
   memcpy(n->data, text, n->len + 1);
   n->mtime = fake_smb.clock += fake_smb.clock_step;
}

bool fake_smb_is(const char *path, const char *text)
{
   fake_node_t *n = fake_smb_find(path);
   return n && !n->dir && n->len == strlen(text)
       && (!n->len || !memcmp(n->data, text, n->len));
}

struct smb2_context *smb2_init_context(void) { return &the_ctx; }
void smb2_destroy_context(struct smb2_context *smb2) { (void)smb2; }
/* the SMB VFS's wrappers, which the test does not link */
struct smb2_context *smb_ctx_new(void) { return smb2_init_context(); }
void smb_ctx_free(struct smb2_context *ctx) { smb2_destroy_context(ctx); }
int smb2_connect_share(struct smb2_context *smb2, const char *server,
      const char *share, const char *user)
{ (void)smb2; (void)server; (void)share; (void)user; return 0; }
int smb2_disconnect_share(struct smb2_context *smb2) { (void)smb2; return 0; }
void smb2_set_user(struct smb2_context *smb2, const char *user) { (void)smb2; (void)user; }
void smb2_set_password(struct smb2_context *smb2, const char *password) { (void)smb2; (void)password; }
void smb2_set_domain(struct smb2_context *smb2, const char *domain) { (void)smb2; (void)domain; }
void smb2_set_security_mode(struct smb2_context *smb2, uint16_t mode) { (void)smb2; (void)mode; }
void smb2_set_timeout(struct smb2_context *smb2, int seconds) { (void)smb2; (void)seconds; }
void smb2_set_readahead(struct smb2_context *smb2, uint32_t bytes) { (void)smb2; (void)bytes; }
void smb2_set_authentication(struct smb2_context *smb2, int val) { (void)smb2; (void)val; }
const char *smb2_get_error(struct smb2_context *smb2) { (void)smb2; return "fake error"; }
uint32_t smb2_get_max_read_size(struct smb2_context *smb2) { (void)smb2; return 4; }
uint32_t smb2_get_max_write_size(struct smb2_context *smb2) { (void)smb2; return 4; }

struct smb2_context *fake_smb_ctx(void) { return &the_ctx; }

int smb2_stat(struct smb2_context *smb2, const char *path,
      struct smb2_stat_64 *st)
{
   fake_node_t *n = fake_smb_find(path);
   (void)smb2;
   fake_smb.stats++;
   if (fake_smb.fail_stat_of && !strcmp(path, fake_smb.fail_stat_of))
      return -EIO;
   if (fake_smb.fail_stat_after_copy && fake_smb.copies)
      return -EIO;
   if (!n)
      return -ENOENT;
   memset(st, 0, sizeof(*st));
   st->smb2_type = n->dir ? SMB2_TYPE_DIRECTORY : SMB2_TYPE_FILE;
   st->smb2_size = n->len;
   st->smb2_mtime      = n->mtime / 1000000000u;
   st->smb2_mtime_nsec = n->mtime % 1000000000u;
   return 0;
}

int smb2_mkdir(struct smb2_context *smb2, const char *path)
{
   (void)smb2;
   if (strstr(path, "/lock-") || !strncmp(path, "lock-", 5))
   {
      if (fake_smb.no_locks)
         return -EACCES;
      if (fake_smb.lock_goes_after && !--fake_smb.lock_goes_after)
      {
         smb2_rmdir(smb2, path);
         if (fake_smb.lock_leaves)
            fake_smb_put(fake_smb.lock_leaves, "other");
      }
      fake_smb.locks++;
   }
   else
      fake_smb.mkdirs++;
   if (fake_smb_find(path))
      return -EEXIST;
   if (!fake_parent_ok(path))
      return -ENOENT;
   {
      fake_node_t *n = fake_smb_add(path, true);
      if (!n)
         return -ENOSPC;
      n->mtime = fake_smb.clock += fake_smb.clock_step;
   }
   return 0;
}

void fake_smb_dir_now(const char *path)
{
   fake_smb_add_dir(path);
   fake_smb_find(path)->mtime = fake_smb.clock;
}

int smb2_rmdir(struct smb2_context *smb2, const char *path)
{
   fake_node_t *n = fake_smb_find(path);
   (void)smb2;
   if (!n || !n->dir)
      return -ENOENT;
   free(n->data);
   memset(n, 0, sizeof(*n));
   return 0;
}

struct smb2fh *smb2_mkdir_held(struct smb2_context *smb2, const char *path, struct smb2_stat_64 *st, int *error)
{
   struct smb2fh *fh;
   if ((*error = smb2_mkdir(smb2, path)) != 0)
      return NULL;
   fh       = (struct smb2fh*)calloc(1, sizeof(*fh));
   fh->node = fake_smb_find(path);
   fh->node->held = true;
   memset(st, 0, sizeof(*st));
   st->smb2_type       = SMB2_TYPE_DIRECTORY;
   st->smb2_mtime      = fh->node->mtime / 1000000000u;
   st->smb2_mtime_nsec = fh->node->mtime % 1000000000u;
   fake_smb.open_files++;
   return fh;
}

/* A save, not one of the names beside it, is about to change */
static void fake_changes(const char *path)
{
   int  i;
   bool locked = false;
   if (     !fake_smb.want_lock || strstr(path, ".rauploading")
         || strstr(path, ".rareplaced") || !fake_smb_find(path))
      return;
   for (i = 0; i < FAKE_SMB_MAX_NODES; i++)
      if (fake_smb.nodes[i].used && strstr(fake_smb.nodes[i].path, "lock-"))
         locked = true;
   if (!locked)
      fake_smb.unlocked_change = true;
}

struct smb2fh *smb2_open(struct smb2_context *smb2, const char *path, int flags)
{
   fake_node_t   *n = fake_smb_find(path);
   struct smb2fh *fh;
   (void)smb2;

   if (!n)
   {
      if (!(flags & O_CREAT) || !fake_parent_ok(path))
         return NULL;
      if (!(n = fake_smb_add(path, false)))
         return NULL;
   }
   if (n->dir)
      return NULL;
   if (flags & O_TRUNC)
   {
      free(n->data);
      n->data = NULL;
      n->len  = 0;
   }
   if (!(flags & (O_WRONLY | O_CREAT)))
      fake_smb.reads++;
   fh       = (struct smb2fh*)calloc(1, sizeof(*fh));
   fh->node = n;
   n->pos   = 0;
   fake_smb.open_files++;
   return fh;
}

struct smb2fh *smb2_open_read(struct smb2_context *smb2, const char *path,
      struct smb2_stat_64 *st, const uint8_t **data, size_t *len, int *error)
{
   struct smb2fh *fh;
   fake_node_t   *n = fake_smb_find(path);
   *data = NULL;
   *len  = 0;
   if ((*error = smb2_stat(smb2, path, st)) < 0)
      return NULL;
   if (!(fh = smb2_open(smb2, path, O_RDONLY)))
   {
      *error = -EACCES;
      return NULL;
   }
   fake_smb.opens++;
   if (fake_smb.brings >= 0)
   {
      size_t most = fake_smb.brings ? (size_t)fake_smb.brings : 8;
      if (fake_smb.read_ends_at >= 0 && most > (size_t)fake_smb.read_ends_at)
         most = (size_t)fake_smb.read_ends_at;
      *data  = n->data;
      *len   = n->len < most ? n->len : most;
      n->pos = *len;
   }
   return fh;
}

void smb2_close_later(struct smb2_context *smb2, struct smb2fh *fh)
{
   (void)smb2;
   if (fh->node->dir)
      memset(fh->node, 0, sizeof(*fh->node));
   fake_smb.open_files--;
   free(fh);
}

int smb2_close(struct smb2_context *smb2, struct smb2fh *fh)
{
   (void)smb2;
   if (fake_smb.close_drops && fh->node->len)
      fh->node->len--;
   fake_smb.open_files--;
   free(fh);
   return fake_smb.fail_close ? -EIO : 0;
}

int smb2_ftruncate(struct smb2_context *smb2, struct smb2fh *fh,
      uint64_t length)
{
   (void)smb2;
   fake_smb.truncates++;
   if (length < fh->node->len)
      fh->node->len = (size_t)length;
   if (fh->node->pos > fh->node->len)
      fh->node->pos = fh->node->len;
   return 0;
}

int smb2_fsync(struct smb2_context *smb2, struct smb2fh *fh)
{
   (void)smb2; (void)fh;
   return 0;
}

int smb2_read(struct smb2_context *smb2, struct smb2fh *fh,
      uint8_t *buf, uint32_t count)
{
   fake_node_t *n = fh->node;
   size_t left    = n->len - n->pos;
   (void)smb2;
   if (fake_smb.read_ends_at >= 0)
      left = n->pos < (size_t)fake_smb.read_ends_at
         ? (size_t)fake_smb.read_ends_at - n->pos : 0;
   if (count > left)
      count = (uint32_t)left;
   if (count)
      memcpy(buf, n->data + n->pos, count);
   n->pos += count;
   return (int)count;
}

int smb2_write(struct smb2_context *smb2, struct smb2fh *fh,
      const uint8_t *buf, uint32_t count)
{
   fake_node_t *n = fh->node;
   (void)smb2;

   if (fake_smb.short_writes && count > 1)
      count--;

   /* Fail once this many bytes have been written in total. */
   if (fake_smb.fail_write_after >= 0
         && fake_smb.written + count > (size_t)fake_smb.fail_write_after)
      return -EIO;

   if (n->pos + count > n->len)
   {
      n->data = (uint8_t*)realloc(n->data, n->pos + count + 1);
      n->len  = n->pos + count;
   }
   memcpy(n->data + n->pos, buf, count);
   n->pos           += count;
   n->mtime          = fake_smb.clock += fake_smb.clock_step;
   fake_smb.written += count;
   return (int)count;
}

int smb2_close_stat(struct smb2_context *smb2, struct smb2fh *fh,
      struct smb2_stat_64 *st)
{
   fake_node_t *n  = fh->node;
   int          rc = smb2_close(smb2, fh);
   if (rc < 0 || fake_smb_no_put)
      return rc < 0 ? rc : 1;
   st->smb2_type       = SMB2_TYPE_FILE;
   st->smb2_size       = n->len;
   st->smb2_mtime      = n->mtime / 1000000000u;
   st->smb2_mtime_nsec = n->mtime % 1000000000u;
   return 0;
}

static struct
{
   uint8_t data[64];
   char    path[512];
   size_t  len;
} fake_putting;

uint8_t *smb2_put_begin(struct smb2_context *smb2, const char *path, size_t len)
{
   (void)smb2;
   if (fake_smb_no_put || len > sizeof(fake_putting.data))
      return NULL;
   snprintf(fake_putting.path, sizeof(fake_putting.path), "%s", path);
   fake_putting.len = len;
   return fake_putting.data;
}

int smb2_put_end(struct smb2_context *smb2, struct smb2_stat_64 *st)
{
   struct smb2fh *fh;
   int            n = 0, says = fake_smb.put_says;
   fake_smb.puts++;
   fake_smb.put_says = 0;
   if (!fake_parent_ok(fake_putting.path))
      return -ENOENT;
   if (says < 0)
      return says;
   if (!(fh = smb2_open(smb2, fake_putting.path, O_WRONLY | O_CREAT | O_TRUNC)))
      return -EACCES;
   if (fake_putting.len)
      n = smb2_write(smb2, fh, fake_putting.data, (uint32_t)fake_putting.len);
   if (n < 0 || (size_t)n != fake_putting.len)
   {
      smb2_close(smb2, fh);
      return n < 0 ? -1 : -ENOSYS;
   }
   n = smb2_close_stat(smb2, fh, st);
   if (n == 0 && says > 0)
   {
      memset(st, 0xff, sizeof(*st));
      return says;
   }
   return n;
}

int64_t smb2_lseek(struct smb2_context *smb2, struct smb2fh *fh,
      int64_t offset, int whence, uint64_t *current)
{
   (void)smb2;
   if (whence == SEEK_END)
      offset += (int64_t)fh->node->len;
   fh->node->pos = (size_t)offset;
   if (current)
      *current = (uint64_t)offset;
   return offset;
}

static uint8_t fake_ahead[8];
static bool    fake_ahead_failed;

uint8_t *smb2_write_place(struct smb2_context *smb2, struct smb2fh *fh, size_t *len)
{
   (void)smb2; (void)fh;
   if (fake_ahead_failed || (fake_smb.ahead_ends && !--fake_smb.ahead_ends))
      return NULL;
   if (*len > sizeof(fake_ahead))
      *len = sizeof(fake_ahead);
   return fake_ahead;
}

int smb2_write_send(struct smb2_context *smb2, struct smb2fh *fh, size_t len)
{
   size_t at = fh->node->pos;
   fake_smb.aheads++;
   if (fake_smb.ahead_fails && fake_smb.ahead_fails--)
      fake_ahead_failed = true;
   else if (smb2_write(smb2, fh, fake_ahead, (uint32_t)len) != (int)len)
      fake_ahead_failed = true;
   if (fake_ahead_failed)
      fh->node->pos = at + len > fh->node->len ? fh->node->len : at + len;
   memset(fake_ahead, 0xee, sizeof(fake_ahead));
   return 0;
}

int smb2_write_wait(struct smb2_context *smb2)
{
   int rc            = !fake_ahead_failed ? 0 : fake_smb.ahead_lost ? -2 : -1;
   (void)smb2;
   fake_ahead_failed = false;
   return rc;
}

int smb2_unlink(struct smb2_context *smb2, const char *path)
{
   fake_node_t *n = fake_smb_find(path);
   (void)smb2;
   fake_changes(path);
   if (strstr(path, ".rauploading") ? fake_smb.fail_unlink_tmp : fake_smb.fail_unlink)
      return -EACCES;
   if (!n || n->dir)
      return -ENOENT;
   free(n->data);
   memset(n, 0, sizeof(*n));
   return 0;
}

int smb2_rename(struct smb2_context *smb2, const char *oldpath,
      const char *newpath)
{
   fake_node_t *n = fake_smb_find(oldpath);
   (void)smb2;
   fake_smb.renames++;
   fake_changes(oldpath);
   if (fake_smb.fail_rename_number
         && fake_smb.renames == fake_smb.fail_rename_number)
      return -EACCES;
   if (!n)
      return -ENOENT;
   if (fake_smb.race_to && !strcmp(newpath, fake_smb.race_to))
   {
      fake_smb.race_to = NULL;
      fake_smb_put(newpath, "other");
   }
   if (fake_smb.names_taken && fake_smb.names_taken--)
      return -EEXIST;
   if (fake_smb_find(newpath))
      return -EEXIST;
   snprintf(n->path, sizeof(n->path), "%s", newpath);
   fake_look();
   return 0;
}

int smb2_copy(struct smb2_context *smb2, const char *from, const char *to)
{
   fake_node_t *n = fake_smb_find(from);
   fake_node_t *copy;
   (void)smb2;
   fake_smb.copies++;
   if (!n)
      return -ENOENT;
   /* names_taken is the rename's then */
   if (fake_smb_no_copy)
      return -ENOSYS;
   if (fake_smb.names_taken && fake_smb.names_taken--)
      return -EEXIST;
   if (fake_smb_find(to))
      return -EEXIST;
   if (!(copy = fake_smb_add(to, false)))
      return -EIO;
   copy->data = (uint8_t*)malloc(n->len + 1);
   if (n->len)
      memcpy(copy->data, n->data, n->len);
   copy->len   = n->len;
   copy->mtime = n->mtime;
   if (fake_smb.race_copy && !strcmp(from, fake_smb.race_copy))
   {
      fake_smb.race_copy = NULL;
      if (fake_smb.race_gone)
      {
         free(n->data);
         memset(n, 0, sizeof(*n));
      }
      else
         fake_smb_put(from, "other");
   }
   return 0;
}

int smb2_rename_over(struct smb2_context *smb2, const char *oldpath,
      const char *newpath)
{
   fake_node_t *n  = fake_smb_find(oldpath);
   fake_node_t *to = fake_smb_find(newpath);
   (void)smb2;
   if (fake_smb_no_over)
      return -EACCES;
   fake_changes(newpath);
   if (!n)
      return -ENOENT;
   if (to)
   {
      free(to->data);
      memset(to, 0, sizeof(*to));
   }
   fake_smb.overs++;
   snprintf(n->path, sizeof(n->path), "%s", newpath);
   fake_look();
   return 0;
}

struct smb2dir
{
   char              path[512];
   int               at;
   int               cut;
   struct smb2dirent ent;
};

struct smb2dir *smb2_opendir(struct smb2_context *smb2, const char *path)
{
   fake_node_t    *n = *path ? fake_smb_find(path) : NULL;
   struct smb2dir *d;
   (void)smb2;
   fake_smb.opendirs++;
   if (     (*path && (!n || !n->dir))
         || (fake_smb.fail_opendir_of && !strcmp(path, fake_smb.fail_opendir_of))
         || !(d = (struct smb2dir*)calloc(1, sizeof(*d))))
      return NULL;
   snprintf(d->path, sizeof(d->path), "%s%s", path, *path ? "/" : "");
   fake_smb.open_dirs++;
   return d;
}

/* The entries directly in the directory, and its own two */
struct smb2dirent *smb2_readdir(struct smb2_context *smb2, struct smb2dir *dir)
{
   size_t len = strlen(dir->path);
   (void)smb2;
   memset(&dir->ent, 0, sizeof(dir->ent));
   if (dir->at < 2)
   {
      dir->ent.name         = dir->at++ ? ".." : ".";
      dir->ent.st.smb2_type = SMB2_TYPE_DIRECTORY;
      return &dir->ent;
   }
   for (; dir->at - 2 < FAKE_SMB_MAX_NODES; dir->at++)
   {
      fake_node_t *n = &fake_smb.nodes[dir->at - 2];
      if (     n->used && !strncmp(n->path, dir->path, len) && n->path[len]
            && !strchr(n->path + len, '/'))
      {
         dir->ent.name         = n->path + len;
         dir->ent.st.smb2_type = n->dir ? SMB2_TYPE_DIRECTORY : SMB2_TYPE_FILE;
         dir->ent.st.smb2_size = n->len;
         dir->at++;
         return &dir->ent;
      }
   }
   return NULL;
}

void smb2_closedir(struct smb2_context *smb2, struct smb2dir *dir)
{
   (void)smb2;
   fake_smb.open_dirs--;
   free(dir);
}

#undef smb2_stat
#undef smb2_mkdir
#undef smb2_rmdir
#undef smb2_mkdir_held
#undef smb2_open
#undef smb2_open_read
#undef smb2_close_later
#undef smb2_close
#undef smb2_ftruncate
#undef smb2_read
#undef smb2_write
#undef smb2_close_stat
#undef smb2_put_end
#undef smb2_write_wait
#undef smb2_unlink
#undef smb2_rename
#undef smb2_copy
#undef smb2_rename_over
#undef smb2_opendir
#undef smb2_readdir
#undef smb2_connect_share

/* 0: done and answered. 1: done, and the answer is lost along with the
 * connection. -1: there is none, or it goes before this gets there. */
static int fake_link(void)
{
   if (fake_smb.down)
      return -1;
   fake_smb.requests++;
   if (!fake_smb.drop_at || fake_smb.requests != fake_smb.drop_at)
      return 0;
   fake_smb.down = true;
   fake_smb.drops++;
   fake_smb.drop_at  += fake_smb.drop_next;
   fake_smb.drop_next = 0;
   return fake_smb.drop_done ? 1 : -1;
}

/* The server closes what a connection had open: a lock goes */
static void fake_link_ends(void)
{
   int i;
   if (fake_smb.down && !fake_smb_plain_locks)
      for (i = 0; i < FAKE_SMB_MAX_NODES; i++)
         if (fake_smb.nodes[i].held)
            memset(&fake_smb.nodes[i], 0, sizeof(fake_smb.nodes[i]));
}

int smb2_get_fd(struct smb2_context *smb2) { (void)smb2; return fake_smb.down ? -1 : 3; }
uint64_t smb2_get_session(struct smb2_context *smb2) { (void)smb2; return 77 + fake_smb.connects; }
void smb2_set_previous(struct smb2_context *smb2, uint64_t session) { (void)smb2; fake_smb.previous = session; }

static bool fake_cut;
static bool fake_told;
int smb2_was_told(struct smb2_context *smb2) { (void)smb2; return fake_told; }
int smb2_was_cut(struct smb2_context *smb2) { (void)smb2; return fake_cut; }
int smb2_get_nterror(struct smb2_context *smb2) { (void)smb2; return 0; }

int smb2_connect_share(struct smb2_context *smb2, const char *server,
      const char *share, const char *user)
{
   fake_smb.connects++;
   fake_cut = fake_told = false;
   if (fake_smb.cut_connects && fake_smb.cut_connects--)
   {
      fake_cut = true;
      return -1;
   }
   if (fake_smb.silent_connects && fake_smb.silent_connects--)
   {
      cloud_sync_wait(5000);
      return -ETIMEDOUT;
   }
   if (fake_smb.told_connects && fake_smb.told_connects--)
   {
      fake_told = true;
      return -EIO;
   }
   if (fake_smb.refuse_connects && fake_smb.refuse_connects--)
      return -EIO;
   fake_smb.down = false;
   return do_connect_share(smb2, server, share, user);
}

int smb2_stat(struct smb2_context *smb2, const char *path, struct smb2_stat_64 *st)
{
   int     link = fake_link();
   int r    = link < 0 ? -EIO : do_stat(smb2, path, st);
   fake_link_ends();
   if (link)
   {
      return -EIO;
   }
   return r;
}

int smb2_mkdir(struct smb2_context *smb2, const char *path)
{
   int     link = fake_link();
   int r    = link < 0 ? -EIO : do_mkdir(smb2, path);
   fake_link_ends();
   if (link)
   {
      return -EIO;
   }
   return r;
}

int smb2_rmdir(struct smb2_context *smb2, const char *path)
{
   int     link = fake_link();
   int r    = link < 0 ? -EIO : do_rmdir(smb2, path);
   fake_link_ends();
   if (link)
   {
      return -EIO;
   }
   return r;
}

struct smb2fh *smb2_mkdir_held(struct smb2_context *smb2, const char *path, struct smb2_stat_64 *st, int *error)
{
   int     link = fake_link();
   struct smb2fh *r    = link < 0 ? NULL : do_mkdir_held(smb2, path, st, error);
   if (link > 0 && r)
   {
      free(r);
      fake_smb.open_files--;
   }
   fake_link_ends();
   if (link)
   {
      *error = -EIO;
      return NULL;
   }
   return r;
}

struct smb2fh *smb2_open(struct smb2_context *smb2, const char *path, int flags)
{
   int     link = fake_link();
   struct smb2fh *r    = link < 0 ? NULL : do_open(smb2, path, flags);
   if (link > 0 && r)
   {
      free(r);
      fake_smb.open_files--;
   }
   fake_link_ends();
   if (link)
   {
      return NULL;
   }
   return r;
}

struct smb2fh *smb2_open_read(struct smb2_context *smb2, const char *path, struct smb2_stat_64 *st, const uint8_t **data, size_t *len, int *error)
{
   int     link = fake_link();
   struct smb2fh *r    = link < 0 ? NULL : do_open_read(smb2, path, st, data, len, error);
   if (link > 0 && r)
   {
      free(r);
      fake_smb.open_files--;
   }
   fake_link_ends();
   if (link)
   {
      *error = -EIO; *data = NULL; *len = 0;
      return NULL;
   }
   return r;
}

int smb2_ftruncate(struct smb2_context *smb2, struct smb2fh *fh, uint64_t length)
{
   int     link = fake_link();
   int r    = link < 0 ? -EIO : do_ftruncate(smb2, fh, length);
   fake_link_ends();
   if (link)
   {
      return -EIO;
   }
   return r;
}

int smb2_read(struct smb2_context *smb2, struct smb2fh *fh, uint8_t *buf, uint32_t count)
{
   int     link = fake_link();
   int r    = link < 0 ? -EIO : do_read(smb2, fh, buf, count);
   fake_link_ends();
   if (link)
   {
      return -EIO;
   }
   return r;
}

int smb2_write(struct smb2_context *smb2, struct smb2fh *fh, const uint8_t *buf, uint32_t count)
{
   int     link = fake_link();
   int r    = link < 0 ? -EIO : do_write(smb2, fh, buf, count);
   fake_link_ends();
   if (link)
   {
      return -EIO;
   }
   return r;
}

int smb2_put_end(struct smb2_context *smb2, struct smb2_stat_64 *st)
{
   int     link = fake_link();
   int r    = link < 0 ? -1 : do_put_end(smb2, st);
   fake_link_ends();
   if (link)
   {
      return -1;
   }
   return r;
}

int smb2_unlink(struct smb2_context *smb2, const char *path)
{
   int     link = fake_link();
   int r    = link < 0 ? -EIO : do_unlink(smb2, path);
   fake_link_ends();
   if (link)
   {
      return -EIO;
   }
   return r;
}

int smb2_rename(struct smb2_context *smb2, const char *oldpath, const char *newpath)
{
   int     link = fake_link();
   int r    = link < 0 ? -EIO : do_rename(smb2, oldpath, newpath);
   fake_link_ends();
   if (link)
   {
      return -EIO;
   }
   return r;
}

int smb2_copy(struct smb2_context *smb2, const char *from, const char *to)
{
   int     link = fake_link();
   int r    = link < 0 ? -EIO : do_copy(smb2, from, to);
   fake_link_ends();
   if (link)
   {
      return -EIO;
   }
   return r;
}

int smb2_rename_over(struct smb2_context *smb2, const char *oldpath, const char *newpath)
{
   int     link = fake_link();
   int r    = link < 0 ? -EACCES : do_rename_over(smb2, oldpath, newpath);
   fake_link_ends();
   if (link)
   {
      return -EACCES;
   }
   return r;
}

struct smb2dir *smb2_opendir(struct smb2_context *smb2, const char *path)
{
   int     link = fake_link();
   struct smb2dir *r    = link < 0 ? NULL : do_opendir(smb2, path);
   if (link > 0 && r)
   {
      free(r);
      fake_smb.open_dirs--;
   }
   fake_link_ends();
   if (link)
   {
      return NULL;
   }
   return r;
}

struct smb2dirent *smb2_readdir(struct smb2_context *smb2, struct smb2dir *dir)
{
   int     link = fake_link();
   struct smb2dirent *r    = link < 0 ? NULL : do_readdir(smb2, dir);
   if (link || (fake_smb.cuts && dir->at > 3))
   {
      dir->cut = 1;
      r        = NULL;
   }
   fake_link_ends();
   if (link)
   {
      return NULL;
   }
   return r;
}

/* A handle goes with or without a connection */
int smb2_close(struct smb2_context *smb2, struct smb2fh *fh)
{
   int link = fake_link(), r;
   if (link < 0)
   {
      fake_smb.open_files--;
      free(fh);
      r = -EIO;
   }
   else
      r = do_close(smb2, fh);
   fake_link_ends();
   return link ? -EIO : r;
}

int smb2_close_stat(struct smb2_context *smb2, struct smb2fh *fh,
      struct smb2_stat_64 *st)
{
   int link = fake_link(), r;
   if (link < 0)
   {
      fake_smb.open_files--;
      free(fh);
      r = -EIO;
   }
   else
      r = do_close_stat(smb2, fh, st);
   fake_link_ends();
   return link ? -EIO : r;
}

void smb2_close_later(struct smb2_context *smb2, struct smb2fh *fh)
{
   if (fake_link() < 0)
   {
      fake_smb.open_files--;
      free(fh);
   }
   else
      do_close_later(smb2, fh);
   fake_link_ends();
}

int smb2_write_wait(struct smb2_context *smb2)
{
   int link = fake_link();
   int r    = do_write_wait(smb2);
   fake_link_ends();
   return link ? -2 : r;
}

int smb2_dir_ended(struct smb2dir *dir) { return !dir->cut; }
