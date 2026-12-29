/* The SD mount is FAT. No links, and names are case insensitive. */
#include "switch_mtp.h"
#include "switch_mtp_log.h"
#include <encodings/utf.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define PATH_CAP 1024
#define BUCKETS 4096
#define STAGING ".ra-mtp-"

struct entry
{
   char *name;
   uint32_t parent, next;
};
struct sd_store
{
   const char *root;
   int (*stopping)(void);
   struct entry *entries;
   uint32_t count, capacity, heads[BUCKETS];
   char path[PATH_CAP], other[PATH_CAP], tmp[PATH_CAP], backup[PATH_CAP];
   char name[PATH_CAP];
   struct mtp_object info;
   int fd, folder;
   unsigned char buffer[65536];
};

static uint16_t failure(void)
{
   switch (errno)
   {
      case ENOENT:
         return MTP_BAD_HANDLE;
      case ENOSPC:
         return MTP_FULL;
      case EROFS:
         return MTP_READ_ONLY;
      default:
         return MTP_DENIED;
   }
}

static uint32_t bucket(uint32_t parent, const char *name)
{
   uint32_t h = parent;
   while (*name)
      h = h * 33 + tolower((unsigned char)*name++);
   return h % BUCKETS;
}

static void unlink_entry(struct sd_store *sd, uint32_t id)
{
   struct entry *e = &sd->entries[id];
   uint32_t *link = &sd->heads[bucket(e->parent, e->name)];
   while (*link != id)
      link = &sd->entries[*link].next;
   *link = e->next;
   free(e->name);
   e->name = NULL;
}

static void link_entry(struct sd_store *sd, uint32_t id, uint32_t parent,
                       char *name)
{
   struct entry *e = &sd->entries[id];
   uint32_t key = bucket(parent, name);
   e->name = name;
   e->parent = parent;
   e->next = sd->heads[key];
   sd->heads[key] = id;
}

static uint32_t intern(struct sd_store *sd, uint32_t parent, const char *name)
{
   uint32_t id = sd->heads[bucket(parent, name)];
   char *copy;
   for (; id; id = sd->entries[id].next)
      if (sd->entries[id].parent == parent &&
          !strcasecmp(sd->entries[id].name, name))
         return id;
   if (sd->count + 1 >= sd->capacity)
   {
      uint32_t cap = sd->capacity ? sd->capacity * 2 : 256;
      struct entry *p;
      if (cap > 1048576)
         return 0;
      p = (struct entry *)realloc(sd->entries, cap * sizeof(*p));
      if (!p)
         return 0;
      sd->entries = p;
      sd->capacity = cap;
   }
   copy = strdup(name);
   if (!copy)
      return 0;
   id = ++sd->count;
   link_entry(sd, id, parent, copy);
   return id;
}

/* Build from the leaf backwards, without recursion or a path per handle. */
static int resolve(struct sd_store *sd, uint32_t id, char *path,
                   const char *leaf)
{
   size_t pos = PATH_CAP - 1, len;
   path[pos] = 0;
   while (id || leaf)
   {
      const char *part = leaf;
      if (!part)
      {
         if (id > sd->count || !sd->entries[id].name)
            return 0;
         part = sd->entries[id].name;
         id = sd->entries[id].parent;
      }
      leaf = NULL;
      len = strlen(part);
      if (len >= pos)
         return 0;
      pos -= len;
      memcpy(path + pos, part, len);
      path[--pos] = '/';
   }
   if (pos == PATH_CAP - 1)
      path[--pos] = '/';
   len = strlen(sd->root);
   if (len > pos)
      return 0;
   memmove(path + len, path + pos, PATH_CAP - pos);
   memcpy(path, sd->root, len);
   return 1;
}

static int safe_name(const char *s)
{
   size_t n = strlen(s);
   return n && !strpbrk(s, "/\\:*?\"<>|") && s[n - 1] != '.' &&
          s[n - 1] != ' ' && strncasecmp(s, STAGING, sizeof(STAGING) - 1);
}

static int native_name(struct sd_store *sd, const uint16_t *name)
{
   size_t units = 0, bytes;
   while (units < 255 && name[units])
      units++;
   if (units == 255 ||
       !utf16_conv_utf8((uint8_t *)sd->name, &bytes, name, units))
      return 0;
   sd->name[bytes] = 0;
   return safe_name(sd->name);
}

