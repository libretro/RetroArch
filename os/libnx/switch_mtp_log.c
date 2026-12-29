/* Horizon can refuse a second open, even for stat, while a file is
 * open for writing. Share one FsFile with the MTP worker. Its reads
 * use explicit offsets and never move the writer's cursor. */
#include <switch.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>
#include "switch_mtp_log.h"

struct switch_log
{
   FsFile file;
   s64 position;
   char path[FS_MAX_PATH];
};

static int switch_log_write(void *opaque, const char *data,
      _READ_WRITE_BUFSIZE_TYPE count)
{
   struct switch_log *log = (struct switch_log*)opaque;
   if (R_FAILED(fsFileWrite(&log->file, log->position, data, count,
               FsWriteOption_Flush)))
      return -1;
   log->position += count;
   return (int)count;
}

static int switch_log_close(void *opaque)
{
   struct switch_log *log = (struct switch_log*)opaque;
   fsFileClose(&log->file);
   free(log);
   return 0;
}

FILE *switch_mtp_log_open(const char *path, int append, void **cookie)
{
   FILE *fp;
   FsFileSystem *fs;
   struct switch_log *log = (struct switch_log*)calloc(1, sizeof(*log));
   if (!log)
      return NULL;
   if (fsdevTranslatePath(path, &fs, log->path) < 0 ||
       fs != fsdevGetDeviceFileSystem("sdmc") || !fs)
   {
      free(log);
      return NULL;
   }

   /* Creating an existing file leaves it intact. Only truncate after
    * acquiring the read/write handle. */
   fsFsCreateFile(fs, log->path, 0, 0);
   if (R_FAILED(fsFsOpenFile(fs, log->path, FsOpenMode_Read |
               FsOpenMode_Write | FsOpenMode_Append, &log->file)))
   {
      free(log);
      return NULL;
   }
   if (R_FAILED(append ? fsFileGetSize(&log->file, &log->position)
                       : fsFileSetSize(&log->file, 0)))
   {
      switch_log_close(log);
      return NULL;
   }
   fp = funopen(log, NULL, switch_log_write, NULL, switch_log_close);
   if (!fp)
   {
      switch_log_close(log);
      return NULL;
   }
   *cookie = log;
   return fp;
}

/* Only the immediate child of this directory can be added to its listing.
 * The root allowlist still applies to the returned name. */
void switch_mtp_log_find(void *cookie, const char *dir, char *name,
      size_t capacity)
{
   const struct switch_log *log = (const struct switch_log*)cookie;
   const char *leaf;
   size_t len;
   if (!log || strncasecmp(dir, "sdmc:", 5))
      return;
   dir += 5;
   len = strlen(dir);
   if (len && dir[len - 1] == '/')
      len--;
   if (strncasecmp(dir, log->path, len) || log->path[len] != '/')
      return;
   leaf = log->path + len + 1;
   if (!strchr(leaf, '/') && strlen(leaf) < capacity)
      memcpy(name, leaf, strlen(leaf) + 1);
}

int switch_mtp_log_access(void *cookie, const char *path, uint64_t *size,
      uint64_t offset, void *data, size_t count)
{
   struct switch_log *log = (struct switch_log*)cookie;
   u64 bytes;
   if (!log || strncasecmp(path, "sdmc:", 5) ||
       strcasecmp(log->path, path + 5))
      return 0;
   if (size)
   {
      s64 length;
      if (R_FAILED(fsFileGetSize(&log->file, &length)))
         return -1;
      *size = (uint64_t)length;
      return 1;
   }
   if (offset > INT64_MAX || R_FAILED(fsFileRead(&log->file, (s64)offset,
               data, count, FsReadOption_None, &bytes)) || bytes != count)
      return -1;
   return 1;
}
