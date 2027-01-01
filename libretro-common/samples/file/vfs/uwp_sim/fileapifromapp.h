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
#define CreateFile2FromAppW         uwp_sim_create_file2

static HANDLE uwp_sim_create_file2(const wchar_t *path, DWORD access,
      DWORD share, DWORD disposition,
      const CREATEFILE2_EXTENDED_PARAMETERS *params)
{
   return CreateFileW(path, access, share, NULL, disposition,
         params ? params->dwFileFlags : 0, NULL);
}

#endif
