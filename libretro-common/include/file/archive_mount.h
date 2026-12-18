#ifndef FILE_ARCHIVE_MOUNT_H
#define FILE_ARCHIVE_MOUNT_H
#include <vfs/vfs.h>
#if defined(HAVE_ZIP_ASSETS) && defined(VFS_HAVE_FILE_MAPPING)
#define HAVE_ASSET_MOUNTS
#include <lists/string_list.h>
void file_archive_mount(unsigned slot, const char *root, const char *name);
bool file_archive_install(unsigned slot, const char *root, const char *name,
      const uint8_t *data, size_t len);
int file_archive_stat(const char *path, int64_t *size);
struct string_list *file_archive_children(const char *path, bool hidden);
void *file_archive_acquire(const char *path, uint8_t **data, uint64_t *size);
void file_archive_release(void *handle);
#endif
#endif
