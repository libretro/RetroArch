/* In-memory stand-in for net_nfs3.c; see fake_nfs.h. */
#include <stdlib.h>
#include <string.h>

#include <net/net_nfs3.h>

/* Each of these is a request, that fake_link() may leave without an answer:
 * see the end */
#define rnfs_open do_open
#define rnfs_open_read do_open_read
#define rnfs_read do_read
#define rnfs_write do_write
#define rnfs_write_wait do_write_wait
#define rnfs_put_end do_put_end
#define rnfs_stat(c, path, st) do_stat(c, path, st)
#define rnfs_unlink do_unlink
#define rnfs_rmdir do_rmdir
#define rnfs_mkdir do_mkdir
#define rnfs_rename do_rename
#define rnfs_link do_link
#define rnfs_opendir do_opendir
#define rnfs_readdir do_readdir
#define rnfs_replace_same do_replace_same
#define rnfs_remove_same do_remove_same
#define rnfs_place_new do_place_new
#define rnfs_close do_close
#define rnfs_close_stat do_close_stat

struct rnfs_file *do_open(struct rnfs_ctx *c, const char *path, int flags);
struct rnfs_file *do_open_read(struct rnfs_ctx *c, const char *path, struct rnfs_stat *st, const uint8_t **data, size_t *len);
int64_t do_read(struct rnfs_ctx *c, struct rnfs_file *f, void *buf, size_t len);
int64_t do_write(struct rnfs_ctx *c, struct rnfs_file *f, const void *buf, size_t len);
int do_write_wait(struct rnfs_ctx *c, struct rnfs_file *f);
int do_put_end(struct rnfs_ctx *c, struct rnfs_stat *st);
int do_stat(struct rnfs_ctx *c, const char *path, struct rnfs_stat *st);
int do_unlink(struct rnfs_ctx *c, const char *path);
int do_rmdir(struct rnfs_ctx *c, const char *path);
int do_mkdir(struct rnfs_ctx *c, const char *path);
int do_rename(struct rnfs_ctx *c, const char *from, const char *to);
int do_link(struct rnfs_ctx *c, const char *from, const char *to);
struct rnfs_dir *do_opendir(struct rnfs_ctx *c, const char *path);
const struct rnfs_dirent *do_readdir(struct rnfs_ctx *c, struct rnfs_dir *d);
int do_replace_same(struct rnfs_ctx *c, const char *from, const char *to, const char *keep, const char *lock, const struct rnfs_stat *was);
int do_remove_same(struct rnfs_ctx *c, const char *path, const char *aside, const char *lock, const struct rnfs_stat *was);
int do_place_new(struct rnfs_ctx *c, const char *from, const char *to);
int do_close(struct rnfs_ctx *c, struct rnfs_file *f);
int do_close_stat(struct rnfs_ctx *c, struct rnfs_file *f, struct rnfs_stat *st);

#include "fake_nfs.h"

#define FAKE_NFS3ERR_IO    5
#define FAKE_NFS3ERR_EXIST 17
#define FAKE_NFS3ERR_ISDIR 21

fake_nfs_t fake_nfs;
uint32_t   fake_nfs_no_links;
int        fake_nfs_no_put;
unsigned   fake_nfs_version = 3;
int        fake_nfs_no_same;

struct rnfs_ctx
{
   uint32_t status;
   char     error[64];
};

struct rnfs_file
{
   fake_node_t *node;
   uint64_t     pos;
};

void fake_nfs_reset(void)
{
   int i;
   for (i = 0; i < FAKE_NFS_MAX_NODES; i++)
      free(fake_nfs.nodes[i].data);
   memset(&fake_nfs, 0, sizeof(fake_nfs));
   fake_nfs.fail_op = -1;
   fake_nfs.clock      = (uint64_t)1700000000u * 1000000000u;
   fake_nfs.clock_step = 1;
}

void fake_nfs_fail(int op, unsigned nth, uint32_t status)
{
   fake_nfs.fail_path[0] = '\0';
   fake_nfs.fail_op     = op;
   fake_nfs.fail_nth    = nth;
   fake_nfs.fail_status = status;
}

void fake_nfs_reset_fail(void)
{
   fake_nfs.fail_op      = -1;
   fake_nfs.fail_path[0] = '\0';
}

