/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/* Windows stat normalization contracts; native SDK calls are injected. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#if !defined(__cplusplus) \
   && (!defined(__STDC_VERSION__) || __STDC_VERSION__ < 202311L) \
   && !defined(bool)
typedef unsigned char bool;
#define true 1
#define false 0
#endif
#ifndef _WIN32
#define _WIN32 1
#endif
#if PROFILE == 1
#define LEGACY_WIN32
#elif PROFILE == 2 || PROFILE == 3
#define LEGACY_WIN32_RUNTIME
#endif
#if PROFILE == 3
#define _MSC_VER 1200
#endif
#define DWORD mock_dword
#define FILETIME mock_filetime
#define WIN32_FILE_ATTRIBUTE_DATA mock_attributes
#undef _stat64
#undef _stati64
#undef _wstat64
#define _stat64 mock_stat64
#define _stati64 mock_stat64
#define _wstat64 mock_wstat64
#define GetFileAttributesExA mock_attributes_a
#define GetFileAttributesExW mock_attributes_w
#define GetFileExInfoStandard 0
#define FILE_ATTRIBUTE_DIRECTORY 16
#define FILE_ATTRIBUTE_READONLY 1
#define FILE_ATTRIBUTE_REPARSE_POINT 0x400
#define INVALID_HANDLE_VALUE (-1)
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_NOT_READY 21
#define HANDLE int
#define WIN32_FIND_DATA mock_find_data
#define WIN32_FIND_DATAA mock_find_data
#define WIN32_FIND_DATAW mock_find_data
#define FindFirstFile mock_find_a
#define FindFirstFileA mock_find_a
#define FindFirstFileW mock_find_w
#define FindClose mock_find_close
#define GetLastError mock_last_error
#define MultiByteToWideChar mock_to_wide
#define CP_UTF8 65001
#define MAX_PATH 260
#ifndef __int64
#define __int64 int64_t
#endif
#define RETRO_VFS_STAT_IS_VALID 1
#define RETRO_VFS_STAT_IS_DIRECTORY 2
#define RETRO_VFS_STAT_IS_READONLY 4
#define PATH_MAX_LENGTH 2048

typedef uint32_t mock_dword;
typedef struct
{
   mock_dword dwFileAttributes;
   mock_dword dwReserved0;
} mock_find_data;

typedef struct
{
   int64_t seconds;
} mock_filetime;
typedef struct
{
   mock_dword dwFileAttributes;
   mock_filetime ftLastWriteTime;
   mock_dword nFileSizeHigh;
   mock_dword nFileSizeLow;
} mock_attributes;
struct mock_stat64
{
   int64_t st_size;
};
static const char *original, *expected;
static unsigned conversions, releases, attributes, stats, stack_converts;
static int mode, fail_conversion, fail_attributes, fail_stat, dbcs, reparse;
static DWORD find_error, last_error, reparse_tag;
static unsigned finds, closes;

int win32_needs_local_encoding(void)
{
   return mode;
}
int64_t vfs_filetime_to_unix(const FILETIME *time)
{
   return time->seconds;
}
char *utf8_to_local_string_buf_or_alloc(const char *path, char *buf, size_t cap)
{
   char *native;
   size_t suffix;
   assert(path == original);
   conversions++;
   if (fail_conversion)
      return NULL;
   if (!dbcs)
   {
      native = strlen(path) < cap ? buf : (char*)malloc(strlen(path) + 1);
      assert(native);
      strcpy(native, path);
      return native;
   }
   suffix = strlen(path) - 6;
   native = 6 + suffix <= cap ? buf : (char*)malloc(6 + suffix);
   assert(native);
   memcpy(native, "C:\\\203\\", 5);
   memcpy(native + 5, path + 6, suffix + 1);
   return native;
}
/* Into the caller's stack buffer, where the path fits */
int mock_to_wide(unsigned page, mock_dword flags, const char *path, int len,
      wchar_t *buf, int n)
{
   size_t i, length = strlen(path);
   assert(page == CP_UTF8 && !flags && len == -1 && path == original && !dbcs);
   stack_converts++;
   if (fail_conversion || (int)length + 1 > n)
      return 0;
   for (i = 0; i <= length; i++)
      buf[i] = (unsigned char)path[i];
   return (int)length + 1;
}