static uint16_t sd_stat(void *ctx, uint32_t id, struct mtp_object *o)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   struct stat st;
   const char *s;
   size_t n;
   uint64_t uid = 5381;
   if (!id || !resolve(sd, id, sd->path, NULL))
      return MTP_BAD_HANDLE;
   if (switch_mtp_log_read(sd->path, &o->size, 0, NULL, 0) > 0)
      o->format = MTP_FILE;
   else
   {
      if (lstat(sd->path, &st))
         return failure();
      if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))
         return MTP_DENIED;
      o->format = S_ISDIR(st.st_mode) ? MTP_FOLDER : MTP_FILE;
      o->size = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;
   }
   s = sd->entries[id].name;
   n = utf8_conv_utf16(o->name, 255, s, strlen(s));
   if (!n || n >= 255)
      return MTP_BAD_NAME;
   o->name[n] = 0;
   if (!native_name(sd, o->name) || strcmp(s, sd->name))
      return MTP_BAD_NAME;
   for (s = sd->path; *s; s++)
      uid = uid * 33 + (unsigned char)*s;
   o->persistent_id = uid;
   o->handle = id;
   o->parent = sd->entries[id].parent;
   return MTP_OK;
}

static uint16_t children(void *ctx, uint32_t parent, mtp_visit_t visit,
                         void *opaque)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   DIR *dir;
   struct dirent *item;
   uint16_t rc = MTP_OK;
   if (!resolve(sd, parent, sd->path, NULL))
      return MTP_BAD_PARENT;
   dir = opendir(sd->path);
   if (!dir)
      return failure();
   /* An open writer can be absent from the SD directory snapshot.
    * Try the live log once at EOF if readdir did not report it. */
   switch_mtp_log_child(sd->path, sd->other, sizeof(sd->other));
   do
   {
      uint32_t id;
      const char *name;
      if (sd->stopping())
      {
         rc = MTP_INCOMPLETE;
         break;
      }
      errno = 0;
      item = readdir(dir);
      if (item)
      {
         name = item->d_name;
         if (!strcasecmp(name, sd->other))
            sd->other[0] = 0;
      }
      else
      {
         if (errno)
            rc = failure();
         if (rc != MTP_OK || !sd->other[0])
            break;
         name = sd->other;
      }
      if (!parent && strcasecmp(name, "retroarch") &&
          strcasecmp(name, "retroarch-log.txt"))
         continue;
      if (!safe_name(name))
         continue;
      id = intern(sd, parent, name);
      if (!id)
      {
         rc = MTP_ERROR;
         break;
      }
      rc = sd_stat(sd, id, &sd->info);
      if (rc == MTP_BAD_HANDLE || rc == MTP_BAD_NAME || rc == MTP_DENIED)
      {
         rc = MTP_OK;
         continue;
      }
      if (rc != MTP_OK)
         break;
      rc = visit(opaque, &sd->info);
      if (rc != MTP_OK)
         break;
   } while (item);
   closedir(dir);
   return rc;
}

static uint16_t list_all(void *ctx, mtp_visit_t visit, void *opaque)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   uint32_t id;
   uint16_t rc = children(sd, 0, visit, opaque);
   for (id = 1; rc == MTP_OK && id <= sd->count; id++)
   {
      if (sd->stopping())
         return MTP_INCOMPLETE;
      if (sd_stat(sd, id, &sd->info) == MTP_OK && sd->info.format == MTP_FOLDER)
         rc = children(sd, id, visit, opaque);
   }
   return rc;
}

static uint16_t space(void *ctx, uint64_t *total, uint64_t *avail)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   struct statvfs v;
   if (!resolve(sd, 0, sd->path, NULL))
      return MTP_ERROR;
   if (statvfs(sd->path, &v))
      return failure();
   *total = (uint64_t)v.f_blocks * v.f_frsize;
   *avail = (uint64_t)v.f_bavail * v.f_frsize;
   return MTP_OK;
}