void fake_nfs_fail_path(int op, const char *path, uint32_t status)
{
   fake_nfs.fail_op     = op;
   fake_nfs.fail_nth    = 0;
   fake_nfs.fail_status = status;
   strcpy(fake_nfs.fail_path, path);
}

static const char *fake_norm(const char *path)
{
   while (*path == '/')
      path++;
   return path;
}

fake_node_t *fake_nfs_find(const char *path)
{
   int i;
   path = fake_norm(path);
   for (i = 0; i < FAKE_NFS_MAX_NODES; i++)
      if (fake_nfs.nodes[i].used && !strcmp(fake_nfs.nodes[i].path, path))
         return &fake_nfs.nodes[i];
   return NULL;
}

unsigned fake_nfs_count(void)
{
   unsigned n = 0;
   int      i;
   for (i = 0; i < FAKE_NFS_MAX_NODES; i++)
      if (fake_nfs.nodes[i].used)
         n++;
   return n;
}

static fake_node_t *fake_new(const char *path, int dir)
{
   int i;
   path = fake_norm(path);
   if (strlen(path) >= sizeof(fake_nfs.nodes[0].path))
      return NULL;
   for (i = 0; i < FAKE_NFS_MAX_NODES; i++)
      if (!fake_nfs.nodes[i].used)
      {
         fake_node_t *n = &fake_nfs.nodes[i];
         memset(n, 0, sizeof(*n));
         n->used = 1;
         n->dir  = dir;
         n->file = ++fake_nfs.files;
         strcpy(n->path, path);
         return n;
      }
   return NULL;
}

/* the directory @path sits in exists (the export root always does) */
static int fake_parent_ok(const char *path)
{
   char         buf[sizeof(fake_nfs.nodes[0].path)];
   char        *slash;
   fake_node_t *p;
   strcpy(buf, fake_norm(path));
   if (!(slash = strrchr(buf, '/')))
      return 1;
   *slash = '\0';
   return (p = fake_nfs_find(buf)) && p->dir;
}

fake_node_t *fake_nfs_put(const char *path, const char *text)
{
   fake_node_t *n = fake_nfs_find(path);
   if (!n)
      n = fake_new(path, 0);
   free(n->data);
   n->size = strlen(text);
   n->data = (uint8_t*)malloc(n->size + 1);
   memcpy(n->data, text, n->size + 1);
   n->mtime = fake_nfs.clock += fake_nfs.clock_step;
   return n;
}

fake_node_t *fake_nfs_mkdir_node(const char *path)
{
   fake_node_t *n = fake_nfs_find(path);
   return n ? n : fake_new(path, 1);
}

static int fake_locked(void)
{
   int i;
   for (i = 0; i < FAKE_NFS_MAX_NODES; i++)
      if (fake_nfs.nodes[i].used && strstr(fake_nfs.nodes[i].path, "lock-"))
         return 1;
   return 0;
}

/* A save, not one of the names beside it, is about to change */
static void fake_changes(const char *path)
{
   if (     fake_nfs.want_lock && !strstr(path, ".rauploading")
         && fake_nfs_find(path) && !fake_locked())
      fake_nfs.unlocked_change = 1;
}

static void fake_look(void)
{
   if (fake_nfs.gap_of && !fake_nfs_find(fake_nfs.gap_of))
      fake_nfs.gaps++;
}

static void fake_drop(fake_node_t *n)
{
   free(n->data);
   memset(n, 0, sizeof(*n));
}

/* Counts the call; true when it is the one set to fail. */
static int fake_fails(struct rnfs_ctx *c, int op, const char *path)
{
   fake_nfs.calls[op]++;
   c->status = RNFS_STATUS_NONE;
   if (fake_nfs.fail_op == op && (fake_nfs.fail_path[0]
            ? path && !strcmp(fake_norm(path), fake_nfs.fail_path)
            : fake_nfs.calls[op] == fake_nfs.fail_nth
               /* one that fails is written again, and that is to fail too */
               || (op == FAKE_OP_WRITE && fake_nfs.calls[op] > fake_nfs.fail_nth)))
   {
      c->status = fake_nfs.fail_status;
      strcpy(c->error, "injected failure");
      return 1;
   }
   return 0;
}