wchar_t *utf8_to_utf16_string_buf_or_alloc(const char *path, wchar_t *buf, int n)
{
   size_t i, length = strlen(path);
   wchar_t *native;
   assert(path == original && !dbcs);
   if (mock_to_wide(CP_UTF8, 0, path, -1, buf, n))
      return buf;
   conversions++;
   if (fail_conversion)
      return NULL;
   native = (wchar_t*)malloc((length + 1) * sizeof(*native));
   assert(native);
   for (i = 0; i <= length; i++)
      native[i] = (unsigned char)path[i];
   return native;
}
void mock_free(void *memory)
{
   assert(memory);
   releases++;
   last_error = ERROR_NOT_READY;
   free(memory);
}
static void check_wide(const wchar_t *path)
{
   size_t i;
   for (i = 0; expected[i]; i++)
      assert(path[i] == (unsigned char)expected[i]);
   assert(!path[i]);
}
int mock_attributes_a(const char *path, int kind, WIN32_FILE_ATTRIBUTE_DATA *data)
{
   assert(!strcmp(path, expected) && !kind);
   attributes++;
   data->dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY;
   data->ftLastWriteTime.seconds = -123;
   return !fail_attributes;
}
int mock_attributes_w(const wchar_t *path, int kind, WIN32_FILE_ATTRIBUTE_DATA *data)
{
   check_wide(path);
   assert(!kind);
   attributes++;
   data->dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY
         | (reparse ? FILE_ATTRIBUTE_REPARSE_POINT : 0);
   data->ftLastWriteTime.seconds = -123;
   /* 8589934595, the size _wstat64 reports too */
   data->nFileSizeHigh = 2;
   data->nFileSizeLow  = 3;
   return !fail_attributes;
}
int mock_stat64(const char *path, struct mock_stat64 *data)
{
   assert(!strcmp(path, expected));
   stats++;
   data->st_size = (int64_t)8589934595.0;
   return fail_stat ? -1 : 0;
}
int mock_wstat64(const wchar_t *path, struct mock_stat64 *data)
{
   check_wide(path);
   stats++;
   data->st_size = (int64_t)8589934595.0;
   return fail_stat ? -1 : 0;
}
static HANDLE mock_find(mock_find_data *data)
{
   finds++;
   last_error = find_error;
   if (find_error)
      return INVALID_HANDLE_VALUE;
   data->dwFileAttributes = reparse_tag ? FILE_ATTRIBUTE_REPARSE_POINT : 0;
   data->dwReserved0 = reparse_tag;
   return 1;
}
HANDLE mock_find_a(const char *path, mock_find_data *data)
{
   assert(!strcmp(path, expected));
   return mock_find(data);
}
HANDLE mock_find_w(const wchar_t *path, mock_find_data *data)
{
   check_wide(path);
   return mock_find(data);
}
void mock_find_close(HANDLE handle)
{
   assert(handle == 1);
   closes++;
}
DWORD mock_last_error(void)
{
   return last_error;
}

