/* The app container's file calls, as the desktop calls they stand for:
 * mingw-w64 has neither the header nor the import library. */
#ifndef UWP_SIM_FILEAPIFROMAPP_H
#define UWP_SIM_FILEAPIFROMAPP_H

#include <windows.h>

#define GetFileAttributesExFromAppW GetFileAttributesExW
#define CreateDirectoryFromAppW     CreateDirectoryW
#define RemoveDirectoryFromAppW     RemoveDirectoryW
#define DeleteFileFromAppW          DeleteFileW
#define MoveFileFromAppW            MoveFileW
#define FindFirstFileExFromAppW     FindFirstFileExW
#define CreateFileFromAppW          CreateFileW
#define CreateFile2FromAppW(path, access, share, disposition, params) \
   CreateFileW(path, access, share, NULL, disposition, 0, NULL)

#endif