static int fake_answer(struct rnfs_ctx *c, uint32_t status)
{
   c->status = status;
   if (status)
      strcpy(c->error, "server refused");
   return status ? -1 : 0;
}

struct rnfs_ctx *rnfs_new(void) { return (struct rnfs_ctx*)calloc(1, sizeof(struct rnfs_ctx)); }
void rnfs_free(struct rnfs_ctx *c) { free(c); }
void rnfs_set_timeout(struct rnfs_ctx *c, unsigned seconds) { (void)c; (void)seconds; }
void rnfs_set_version(struct rnfs_ctx *c, unsigned version) { (void)c; (void)version; }
unsigned rnfs_get_version(const struct rnfs_ctx *c) { (void)c; return fake_nfs_version; }
void rnfs_set_readahead(struct rnfs_ctx *c, uint32_t bytes) { (void)c; (void)bytes; }
void rnfs_set_ports(struct rnfs_ctx *c, uint16_t a, uint16_t b) { (void)c; (void)a; (void)b; }
const char *rnfs_get_error(const struct rnfs_ctx *c) { return c->error; }
uint32_t rnfs_get_status(const struct rnfs_ctx *c) { return c->status; }

int rnfs_connect(struct rnfs_ctx *c, const char *server, const char *export_path)
{
   (void)server; (void)export_path;
   fake_nfs.connects++;
   if (fake_nfs.cut_connects && fake_nfs.cut_connects--)
   {
      fake_nfs.unanswered++;
      return -1;
   }
   c->status = RNFS_STATUS_NONE;
   if (fake_nfs.silent_connects && fake_nfs.silent_connects--)
   {
      cloud_sync_wait(5000);
      return -1;
   }
   if (fake_nfs.refuse_connects && fake_nfs.refuse_connects--)
      return -1;
   return fake_answer(c, 0);
}

struct rnfs_file *rnfs_open(struct rnfs_ctx *c, const char *path, int flags)
{
   fake_node_t      *n;
   struct rnfs_file *f;
   if (fake_fails(c, FAKE_OP_OPEN, path))
      return NULL;
   n = fake_nfs_find(path);
   if (n && n->dir)
   {
      fake_answer(c, FAKE_NFS3ERR_ISDIR);
      return NULL;
   }
   if (!n)
   {
      if (!(flags & RNFS_O_CREAT) || !fake_parent_ok(path))
      {
         fake_answer(c, RNFS_STATUS_NOENT);
         return NULL;
      }
      if (!(n = fake_new(path, 0)))
      {
         fake_answer(c, FAKE_NFS3ERR_IO);
         return NULL;
      }
   }
   if (flags & (RNFS_O_TRUNC | RNFS_O_WRONLY | RNFS_O_RDWR))
   {
      int i;
      for (i = 0; i < FAKE_NFS_MAX_NODES; i++)
         if (     fake_nfs.nodes[i].used && &fake_nfs.nodes[i] != n
               && fake_nfs.nodes[i].file == n->file)
            fake_nfs.wrote_linked++;
   }
   if (flags & RNFS_O_TRUNC)
   {
      free(n->data);
      n->data = NULL;
      n->size = 0;
   }
   f       = (struct rnfs_file*)calloc(1, sizeof(*f));
   f->node = n;
   fake_nfs.open_files++;
   fake_answer(c, 0);
   return f;
}

static void fake_stat(struct rnfs_stat *st, const fake_node_t *n);
struct rnfs_file *rnfs_open_read(struct rnfs_ctx *c, const char *path,
      struct rnfs_stat *st, const uint8_t **data, size_t *len)
{
   struct rnfs_file *f = rnfs_open(c, path, RNFS_O_RDONLY);
   fake_nfs.gets++;
   *data = NULL;
   *len  = 0;
   if (!f)
      return NULL;
   fake_stat(st, f->node);
   if (fake_nfs.brings >= 0)
   {
      size_t most = fake_nfs.brings ? (size_t)fake_nfs.brings : 8;
      *data  = f->node->data;
      *len   = f->node->size < most ? f->node->size : most;
      f->pos = *len;
   }
   return f;
}