#define free mock_free
#include "win32_stat_fragment.h"
#undef free
static void check(const char *path, const char *native)
{
   int64_t size = 3, mtime = 4;
   int result;
   /* The wide stat converts into a stack buffer, an allocation only
    * for a path too long for it, and has the size from the attributes:
    * _wstat64 only for a reparse point. The ANSI one allocates and
    * stats as before. */
#if PROFILE == 0
   int wide = 1;
#elif PROFILE == 1
   int wide = 0;
#else
   int wide = !mode;
#endif
   int long_name = path && strlen(path) + 1 > MAX_PATH;
   original = path;
   expected = native;
   conversions = releases = attributes = stats = stack_converts = 0;
   result = test_stat(path, &size, &mtime);
   if (!result)
      assert(size == 3 && mtime == 4);
   if (!path || !*path || !*native)
   {
      assert(!result && !conversions && !releases && !attributes && !stats
            && !stack_converts);
      return;
   }
   if (wide)
   {
      assert(stack_converts == 1);
      assert(conversions == (unsigned)(fail_conversion || long_name));
      if (fail_conversion)
      {
         assert(!result && !releases && !attributes && !stats);
         return;
      }
      assert(releases == (unsigned)long_name && attributes == 1);
      if (fail_attributes)
         assert(!result && !stats);
      else if (reparse && fail_stat)
         assert(!result && stats == 1);
      else
         assert(result == 7 && stats == (unsigned)reparse
               && size == (int64_t)8589934595.0 && mtime == -123);
      return;
   }
   assert(conversions == 1 && !stack_converts);
   if (fail_conversion)
      assert(!result && !releases && !attributes && !stats);
   else
   {
      assert(releases == (unsigned)long_name && attributes == 1);
      if (fail_attributes)
         assert(!result && !stats);
      else if (fail_stat)
         assert(!result && stats == 1);
      else
         assert(result == 7 && stats == 1 && size == (int64_t)8589934595.0 && mtime == -123);
   }
}
static void check_link_status(const char *path, DWORD error, DWORD tag,
      int status)
{
   original = expected = path;
   find_error = error;
   reparse_tag = tag;
   finds = closes = 0;
   if (retro_vfs_path_link_status_impl(path) != status)
   {
      fprintf(stderr, "link status: error=%u tag=%u expected=%d\n",
            (unsigned)error, (unsigned)tag, status);
      exit(1);
   }
   assert(finds == (unsigned)!fail_conversion);
   assert(closes == (unsigned)(!fail_conversion && !error));
}

int main(void)
{
   char *long_path = (char*)malloc(PATH_MAX_LENGTH + 2);
   unsigned run;
   assert(long_path);
   memset(long_path, 'x', PATH_MAX_LENGTH); long_path[PATH_MAX_LENGTH] = '\\';
   long_path[PATH_MAX_LENGTH + 1] = 0;
   for (run = 0; run < 2; run++)
   {
      mode = (int)run;
      check("C:\\folder", "C:\\folder");
      check("C:\\folder\\//", "C:\\folder");
      check("C:\\", "C:\\");
      check("c:\\\\\\", "c:\\");
      check("C:/", "C:");
      check("C:\\/", "C:\\");
      check("\\\\server\\share\\", "\\\\server\\share");
      check("C:relative/", "C:relative");
      check("relative//", "relative");
      check(long_path, long_path);
      check(NULL, "");
      check("", "");
      check("///", "");
      fail_conversion = 1;
      check("file/", "file");
      fail_conversion = 0;
      fail_attributes = 1;
      check("file/", "file");
      fail_attributes = 0;
      fail_stat = 1;
      check("file/", "file");
      fail_stat = 0;
      /* A link: the target's size, from _wstat64 */
      reparse = 1;
      check("file/", "file");
      fail_stat = 1;
      check("file/", "file");
      fail_stat = reparse = 0;
      check_link_status("C:\\folder", 0, 0, 0);
      check_link_status("C:\\folder", 0, VFS_REPARSE_TAG_MOUNT_POINT, 1);
      check_link_status("C:\\folder", 0, VFS_REPARSE_TAG_SYMLINK, 1);
      check_link_status("C:\\folder", 0, 0x9000001aUL, 0);
      check_link_status(long_path, ERROR_FILE_NOT_FOUND, 0, 0);
      check_link_status(long_path, ERROR_PATH_NOT_FOUND, 0, 0);
      check_link_status(long_path, ERROR_ACCESS_DENIED, 0, -1);
      check_link_status("C:\\folder", ERROR_NOT_READY, 0, -1);
      fail_conversion = 1;
      check_link_status(long_path, 0, 0, -1);
      fail_conversion = 0;
#if PROFILE != 0
      if (mode || PROFILE == 1)
      {
         dbcs = 1;
         check("C:\\\343\202\275\\//", "C:\\\203\\");
         check("C:\\\343\202\275", "C:\\\203\\");
         dbcs = 0;
      }
#endif
   }
   free(long_path);
   puts("PASS Windows stat conversion ownership, roots, separators, DBCS and failure cleanup");
   return 0;
}
