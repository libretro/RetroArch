/* Read-only portable device backend. Paths use UTF-8 display names. */
#ifndef LIBRETRO_VFS_MTP_H
#define LIBRETRO_VFS_MTP_H

#if defined(HAVE_MTP_WIN32) && defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__) \
      && !defined(LEGACY_WIN32) && !defined(HAVE_WIN9X) && !defined(_WIN32_WINDOWS)
#if !defined(_WIN32_WINNT) || !defined(WINVER)
#include <windows.h>
#endif
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0501 && (!defined(WINVER) || WINVER >= 0x0501)
#define VFS_HAVE_MTP
#endif
#endif

#ifdef VFS_HAVE_MTP
#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS

struct vfs_mtp_dir;
struct vfs_mtp_file;

struct vfs_mtp_dir *vfs_mtp_opendir(const char *path, bool hidden);
bool vfs_mtp_next(struct vfs_mtp_dir *dir);
bool vfs_mtp_dir_error(struct vfs_mtp_dir *dir);
const char *vfs_mtp_name(struct vfs_mtp_dir *dir);
bool vfs_mtp_is_dir(struct vfs_mtp_dir *dir);
void vfs_mtp_closedir(struct vfs_mtp_dir *dir);
int vfs_mtp_stat(const char *path, int64_t *size);
struct vfs_mtp_file *vfs_mtp_open(const char *path, int64_t *size);
int64_t vfs_mtp_read(struct vfs_mtp_file *file, void *data, uint64_t len);
int64_t vfs_mtp_seek(struct vfs_mtp_file *file, int64_t offset, int origin);
int64_t vfs_mtp_tell(struct vfs_mtp_file *file);
int vfs_mtp_error(struct vfs_mtp_file *file);
void vfs_mtp_close(struct vfs_mtp_file *file);
#ifdef HAVE_MTP_WIN32
bool vfs_mtp_available(void);
char *vfs_mtp_shell_folder(void *handle);
bool vfs_mtp_shell_path(char *out, size_t capacity, const char *path);
#endif
RETRO_END_DECLS
#endif
#endif
