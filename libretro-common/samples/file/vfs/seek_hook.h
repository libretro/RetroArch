/* Force-included into vfs_seek_inplace_test's private copy of
 * vfs_implementation.o. The system header comes first, so its
 * prototypes keep the real names; every seek the unit makes after that
 * is counted by the test. */

#ifndef _VFS_SEEK_HOOK_H
#define _VFS_SEEK_HOOK_H

#include <stdio.h>
#include <stdint.h>

int vfs_seek_inplace_seek(FILE *fp, int64_t offset, int whence);

#undef fseek
#undef fseeko
#undef _fseeki64
#define fseek(fp, offset, whence)     vfs_seek_inplace_seek(fp, offset, whence)
#define fseeko(fp, offset, whence)    vfs_seek_inplace_seek(fp, offset, whence)
#define _fseeki64(fp, offset, whence) vfs_seek_inplace_seek(fp, offset, whence)

#endif