int64_t rnfs_read(struct rnfs_ctx *c, struct rnfs_file *f, void *buf, size_t len)
{
   size_t left;
   if (fake_fails(c, FAKE_OP_READ, f->node->path))
      return -1;
   left = f->pos < f->node->size ? (size_t)(f->node->size - f->pos) : 0;
   if (len > left)
      len = left;
   if (len)
      memcpy(buf, f->node->data + f->pos, len);
   f->pos += len;
   fake_answer(c, 0);
   return (int64_t)len;
}

int64_t rnfs_write(struct rnfs_ctx *c, struct rnfs_file *f, const void *buf, size_t len)
{
   fake_node_t *n = f->node;
   if (fake_fails(c, FAKE_OP_WRITE, f->node->path))
      return -1;
   if (f->pos + len > n->size)
   {
      n->data = (uint8_t*)realloc(n->data, (size_t)(f->pos + len));
      n->size = (size_t)(f->pos + len);
   }
   memcpy(n->data + f->pos, buf, len);
   fake_nfs.written += len;
   f->pos += len;
   n->mtime = fake_nfs.clock += fake_nfs.clock_step;
   fake_answer(c, 0);
   return (int64_t)len;
}

int rnfs_ftruncate(struct rnfs_ctx *c, struct rnfs_file *f, uint64_t size)
{
   if (size < f->node->size)
      f->node->size = (size_t)size;
   fake_answer(c, 0);
   return 0;
}

int64_t rnfs_seek(struct rnfs_ctx *c, struct rnfs_file *f, int64_t off, int whence)
{
   (void)c; (void)whence;
   f->pos = (uint64_t)off;
   return off;
}

static uint8_t fake_ahead[1000];
static int     fake_ahead_failed;

uint8_t *rnfs_write_place(struct rnfs_ctx *c, struct rnfs_file *f, size_t *len)
{
   (void)c; (void)f;
   if (fake_ahead_failed || (fake_nfs.ahead_ends && !--fake_nfs.ahead_ends))
      return NULL;
   if (*len > sizeof(fake_ahead))
      *len = sizeof(fake_ahead);
   return fake_ahead;
}

int rnfs_write_send(struct rnfs_ctx *c, struct rnfs_file *f, size_t len)
{
   uint64_t at = f->pos;
   fake_nfs.aheads++;
   if (fake_nfs.ahead_fails && fake_nfs.ahead_fails--)
      fake_ahead_failed = 1;
   else if (rnfs_write(c, f, fake_ahead, len) != (int64_t)len)
      fake_ahead_failed = 1;
   f->pos = at + len;
   memset(fake_ahead, 0xee, sizeof(fake_ahead));
   return 0;
}

int rnfs_write_wait(struct rnfs_ctx *c, struct rnfs_file *f)
{
   int rc            = fake_ahead_failed ? -1 : 0;
   (void)c; (void)f;
   fake_ahead_failed = 0;
   return rc;
}

int rnfs_close(struct rnfs_ctx *c, struct rnfs_file *f)
{
   int failed = fake_fails(c, FAKE_OP_CLOSE, f->node->path);
   if (fake_nfs.close_drops && f->node->size)
      f->node->size--;
   fake_nfs.open_files--;
   free(f);
   return failed ? -1 : fake_answer(c, 0);
}

static void fake_stat(struct rnfs_stat *st, const fake_node_t *n)
{
   st->size       = n->size;
   st->mtime      = n->mtime / 1000000000u;
   st->mtime_nsec = (uint32_t)(n->mtime % 1000000000u);
   st->is_dir     = n->dir;
}

int rnfs_close_stat(struct rnfs_ctx *c, struct rnfs_file *f, struct rnfs_stat *st)
{
   fake_node_t *n = f->node;
   if (rnfs_close(c, f) != 0)
      return -1;
   memset(st, 0xff, sizeof(*st));
   if (fake_nfs_no_put)
      return 1;
   fake_stat(st, n);
   return 0;
}

static struct
{
   uint8_t data[64];
   char    path[PATH_MAX_LENGTH + 64];
   size_t  len;
} fake_putting;

uint8_t *rnfs_put_begin(struct rnfs_ctx *c, const char *path, size_t len)
{
   (void)c;
   if (fake_nfs_no_put || len > sizeof(fake_putting.data)
         || strlen(path) >= sizeof(fake_putting.path))
      return NULL;
   strcpy(fake_putting.path, path);
   fake_putting.len = len;
   return fake_putting.data;
}

