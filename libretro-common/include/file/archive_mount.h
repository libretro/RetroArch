#ifndef FILE_ARCHIVE_MOUNT_H
#define FILE_ARCHIVE_MOUNT_H
#include <vfs/vfs.h>
#if defined(HAVE_ZIP_ASSETS) && defined(VFS_HAVE_FILE_MAPPING)
#define HAVE_ASSET_MOUNTS
#include <lists/string_list.h>
void file_archive_mount(unsigned slot, const char *root, const char *name);
/* Consumes the malloc'd body on both success and failure. */
bool file_archive_install_take(unsigned slot, const char *root, const char *name,
      uint8_t *data, size_t len, uint32_t source, const char *etag);
bool file_archive_validator(unsigned slot, const char *root, const char *name,
      uint32_t source, char *tag, size_t capacity);
int file_archive_stat(const char *path, int64_t *size);
struct string_list *file_archive_children(const char *path, bool hidden);
void *file_archive_acquire(const char *path, uint8_t **data, uint64_t *size);
void file_archive_release(void *handle);
#endif
#endif