static uint16_t read_file(void *ctx, uint32_t id, uint64_t offset, void *buf,
                          size_t count)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   int fd;
   uint16_t rc = MTP_OK;
   if (!id || !resolve(sd, id, sd->path, NULL))
      return MTP_BAD_HANDLE;
   {
      int result = switch_mtp_log_read(sd->path, NULL, offset, buf, count);
      if (result)
         return result > 0 ? MTP_OK : MTP_INCOMPLETE;
   }
   fd = open(sd->path, O_RDONLY);
   if (fd < 0)
      return failure();
   if (lseek(fd, (off_t)offset, SEEK_SET) < 0 ||
       read(fd, buf, count) != (ssize_t)count)
      rc = MTP_INCOMPLETE;
   close(fd);
   return rc;
}

static uint16_t create_file(void *ctx, struct mtp_object *o)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   struct stat st;
   uint32_t parent = o->parent;
   if (!parent)
      return MTP_DENIED;
   if (!native_name(sd, o->name) || !resolve(sd, parent, sd->path, sd->name))
      return MTP_BAD_NAME;
   if (!lstat(sd->path, &st))
   {
      if (!S_ISREG(st.st_mode) || o->format == MTP_FOLDER)
         return MTP_DENIED;
   }
   else if (errno != ENOENT)
      return failure();
   o->handle = intern(sd, parent, sd->name);
   if (!o->handle)
      return MTP_ERROR;
   sd->folder = o->format == MTP_FOLDER;
   if (sd->folder)
      return MTP_OK;
   if (!resolve(sd, parent, sd->tmp, STAGING "upload") ||
       !resolve(sd, parent, sd->backup, STAGING "previous"))
      return MTP_BAD_NAME;
   sd->fd = open(sd->tmp, O_WRONLY | O_CREAT | O_EXCL, 0666);
   return sd->fd < 0 ? failure() : MTP_OK;
}

static uint16_t finish(void *ctx, uint32_t id, int commit)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   uint16_t rc = MTP_OK;
   struct stat st;
   if (!resolve(sd, id, sd->path, NULL))
   {
      commit = 0;
      rc     = MTP_BAD_HANDLE;
   }
   if (sd->folder)
      return !commit || !mkdir(sd->path, 0777) ? rc : failure();
   if (close(sd->fd))
      rc = failure();
   sd->fd = -1;
   if (commit && rc == MTP_OK)
   {
      if (!rename(sd->tmp, sd->path))
         return MTP_OK;
      rc = failure();
      /* Some FAT drivers cannot rename over an existing file. Never unlink
       * the original until the complete replacement is in place. */
      if (!lstat(sd->path, &st) && S_ISREG(st.st_mode) &&
          lstat(sd->backup, &st) && errno == ENOENT &&
          !rename(sd->path, sd->backup))
      {
         if (!rename(sd->tmp, sd->path))
         {
            unlink(sd->backup);
            return MTP_OK;
         }
         rc = failure();
         rename(sd->backup, sd->path);
      }
   }
   unlink(sd->tmp);
   return rc;
}

static uint16_t write_file(void *ctx, uint32_t id, uint64_t offset,
                           const void *buf, size_t count)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   (void)id;
   if (sd->stopping())
      return MTP_INCOMPLETE;
   if (lseek(sd->fd, (off_t)offset, SEEK_SET) < 0 ||
       write(sd->fd, buf, count) != (ssize_t)count)
      return failure();
   return MTP_OK;
}

static uint16_t erase(void *ctx, uint32_t id)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   int result;
   uint16_t rc = sd_stat(sd, id, &sd->info);
   if (rc != MTP_OK)
      return rc;
   if (!sd->info.parent)
      return MTP_DENIED;
   result = sd->info.format == MTP_FOLDER ? rmdir(sd->path) : unlink(sd->path);
   if (result)
      return failure();
   unlink_entry(sd, id);
   return MTP_OK;
}

static uint16_t move_entry(struct sd_store *sd, uint32_t id, uint32_t parent,
                           const char *name)
{
   char *copy;
   struct stat st;
   uint32_t p;
   if (!id || !parent || !resolve(sd, id, sd->path, NULL) ||
       !sd->entries[id].parent || !resolve(sd, parent, sd->other, name))
      return MTP_DENIED;
   for (p = parent; p; p = sd->entries[p].parent)
      if (p == id)
         return MTP_BAD_PARENT;
   if (!strcmp(sd->path, sd->other))
      return MTP_OK;
   if (!lstat(sd->other, &st) || errno != ENOENT)
      return MTP_DENIED;
   copy = strdup(name);
   if (!copy)
      return MTP_ERROR;
   if (rename(sd->path, sd->other))
   {
      free(copy);
      return failure();
   }
   unlink_entry(sd, id);
   link_entry(sd, id, parent, copy);
   return MTP_OK;
}