int rnfs_put_end(struct rnfs_ctx *c, struct rnfs_stat *st)
{
   int               says = fake_nfs.put_says;
   struct rnfs_file *f;
   fake_nfs.puts++;
   fake_nfs.put_says = 0;
   if (says)
   {
      c->status = 0;
      return says;
   }
   if (!(f = rnfs_open(c, fake_putting.path, RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC)))
      return -1;
   if (fake_putting.len && rnfs_write(c, f, fake_putting.data, fake_putting.len) < 0)
   {
      uint32_t status = c->status;
      fake_nfs.open_files--;
      free(f);
      c->status = status;
      return -1;
   }
   return rnfs_close_stat(c, f, st);
}

int rnfs_stat(struct rnfs_ctx *c, const char *path, struct rnfs_stat *st)
{
   fake_node_t *n;
   if (fake_fails(c, FAKE_OP_STAT, path))
      return -1;
   if (!*fake_norm(path))
   {
      st->size = 0; st->mtime = 0; st->mtime_nsec = 0; st->is_dir = 1;
      return fake_answer(c, 0);
   }
   if (!(n = fake_nfs_find(path)))
      return fake_answer(c, RNFS_STATUS_NOENT);
   fake_stat(st, n);
   return fake_answer(c, 0);
}

int rnfs_unlink(struct rnfs_ctx *c, const char *path)
{
   fake_node_t *n;
   fake_changes(path);
   if (fake_fails(c, FAKE_OP_UNLINK, path))
      return -1;
   if (!(n = fake_nfs_find(path)))
      return fake_answer(c, RNFS_STATUS_NOENT);
   fake_drop(n);
   fake_look();
   return fake_answer(c, 0);
}

void fake_nfs_dir_now(const char *path)
{
   fake_nfs_mkdir_node(path)->mtime = fake_nfs.clock;
}

int rnfs_rmdir(struct rnfs_ctx *c, const char *path)
{
   fake_node_t *n = fake_nfs_find(path);
   if (!n || !n->dir)
      return fake_answer(c, RNFS_STATUS_NOENT);
   fake_drop(n);
   return fake_answer(c, 0);
}

/* 0 when another has it, 1 when made */
static int fake_lock(struct rnfs_ctx *c, const char *path)
{
   if (fake_nfs.no_locks)
   {
      fake_answer(c, 13);
      return -1;
   }
   if (fake_nfs.lock_goes_after && !--fake_nfs.lock_goes_after)
   {
      rnfs_rmdir(c, path);
      if (fake_nfs.lock_leaves)
         fake_nfs_put(fake_nfs.lock_leaves, "other");
   }
   fake_nfs.locks++;
   if (fake_nfs_find(path))
   {
      fake_answer(c, RNFS_STATUS_EXIST);
      return 0;
   }
   fake_nfs.clock += fake_nfs.clock_step;
   fake_nfs_dir_now(path);
   fake_answer(c, 0);
   return 1;
}

static int fake_same(struct rnfs_ctx *c, const char *from, const char *to,
      const char *keep, const char *lock, const struct rnfs_stat *was)
{
   struct rnfs_stat st;
   uint32_t         status;
   int              rc = 0;
   if (fake_nfs_version != 4 || fake_nfs_no_same)
      return 1;
   fake_nfs.sames++;
   switch (fake_lock(c, lock))
   {
      case -1:
         return 1;
      case 0:
         c->status = RNFS_STATUS_LOCKED;
         return -1;
   }
   if (fake_nfs.race_to && !strcmp(fake_norm(to), fake_nfs.race_to))
      fake_nfs_put(to, "other");
   if (rnfs_stat(c, to, &st) != 0)
      rc = -1;
   else if (st.size != was->size || st.mtime != was->mtime || st.mtime_nsec != was->mtime_nsec)
   {
      c->status = RNFS_STATUS_NOT_SAME;
      rc        = -1;
   }
   else if (from)
   {
      if (keep && rnfs_link(c, to, keep) != 0)
         rc = c->status == RNFS_STATUS_EXIST || c->status == RNFS_STATUS_NONE ? -1 : 1;
      else if (rnfs_rename(c, from, to) != 0)
      {
         status    = c->status;
         if (keep && status != RNFS_STATUS_NONE)
            fake_drop(fake_nfs_find(keep));
         c->status = status;
         rc        = -1;
      }
   }
   else if ((keep ? rnfs_rename(c, to, keep) : rnfs_unlink(c, to)) != 0)
      rc = -1;
   status    = c->status;
   rnfs_rmdir(c, lock);
   c->status = status;
   return rc;
}

