#ifndef FILE_ARCHIVE_MOUNT_H
#define FILE_ARCHIVE_MOUNT_H
#include <vfs/vfs.h>
#if defined(HAVE_ZIP_ASSETS) && defined(VFS_HAVE_FILE_MAPPING)
#define HAVE_ASSET_MOUNTS

#define FILE_ARCHIVE_MAX_RANGES 16
typedef struct
{
   size_t start, end; /* half-open */
} file_archive_range_t;

typedef struct
{
   uint8_t *bytes;
   size_t length;
   unsigned count;
   file_archive_range_t ranges[FILE_ARCHIVE_MAX_RANGES];
} file_archive_plan_t;

size_t file_archive_tail_size(unsigned slot);
/* On success fill every returned range before reading or installing
 * plan->bytes. The plan owns the output independently of tail. */
bool file_archive_plan(unsigned slot, const uint8_t *tail, size_t len,
      size_t total, file_archive_plan_t *plan);
bool file_archive_valid_tag(const char *s);
void file_archive_mount(unsigned slot, const char *root, const char *name);
bool file_archive_mounted(unsigned slot);
/* Consumes the malloc'd body on both success and failure. */
bool file_archive_install_take(unsigned slot, const char *root, const char *name,
      uint8_t *data, size_t len, uint32_t source, const char *etag);
bool file_archive_validator(unsigned slot, const char *root, const char *name,
      uint32_t source, char *tag, size_t capacity);
int file_archive_stat(const char *path, int64_t *size);
bool file_archive_only_dir(const char *path);
/* Owned snapshot: each entry is a type byte (1 file, 2 directory)
 * and a NUL-terminated name. A zero type ends the sequence. */
char *file_archive_child_names(const char *path, bool hidden);
/* Return true if visit ran. The read-only bytes stay pinned until the
 * callback returns, even if it replaces or unmounts the archive. */
bool file_archive_visit(const char *path,
      void (*visit)(const uint8_t *data, size_t size, void *ud), void *ud);
/* A batch pins the current mount generations. Begin before dispatch,
 * share read-only among visitors, and end after all callbacks return.
 * Like file_archive_visit, this bypasses loose-file lookup. */
typedef struct
{
   struct file_archive_layer *layers[2];
} file_archive_batch_t;

void file_archive_batch_begin(file_archive_batch_t *batch);
void file_archive_batch_end(file_archive_batch_t *batch);
bool file_archive_batch_visit(const file_archive_batch_t *batch,
      const char *path,
      void (*visit)(const uint8_t *data, size_t size, void *ud), void *ud);
/* On success the handle pins read-only data, possibly shared between
 * concurrent readers, until file_archive_release(). */
void *file_archive_acquire(const char *path, uint8_t **data, uint64_t *size);
void file_archive_release(void *handle);
#endif
#endif