static uint16_t rename_entry(void *ctx, uint32_t id, const uint16_t *name)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   if (!id || id > sd->count || !native_name(sd, name))
      return MTP_BAD_NAME;
   return move_entry(sd, id, sd->entries[id].parent, sd->name);
}

static uint16_t duplicate(struct sd_store *sd, uint32_t id, uint32_t parent,
                          uint32_t *copy)
{
   struct mtp_object *o = &sd->info;
   uint16_t rc = sd_stat(sd, id, o);
   uint64_t offset = 0;
   if (rc != MTP_OK)
      return rc;
   if (o->format != MTP_FILE || !o->parent || !parent)
      return MTP_DENIED;
   if (copy)
   {
      struct stat st;
      if (!resolve(sd, parent, sd->other, sd->entries[id].name) ||
          !lstat(sd->other, &st) || errno != ENOENT)
         return MTP_DENIED;
   }
   o->parent = parent;
   rc = create_file(sd, o);
   if (rc != MTP_OK)
      return rc;
   while (offset < o->size)
   {
      size_t n = sizeof(sd->buffer);
      if (o->size - offset < n)
         n = (size_t)(o->size - offset);
      rc = read_file(sd, id, offset, sd->buffer, n);
      if (rc != MTP_OK)
         break;
      rc = write_file(sd, o->handle, offset, sd->buffer, n);
      if (rc != MTP_OK)
         break;
      offset += n;
   }
   if (rc != MTP_OK)
   {
      finish(sd, o->handle, 0);
      return rc;
   }
   if (!copy)
      return MTP_OK;
   *copy = o->handle;
   return finish(sd, *copy, 1);
}

static uint16_t relocate(void *ctx, uint32_t id, uint32_t parent,
                         uint32_t *copy)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   if (!id || id > sd->count || !sd->entries[id].name)
      return MTP_BAD_HANDLE;
   if (copy)
      return duplicate(sd, id, parent, copy);
   return move_entry(sd, id, parent, sd->entries[id].name);
}

static uint16_t begin_edit(void *ctx, uint32_t id)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   if (!id || id > sd->count)
      return MTP_BAD_HANDLE;
   return duplicate(sd, id, sd->entries[id].parent, NULL);
}

static uint16_t truncate_entry(void *ctx, uint32_t id, uint64_t length)
{
   struct sd_store *sd = (struct sd_store *)ctx;
   (void)id;
   if (length > INT64_MAX)
      return MTP_BAD_PARAMETER;
   return ftruncate(sd->fd, (off_t)length) ? failure() : MTP_OK;
}

int switch_mtp_store_init(struct mtp_store *store, const char *root,
                          int (*stopping)(void))
{
   struct sd_store *sd = (struct sd_store *)calloc(1, sizeof(*sd));
   if (!sd)
      return 0;
   sd->root = root;
   sd->stopping = stopping;
   sd->fd = -1;
   memset(store, 0, sizeof(*store));
   store->userdata = sd;
   store->space = space;
   store->list = list_all;
   store->children = children;
   store->stat = sd_stat;
   store->read = read_file;
   store->create = create_file;
   store->write = write_file;
   store->finish = finish;
   store->erase = erase;
   store->rename_object = rename_entry;
   store->relocate = relocate;
   store->begin_edit = begin_edit;
   store->truncate_object = truncate_entry;
   store->model = "RetroArch Switch 2";
   return 1;
}

void switch_mtp_store_free(struct mtp_store *store)
{
   struct sd_store *sd = (struct sd_store *)store->userdata;
   uint32_t i;
   if (!sd)
      return;
   if (sd->fd >= 0)
   {
      close(sd->fd);
      unlink(sd->tmp);
   }
   for (i = 1; i <= sd->count; i++)
      free(sd->entries[i].name);
   free(sd->entries);
   free(sd);
   store->userdata = NULL;
}