int rnfs_replace_same(struct rnfs_ctx *c, const char *from, const char *to,
      const char *keep, const char *lock, const struct rnfs_stat *was)
{ return fake_same(c, from, to, keep, lock, was); }

int rnfs_remove_same(struct rnfs_ctx *c, const char *path,
      const char *aside, const char *lock, const struct rnfs_stat *was)
{ return fake_same(c, NULL, path, aside, lock, was); }

int rnfs_mkdir(struct rnfs_ctx *c, const char *path)
{
   if (strstr(path, "/lock-"))
      return fake_lock(c, path) == 1 ? 0 : -1;
   if (fake_fails(c, FAKE_OP_MKDIR, path))
      return -1;
   if (fake_nfs.mkdir_race)
   {
      fake_nfs_mkdir_node(path);
      return fake_answer(c, FAKE_NFS3ERR_EXIST);
   }
   if (fake_nfs_find(path))
      return fake_answer(c, FAKE_NFS3ERR_EXIST);
   if (!fake_parent_ok(path))
      return fake_answer(c, RNFS_STATUS_NOENT);
   {
      fake_node_t *n = fake_new(path, 1);
      if (n)
         n->mtime = fake_nfs.clock += fake_nfs.clock_step;
      return fake_answer(c, n ? 0 : FAKE_NFS3ERR_IO);
   }
}

/* replaces an existing @to in one step, as RENAME does */
int rnfs_rename(struct rnfs_ctx *c, const char *from, const char *to)
{
   fake_node_t *src, *dst;
   fake_changes(from);
   fake_changes(to);
   if (fake_fails(c, FAKE_OP_RENAME, from))
      return -1;
   if (!(src = fake_nfs_find(from)) || !fake_parent_ok(to))
      return fake_answer(c, RNFS_STATUS_NOENT);
   if (strlen(fake_norm(to)) >= sizeof(src->path))
      return fake_answer(c, FAKE_NFS3ERR_IO);
   if ((dst = fake_nfs_find(to)) && dst != src)
      fake_drop(dst);
   strcpy(src->path, fake_norm(to));
   fake_look();
   return fake_answer(c, 0);
}

/* never replaces, as LINK does not */
int rnfs_link(struct rnfs_ctx *c, const char *from, const char *to)
{
   fake_node_t *src, *dst;
   if (fake_fails(c, FAKE_OP_LINK, to))
      return -1;
   if (fake_nfs_no_links)
      return fake_answer(c, fake_nfs_no_links);
   if (fake_nfs.race_to && !strcmp(fake_norm(to), fake_nfs.race_to))
      fake_nfs_put(to, "other");
   if (!(src = fake_nfs_find(from)) || !fake_parent_ok(to))
      return fake_answer(c, RNFS_STATUS_NOENT);
   if (fake_nfs_find(to))
      return fake_answer(c, RNFS_STATUS_EXIST);
   if (strlen(fake_norm(to)) >= sizeof(src->path) || !(dst = fake_new(to, 0)))
      return fake_answer(c, FAKE_NFS3ERR_IO);
   dst->file  = src->file;
   dst->mtime = src->mtime;
   dst->size  = src->size;
   dst->data  = (uint8_t*)malloc(src->size + 1);
   if (src->size)
      memcpy(dst->data, src->data, src->size);
   fake_look();
   return fake_answer(c, 0);
}

struct rnfs_dir
{
   char               path[PATH_MAX_LENGTH + 64];
   int                at;
   int                cut;
   struct rnfs_dirent ent;
};

struct rnfs_dir *rnfs_opendir(struct rnfs_ctx *c, const char *path)
{
   fake_node_t     *n = fake_nfs_find(path);
   struct rnfs_dir *d;
   path = fake_norm(path);
   if (fake_nfs.fail_opendir_of && !strcmp(path, fake_nfs.fail_opendir_of))
   {
      c->status = FAKE_NFS3ERR_IO;
      return NULL;
   }
   if (*path && (!n || !n->dir))
   {
      fake_answer(c, RNFS_STATUS_NOENT);
      return NULL;
   }
   if (!(d = (struct rnfs_dir*)calloc(1, sizeof(*d))))
      return NULL;
   strcpy(d->path, path);
   if (*path)
      strcat(d->path, "/");
   fake_nfs.open_dirs++;
   fake_answer(c, 0);
   return d;
}

/* The entries directly in the directory, and its own two */
const struct rnfs_dirent *rnfs_readdir(struct rnfs_ctx *c, struct rnfs_dir *d)
{
   size_t len = strlen(d->path);
   (void)c;
   memset(&d->ent, 0, sizeof(d->ent));
   if (d->at < 2)
   {
      strcpy(d->ent.name, d->at++ ? ".." : ".");
      d->ent.st.is_dir = 1;
      return &d->ent;
   }
   for (; d->at - 2 < FAKE_NFS_MAX_NODES; d->at++)
   {
      fake_node_t *n = &fake_nfs.nodes[d->at - 2];
      if (     n->used && !strncmp(n->path, d->path, len) && n->path[len]
            && !strchr(n->path + len, '/') && strlen(n->path + len) < sizeof(d->ent.name))
      {
         strcpy(d->ent.name, n->path + len);
         d->ent.st.is_dir = n->dir;
         d->ent.st.size   = n->size;
         d->at++;
         return &d->ent;
      }
   }
   return NULL;
}

void rnfs_closedir(struct rnfs_ctx *c, struct rnfs_dir *d)
{
   (void)c;
   fake_nfs.open_dirs--;
   free(d);
}

#undef rnfs_open
/* rnfs_link() and rnfs_unlink() in one request, over NFSv4 */
int rnfs_place_new(struct rnfs_ctx *c, const char *from, const char *to)
{
   if (fake_nfs_version != 4 || fake_nfs_no_same)
      return 1;
   fake_nfs.places++;
   if (rnfs_link(c, from, to) != 0)
      return c->status == RNFS_STATUS_EXIST || c->status == RNFS_STATUS_NONE ? -1 : 1;
   if (rnfs_unlink(c, from) == 0)
      return 0;
   c->status = 0;
   return 2;
}

#undef rnfs_open_read
#undef rnfs_read
#undef rnfs_write
#undef rnfs_write_wait
#undef rnfs_put_end
#undef rnfs_stat
#undef rnfs_unlink
#undef rnfs_rmdir
#undef rnfs_mkdir
#undef rnfs_rename
#undef rnfs_link
#undef rnfs_opendir
#undef rnfs_readdir
#undef rnfs_replace_same
#undef rnfs_remove_same
#undef rnfs_place_new
#undef rnfs_close
#undef rnfs_close_stat

/* 0: done and answered. 1: done, and the answer is lost. -1: it does not get
 * there. The next one has another connection, if one is to be had. */
static int fake_link(struct rnfs_ctx *c)
{
   int lost = 0;
   if (fake_nfs.away && fake_nfs.drops)
   {
      fake_nfs.away--;
      lost = -1;
   }
   else if (++fake_nfs.requests == fake_nfs.drop_at)
   {
      fake_nfs.drops++;
      lost = fake_nfs.drop_done ? 1 : -1;
   }
   if (lost < 0)
      c->status = RNFS_STATUS_NONE;
   return lost;
}

static void fake_unanswered(struct rnfs_ctx *c)
{
   c->status = RNFS_STATUS_NONE;
   strcpy(c->error, "no answer");
   fake_nfs.unanswered++;
}

unsigned rnfs_get_unanswered(const struct rnfs_ctx *c) { (void)c; return fake_nfs.unanswered; }
int rnfs_dir_ended(const struct rnfs_dir *d) { return !d->cut; }

struct rnfs_file *rnfs_open(struct rnfs_ctx *c, const char *path, int flags)
{
   int     link = fake_link(c);
   struct rnfs_file *r    = link < 0 ? NULL : do_open(c, path, flags);
   if (link > 0 && r)
   {
      free(r);
      fake_nfs.open_files--;
   }
   if (link)
   {
      fake_unanswered(c);
      return NULL;
   }
   return r;
}

struct rnfs_file *rnfs_open_read(struct rnfs_ctx *c, const char *path, struct rnfs_stat *st, const uint8_t **data, size_t *len)
{
   int     link = fake_link(c);
   struct rnfs_file *r    = link < 0 ? NULL : do_open_read(c, path, st, data, len);
   if (link > 0 && r)
   {
      free(r);
      fake_nfs.open_files--;
   }
   if (link)
   {
      fake_unanswered(c);
      return NULL;
   }
   return r;
}

int64_t rnfs_read(struct rnfs_ctx *c, struct rnfs_file *f, void *buf, size_t len)
{
   int     link = fake_link(c);
   int64_t r    = link < 0 ? -1 : do_read(c, f, buf, len);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int64_t rnfs_write(struct rnfs_ctx *c, struct rnfs_file *f, const void *buf, size_t len)
{
   int     link = fake_link(c);
   int64_t r    = link < 0 ? -1 : do_write(c, f, buf, len);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int rnfs_write_wait(struct rnfs_ctx *c, struct rnfs_file *f)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_write_wait(c, f);
   if (link < 0)
      do_write_wait(c, f);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int rnfs_put_end(struct rnfs_ctx *c, struct rnfs_stat *st)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_put_end(c, st);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int rnfs_stat(struct rnfs_ctx *c, const char *path, struct rnfs_stat *st)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_stat(c, path, st);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int rnfs_unlink(struct rnfs_ctx *c, const char *path)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_unlink(c, path);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int rnfs_rmdir(struct rnfs_ctx *c, const char *path)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_rmdir(c, path);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int rnfs_mkdir(struct rnfs_ctx *c, const char *path)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_mkdir(c, path);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int rnfs_rename(struct rnfs_ctx *c, const char *from, const char *to)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_rename(c, from, to);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int rnfs_link(struct rnfs_ctx *c, const char *from, const char *to)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_link(c, from, to);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

struct rnfs_dir *rnfs_opendir(struct rnfs_ctx *c, const char *path)
{
   int     link = fake_link(c);
   struct rnfs_dir *r    = link < 0 ? NULL : do_opendir(c, path);
   if (link > 0 && r)
   {
      free(r);
      fake_nfs.open_dirs--;
   }
   if (link)
   {
      fake_unanswered(c);
      return NULL;
   }
   return r;
}

const struct rnfs_dirent *rnfs_readdir(struct rnfs_ctx *c, struct rnfs_dir *d)
{
   int     link = fake_link(c);
   const struct rnfs_dirent *r    = link < 0 ? NULL : do_readdir(c, d);
   if (link || (fake_nfs.cuts && d->at > 3))
   {
      d->cut = 1;
      r      = NULL;
   }
   if (link)
   {
      fake_unanswered(c);
      return NULL;
   }
   return r;
}

int rnfs_replace_same(struct rnfs_ctx *c, const char *from, const char *to, const char *keep, const char *lock, const struct rnfs_stat *was)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_replace_same(c, from, to, keep, lock, was);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int rnfs_remove_same(struct rnfs_ctx *c, const char *path, const char *aside, const char *lock, const struct rnfs_stat *was)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_remove_same(c, path, aside, lock, was);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

int rnfs_place_new(struct rnfs_ctx *c, const char *from, const char *to)
{
   int     link = fake_link(c);
   int r    = link < 0 ? -1 : do_place_new(c, from, to);
   if (link)
   {
      fake_unanswered(c);
      return -1;
   }
   return r;
}

/* A handle goes with or without an answer */
int rnfs_close(struct rnfs_ctx *c, struct rnfs_file *f)
{
   int link = fake_link(c);
   int r    = do_close(c, f);
   if (link)
      fake_unanswered(c);
   return link ? -1 : r;
}

int rnfs_close_stat(struct rnfs_ctx *c, struct rnfs_file *f, struct rnfs_stat *st)
{
   int link = fake_link(c);
   int r    = do_close_stat(c, f, st);
   if (link)
      fake_unanswered(c);
   return link ? -1 : r;
}
