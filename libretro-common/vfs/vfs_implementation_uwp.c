/* Copyright  (C) 2018-2020 The RetroArch team
*
* ---------------------------------------------------------------------------------------
* The following license statement only applies to this file (vfs_implementation_uwp.c).
* ---------------------------------------------------------------------------------------
*
* Permission is hereby granted, free of charge,
* to any person obtaining a copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation the rights to
* use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
* and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
* INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
* WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
* OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include <fileapifromapp.h>
#include <aclapi.h>
#include <sddl.h>

#ifdef RARCH_INTERNAL
#ifndef VFS_FRONTEND
#define VFS_FRONTEND
#endif
#endif

#include <vfs/vfs.h>
#include <vfs/vfs_implementation.h>
#include <vfs/vfs_implementation_file.h>
#include <libretro.h>
#include <encodings/utf.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <file/file_path.h>
#include <retro_environment.h>

#ifdef HAVE_SMBCLIENT
#include "vfs_implementation_smb.h"
#endif
#ifdef HAVE_NFSCLIENT
#include "vfs_implementation_nfs.h"
#endif

/* A symbolic link or junction, by its reparse tag; another reparse
 * point (a cloud placeholder) is the file itself. */
#define UWP_REPARSE_TAG_SYMLINK     0xA000000CUL
#define UWP_REPARSE_TAG_MOUNT_POINT 0xA0000003UL
#define UWP_FIND_DATA_IS_LINK(fd) \
   (   ((fd)->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) \
    && (   (unsigned long)(fd)->dwReserved0 == UWP_REPARSE_TAG_SYMLINK \
        || (unsigned long)(fd)->dwReserved0 == UWP_REPARSE_TAG_MOUNT_POINT))

/* FILETIME is 100 ns ticks since 1601-01-01; Unix time is seconds
 * since 1970-01-01.  Kept in uint64_t so the offset is never a
 * signed-overflow site.  Same helpers as vfs_implementation.c. */
#define UWP_FILETIME_EPOCH_DIFF  ((uint64_t)116444736000000000ULL)
#define UWP_FILETIME_TICKS_PER_S ((uint64_t)10000000ULL)

/* Same sizing as the C backend: 128 KiB is as fast as 1 MiB and small
 * files get only what they need. */
#define UWP_COPY_BUF_MAX      (128 * 1024)
#define UWP_COPY_BUF_MIN      (16 * 1024)
#define UWP_COPY_DEFAULT_STEP ((int64_t)4 * 1024 * 1024)

#define UWP_IS_SEPARATOR(c) ((c) == L'\\' || (c) == L'/')

/* Releases what uwp_wide_path() returned for the buffer it was given. */
#define UWP_WIDE_PATH_FREE(wide, local) \
   if ((wide) != (local)) \
      free(wide)

/* copy: begin / step / close.  A resumable state machine the caller
 * advances; no thread, no lock in here.  Both ends go through this
 * backend's own file I/O; a step moves at most the requested bytes,
 * lent by the source where it can, else through a transfer buffer made
 * at the first that is not. */
struct retro_vfs_copy_handle
{
    char     *dst;       /* behind the handle */
    int64_t   total;
    int64_t   done;
    libretro_vfs_implementation_file *in;
    libretro_vfs_implementation_file *out;
    char     *buf;
    size_t    buf_len;
    int       status;
};

#ifdef VFS_FRONTEND
struct retro_vfs_dir_handle
#else
struct libretro_vfs_implementation_dir
#endif
{
    char* orig_path;     /* behind the handle */
    HANDLE directory;
#ifdef HAVE_SMBCLIENT
    smb_dir_handle* smb_handle;
#endif
#ifdef HAVE_NFSCLIENT
    nfs_dir_handle* nfs_handle;
#endif
    WIN32_FIND_DATAW entry;
    /* A UTF-16 filename needs at most three UTF-8 bytes per code unit. */
    char name_utf8[3 * (MAX_PATH - 1) + 1];
#ifdef HAVE_SMBCLIENT
    bool smb_is_dir;
#endif
    bool next;
    bool read_error;
    bool name_valid;   /* name_utf8 is the current entry's name */
};

#ifdef HAVE_SMBCLIENT
static bool uwp_path_is_smb(const char *path)
{
   return path && !strncmp(path, "smb://", 6);
}
#endif

#ifdef HAVE_NFSCLIENT
static bool uwp_path_is_nfs(const char *path)
{
   return path && !strncmp(path, "nfs://", 6) && path[6];
}
#endif

#if defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT)
static bool uwp_path_is_share(const char *path)
{
#ifdef HAVE_SMBCLIENT
   if (uwp_path_is_smb(path))
      return true;
#endif
#ifdef HAVE_NFSCLIENT
   if (uwp_path_is_nfs(path))
      return true;
#endif
   return false;
}

/* Creates the directory @dir of a share and those missing above it.
 * @dir is cut and restored on the way. A share that does not answer is
 * asked once. */
static bool uwp_share_make_dirs(char *dir)
{
   int there = retro_vfs_presence_impl(dir);
   if (!there)
   {
      char *sep = find_last_slash(dir);
      if (sep)
      {
         char saved = *sep;
         bool ok;
         *sep = '\0';
         ok   = uwp_share_make_dirs(dir);
         *sep = saved;
         if (ok && retro_vfs_mkdir_impl(dir) != -1)
            return true;
      }
   }
   return there > 0;
}
#endif

/* UWP deals with paths containing / instead of
 * \ way worse than normal Windows */
/* and RetroArch may sometimes mix them
 * (e.g. on archive extraction) */
static void windowsize_path(wchar_t *path)
{
   if (path)
   {
      while (*path)
      {
         if (*path == '/')
            *path = '\\';
         ++path;
      }
   }
}

/**
 * uwp_wide_path:
 * @path      : UTF-8 path.
 * @local     : MAX_PATH wide characters the result is written to if it
 *              fits.
 * @normalize : turn forward slashes into backslashes.
 *
 * @return @path as UTF-16: @local, or an allocation where it is longer
 * than that, either way released with UWP_WIDE_PATH_FREE(). NULL if
 * @path is empty or cannot be converted.
 **/
static wchar_t *uwp_wide_path(const char *path, wchar_t *local,
      bool normalize)
{
   wchar_t *wide = NULL;
   if (path && *path)
   {
      if (MultiByteToWideChar(CP_UTF8, 0, path, -1, local, MAX_PATH))
         wide = local;
      else
         wide = utf8_to_utf16_string_alloc(path);
      if (normalize)
         windowsize_path(wide);
   }
   return wide;
}

/* Whether @path is there and is a directory. */
static bool uwp_wide_path_is_directory(const wchar_t *path)
{
   WIN32_FILE_ATTRIBUTE_DATA info;
   /* Check that the file's attributes are not null or empty */
   return   GetFileAttributesExFromAppW(path, GetFileExInfoStandard, &info)
         && info.dwFileAttributes != INVALID_FILE_ATTRIBUTES
         && info.dwFileAttributes != 0
         && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}

/* How much of @path, @len characters long, names its parent directory:
 * @len itself for a root, which has none, and 0 for a bare name. */
static size_t uwp_wide_path_parent_len(const wchar_t *path, size_t len)
{
   size_t root = 0;
   size_t end  = len;
   if (len >= 2 && path[1] == L':')
      root = 2;
   while (root < len && UWP_IS_SEPARATOR(path[root]))
      root++;
   if (len <= root)
      return len;
   /* The last name goes, and the separators that set it off */
   while (end > root && !UWP_IS_SEPARATOR(path[end - 1]))
      end--;
   while (end > root && UWP_IS_SEPARATOR(path[end - 1]))
      end--;
   return end;
}

/* @a and @b joined by a backslash, in an allocation. */
static wchar_t *uwp_wide_path_join(const wchar_t *a, const wchar_t *b)
{
   size_t a_len  = wcslen(a);
   size_t b_len  = wcslen(b);
   wchar_t *path = (wchar_t*)malloc((a_len + b_len + 2) * sizeof(wchar_t));
   if (path)
   {
      memcpy(path, a, a_len * sizeof(wchar_t));
      path[a_len] = L'\\';
      memcpy(path + a_len + 1, b, (b_len + 1) * sizeof(wchar_t));
   }
   return path;
}


/* A handle of its own on the file at @path, opened with @flags */
static HANDLE uwp_open_handle(const char *path, DWORD access, DWORD share,
      DWORD disposition, DWORD flags)
{
   CREATEFILE2_EXTENDED_PARAMETERS params;
   /* The prefix, then the path, converted behind the room that takes:
    * one string without a copy */
   wchar_t local[4 + MAX_PATH];
   wchar_t *wide_path = local;
   wchar_t *wide      = uwp_wide_path(path, local + 4, true);
   const wchar_t *src;
   wchar_t *dst;
   HANDLE h;

   if (!wide)
      return INVALID_HANDLE_VALUE;
   if (wide != local + 4)
   {
      /* Too long for that: the same in an allocation */
      size_t len = wcslen(wide) + 1;
      if ((wide_path = (wchar_t*)malloc((len + 4) * sizeof(wchar_t))))
         memcpy(wide_path + 4, wide, len * sizeof(wchar_t));
      free(wide);
      if (!wide_path)
         return INVALID_HANDLE_VALUE;
   }

   /* Every run of backslashes becomes one, in place, behind the prefix
    * that has the path taken as it is written */
   for (src = dst = wide_path + 4; *src; src++)
   {
      *dst++ = *src;
      if (*src == L'\\')
         while (src[1] == L'\\')
            src++;
   }
   *dst = L'\0';
   memcpy(wide_path, L"\\\\?\\", 4 * sizeof(wchar_t));

   params.dwSize               = sizeof(params);
   params.dwFileAttributes     = FILE_ATTRIBUTE_NORMAL;
   params.dwFileFlags          = flags;
   params.dwSecurityQosFlags   = 0;
   params.lpSecurityAttributes = NULL;
   params.hTemplateFile        = NULL;
   h = CreateFile2FromAppW(wide_path, access, share, disposition,
         flags ? &params : NULL);
   if (wide_path != local)
      free(wide_path);
   return h;
}

/* @len bytes read into, or written from, @s where the handle of
 * @stream stands, which is npos. The bytes moved, short at the end of
 * the file, or -1 when none could be. */
static int64_t uwp_file_io(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len, bool write)
{
   uint8_t *p     = (uint8_t*)s;
   uint64_t total = 0;
   BOOL     ok    = TRUE;
   while (len != 0)
   {
      DWORD did    = 0;
      DWORD chunk  = len > 0x40000000u ? 0x40000000u : (DWORD)len;
      ok = write ? WriteFile(stream->fh, p, chunk, &did, NULL)
                 : ReadFile(stream->fh, p, chunk, &did, NULL);
      if (!ok || !did)
         break;
      total += did;
      p     += did;
      len   -= did;
   }
   stream->npos    += total;
   if (!ok || (write && len != 0))
   {
      stream->nerr  = 1;
      if (!total)
         return -1;
   }
   return (int64_t)total;
}

int retro_vfs_file_close_impl(libretro_vfs_implementation_file* stream)
{
    int ret = 0;

    if (!stream)
        return -1;

#ifdef HAVE_SMBCLIENT
    /* A failed write may be told of only here */
    if (stream->scheme == VFS_SCHEME_SMB)
        ret = retro_vfs_file_close_smb(stream);
#endif
#ifdef HAVE_NFSCLIENT
    if (stream->scheme == VFS_SCHEME_NFS)
        ret = retro_vfs_file_close_nfs(stream);
#endif

#ifdef VFS_HAVE_AT_HANDLE
    {
        HANDLE at  = (HANDLE)retro_atomic_load_acquire_ptr(&stream->at_handle);
        HANDLE ovl = (HANDLE)retro_atomic_load_acquire_ptr(&stream->at_ovl);
        int i;
        if (at && at != INVALID_HANDLE_VALUE)
            CloseHandle(at);
        if (ovl && ovl != INVALID_HANDLE_VALUE)
            CloseHandle(ovl);
        for (i = 0; i < 8; i++)
            if (stream->at_ev[i])
                CloseHandle(stream->at_ev[i]);
    }
#endif
    if (stream->fh != INVALID_HANDLE_VALUE && !CloseHandle(stream->fh))
        ret = -1;
    free(stream);

    return ret;
}

int retro_vfs_file_error_impl(libretro_vfs_implementation_file* stream)
{
#ifdef HAVE_SMBCLIENT
    if (stream->scheme == VFS_SCHEME_SMB)
        return retro_vfs_file_error_smb(stream);
#endif
#ifdef HAVE_NFSCLIENT
    if (stream->scheme == VFS_SCHEME_NFS)
        return retro_vfs_file_error_nfs(stream);
#endif

    return stream->nerr;
}

int64_t retro_vfs_file_size_impl(libretro_vfs_implementation_file* stream)
{
    if (stream)
        return stream->size;
    return 0;
}

int64_t retro_vfs_file_truncate_impl(libretro_vfs_implementation_file* stream, int64_t length)
{
   LARGE_INTEGER end, pos;
   BOOL ok;
   if (!stream || stream->fh == INVALID_HANDLE_VALUE || length < 0)
      return -1;
   end.QuadPart = length;
   pos.QuadPart = (LONGLONG)stream->npos;
   ok = SetFilePointerEx(stream->fh, end, NULL, FILE_BEGIN)
         && SetEndOfFile(stream->fh);
   if (!SetFilePointerEx(stream->fh, pos, NULL, FILE_BEGIN) || !ok)
      return -1;
   stream->size = length;
   return 0;
}

int64_t retro_vfs_file_tell_impl(libretro_vfs_implementation_file* stream)
{
    if (!stream)
        return -1;
#ifdef HAVE_SMBCLIENT
    if (stream->scheme == VFS_SCHEME_SMB)
        return retro_vfs_file_tell_smb(stream);
#endif
#ifdef HAVE_NFSCLIENT
    if (stream->scheme == VFS_SCHEME_NFS)
        return retro_vfs_file_tell_nfs(stream);
#endif
    return (int64_t)stream->npos;
}

int64_t retro_vfs_file_seek_internal(
    libretro_vfs_implementation_file* stream,
    int64_t offset, int whence)
{
    int64_t base = 0;
    LARGE_INTEGER pos;

    if (!stream)
        return -1;
#ifdef HAVE_SMBCLIENT
    if (stream->scheme == VFS_SCHEME_SMB)
        return retro_vfs_file_seek_smb(stream, offset, whence);
#endif
#ifdef HAVE_NFSCLIENT
    if (stream->scheme == VFS_SCHEME_NFS)
        return retro_vfs_file_seek_nfs(stream, offset, whence);
#endif
    if (whence == SEEK_CUR)
        base = (int64_t)stream->npos;
    else if (whence == SEEK_END)
    {
        if (!GetFileSizeEx(stream->fh, &pos))
            return -1;
        base = (int64_t)pos.QuadPart;
    }
    else if (whence != SEEK_SET)
        return -1;
    if (     (offset < 0 && base + offset < 0)
          || (offset > 0 && base > INT64_MAX - offset))
        return -1;
    pos.QuadPart = base + offset;
    if (     (uint64_t)pos.QuadPart != stream->npos
          && !SetFilePointerEx(stream->fh, pos, NULL, FILE_BEGIN))
        return -1;
    stream->npos = (uint64_t)pos.QuadPart;
    return 0;
}

int64_t retro_vfs_file_seek_impl(libretro_vfs_implementation_file* stream,
    int64_t offset, int seek_position)
{
    return retro_vfs_file_seek_internal(stream, offset, seek_position);
}

int64_t retro_vfs_file_view_impl(libretro_vfs_implementation_file *stream,
      uint64_t len, const uint8_t **ptr)
{
   /* Local files are never mapped here (see
    * retro_vfs_file_get_mapped_ptr_impl), so only a share's read-ahead
    * window can be lent; anything else answers -1 and the caller
    * reads. */
   (void)len;
   if (!stream || !ptr)
      return -1;
#ifdef HAVE_SMBCLIENT
   if (stream->scheme == VFS_SCHEME_SMB)
      return retro_vfs_file_view_smb(stream, len, ptr);
#endif
#ifdef HAVE_NFSCLIENT
   if (stream->scheme == VFS_SCHEME_NFS)
      return retro_vfs_file_view_nfs(stream, len, ptr);
#endif
   return -1;
}

int64_t retro_vfs_file_read_impl(libretro_vfs_implementation_file* stream,
    void* s, uint64_t len)
{
    if (!stream)
        return -1;

#ifdef HAVE_SMBCLIENT
    if (stream->scheme == VFS_SCHEME_SMB)
        return retro_vfs_file_read_smb(stream, s, len);
#endif
#ifdef HAVE_NFSCLIENT
    if (stream->scheme == VFS_SCHEME_NFS)
        return retro_vfs_file_read_nfs(stream, s, len);
#endif

    /* Straight into the caller's memory */
    return s ? uwp_file_io(stream, s, len, false) : -1;
}

int64_t retro_vfs_file_write_impl(libretro_vfs_implementation_file* stream, const void* s, uint64_t len)
{
    if (!stream)
        return -1;

#ifdef HAVE_SMBCLIENT
    if (stream->scheme == VFS_SCHEME_SMB)
    {
        int64_t pos = retro_vfs_file_tell_smb(stream);
        int64_t ret = retro_vfs_file_write_smb(stream, s, len);
        if (ret != -1 && pos + ret > stream->size)
            stream->size = pos + ret;
        return ret;
    }
#endif
#ifdef HAVE_NFSCLIENT
    if (stream->scheme == VFS_SCHEME_NFS)
    {
        int64_t pos = retro_vfs_file_tell_nfs(stream);
        int64_t ret = retro_vfs_file_write_nfs(stream, s, len);
        if (ret != -1 && pos + ret > stream->size)
            stream->size = pos + ret;
        return ret;
    }
#endif

    if (!s)
        return -1;
    {
        int64_t put = uwp_file_io(stream, (void*)s, len, true);
        if (put > 0 && (int64_t)stream->npos > stream->size)
            stream->size = (int64_t)stream->npos;
        return put;
    }
}

/* No gathered write here: one write per piece, as the C backend does
 * where the platform has no writev() */
int64_t retro_vfs_file_writev_impl(libretro_vfs_implementation_file *stream,
      const struct retro_vfs_span *spans, size_t count)
{
   int64_t total = 0;
   size_t  i;
   if (!stream || (count && !spans))
      return -1;
   for (i = 0; i < count; i++)
   {
      int64_t one;
      if (!spans[i].len)
         continue;
      if ((one = retro_vfs_file_write_impl(stream, spans[i].data,
                  spans[i].len)) < 0)
         return total ? total : -1;
      total += one;
      if ((uint64_t)one < spans[i].len)
         break;
   }
   return total;
}

#ifdef VFS_HAVE_AT_HANDLE
/* The stream's second handle, synchronous or overlapped, made by
 * whichever thread gets there first. The stream's own lets no one
 * rename or replace the file, so the path still names it. An open that
 * fails is not tried again. */
static HANDLE uwp_positional_handle(libretro_vfs_implementation_file *stream,
      bool overlapped)
{
   retro_atomic_ptr_t *slot = overlapped ? &stream->at_ovl
                                         : &stream->at_handle;
   HANDLE h = (HANDLE)retro_atomic_load_acquire_ptr(slot);
   if (!h)
   {
      h = uwp_open_handle(stream->orig_path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING,
            overlapped ? FILE_FLAG_OVERLAPPED : 0);
      if (!retro_atomic_cas_ptr(slot, NULL, h))
      {
         /* Another thread's is in: this one is not needed */
         if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
         h = (HANDLE)retro_atomic_load_acquire_ptr(slot);
      }
   }
   return h == INVALID_HANDLE_VALUE ? NULL : h;
}

/* An event for one overlapped call: a slot's, claimed by its bit, or a
 * passing one when all eight are in use (*slot -1) */
static HANDLE uwp_event_take(libretro_vfs_implementation_file *stream,
      int *slot)
{
   int i;
   for (i = 0; i < 8; i++)
   {
      if (retro_atomic_fetch_or_int(&stream->at_ev_busy, 1 << i) & (1 << i))
         continue;
      if (     stream->at_ev[i]
            || (stream->at_ev[i] = CreateEventW(NULL, TRUE, FALSE, NULL)))
      {
         *slot = i;
         return stream->at_ev[i];
      }
      retro_atomic_fetch_and_int(&stream->at_ev_busy, ~(1 << i));
      break;
   }
   *slot = -1;
   return CreateEventW(NULL, TRUE, FALSE, NULL);
}

static void uwp_event_give(libretro_vfs_implementation_file *stream,
      HANDLE ev, int slot)
{
   if (slot >= 0)
      retro_atomic_fetch_and_int(&stream->at_ev_busy, ~(1 << slot));
   else
      CloseHandle(ev);
}

/* @len bytes at @offset of @h into @s: with @ev NULL a synchronous
 * handle, else an overlapped one, a read that goes pending waited out
 * on @ev. The bytes read, short at the end of the file, or -1 when none
 * could be. */
static int64_t uwp_read_from(HANDLE h, HANDLE ev, void *s, uint64_t len,
      uint64_t offset)
{
   uint8_t *p     = (uint8_t*)s;
   uint64_t total = 0;
   while (len != 0)
   {
      OVERLAPPED ov;
      DWORD    did   = 0;
      DWORD    chunk = len > 0x40000000u ? 0x40000000u : (DWORD)len;
      uint64_t where = offset + total;
      BOOL     ok;
      ov.Internal     = 0;
      ov.InternalHigh = 0;
      ov.Offset       = (DWORD)(where & 0xffffffffu);
      ov.OffsetHigh   = (DWORD)(where >> 32);
      ov.hEvent       = ev;
      ok = ReadFile(h, p, chunk, &did, &ov);
      if (!ok && ev && GetLastError() == ERROR_IO_PENDING)
         ok = GetOverlappedResult(h, &ov, &did, TRUE);
      if (!ok && GetLastError() != ERROR_HANDLE_EOF)
         return total ? (int64_t)total : -1;
      if (!ok || !did)
         break;
      total += did;
      p     += did;
      len   -= did;
   }
   return (int64_t)total;
}
#endif

/* Through a second handle, so the stream's position stays where it is:
 * the synchronous one where no other call holds it, else the overlapped
 * one, on an event of the call's own. Where that can't be had the call
 * waits its turn on the synchronous one. */
int64_t retro_vfs_file_read_at_impl(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len, int64_t offset)
{
#ifdef VFS_HAVE_AT_HANDLE
   HANDLE  h, ovl, ev;
   int     slot;
   int64_t got;
   if (     !stream || !s || offset < 0 || len > (uint64_t)INT64_MAX
         || stream->scheme != VFS_SCHEME_NONE
         || !(h = uwp_positional_handle(stream, false)))
      return -1;
   if (retro_atomic_cas_int(&stream->at_sync_busy, 0, 1))
   {
      got = uwp_read_from(h, NULL, s, len, (uint64_t)offset);
      retro_atomic_store_release_int(&stream->at_sync_busy, 0);
      return got;
   }
   if (     !(ovl = uwp_positional_handle(stream, true))
         || !(ev  = uwp_event_take(stream, &slot)))
      return uwp_read_from(h, NULL, s, len, (uint64_t)offset);
   got = uwp_read_from(ovl, ev, s, len, (uint64_t)offset);
   uwp_event_give(stream, ev, slot);
   return got;
#else
   (void)stream;
   (void)s;
   (void)len;
   (void)offset;
   return -1;
#endif
}

/* None here: the caller seeks and writes */
int64_t retro_vfs_file_write_at_impl(libretro_vfs_implementation_file *stream,
      const void *s, uint64_t len, int64_t offset)
{
   (void)stream;
   (void)s;
   (void)len;
   (void)offset;
   return -1;
}

/* No write is held back, here or by a share's client */
int retro_vfs_file_flush_impl(libretro_vfs_implementation_file* stream)
{
    return stream ? 0 : -1;
}

static DWORD uwp_vfs_file_remove(const char *path)
{
   wchar_t local[MAX_PATH];
   wchar_t *wide = uwp_wide_path(path, local, true);
   DWORD err;

   if (!wide)
      return ERROR_INVALID_NAME;

   /* Try Win32 first, this should work in AppData */
   err = DeleteFileFromAppW(wide) ? ERROR_SUCCESS : GetLastError();
   UWP_WIDE_PATH_FREE(wide, local);
   return err;
}

int retro_vfs_file_remove_impl(const char *path)
{
#ifdef HAVE_SMBCLIENT
   if (uwp_path_is_smb(path))
      return retro_vfs_file_remove_smb(path);
#endif
#ifdef HAVE_NFSCLIENT
   if (uwp_path_is_nfs(path))
      return retro_vfs_file_remove_nfs(path);
#endif
   return uwp_vfs_file_remove(path) == ERROR_SUCCESS ? 0 : -1;
}

bool retro_vfs_file_remove_if_exists_impl(const char *path)
{
#ifdef HAVE_SMBCLIENT
   if (uwp_path_is_smb(path))
      return false;
#endif
#ifdef HAVE_NFSCLIENT
   if (uwp_path_is_nfs(path))
      return false;
#endif
   {
      DWORD err = uwp_vfs_file_remove(path);
      return err == ERROR_SUCCESS || err == ERROR_FILE_NOT_FOUND
                                  || err == ERROR_PATH_NOT_FOUND;
   }
}

void retro_vfs_set_gone_cb(retro_vfs_gone_cb_t cb)
{
   (void)cb;   /* not told apart from any other failed read here */
}

libretro_vfs_implementation_file* retro_vfs_file_open_impl(
    const char* path, unsigned mode, unsigned hints)
{
    LARGE_INTEGER file_size;
    size_t path_len;
    DWORD access;
    DWORD disposition;
    libretro_vfs_implementation_file* stream;

    /* A stable open promises what this backend can't keep (a handle no
     * one else can write through, a regular file vouched for by its
     * handle), so it is refused rather than quietly opened */
    if (!path || (hints & RETRO_VFS_FILE_ACCESS_HINT_IMPL_STABLE))
        return NULL;

    switch (mode)
    {
       case RETRO_VFS_FILE_ACCESS_READ:
          access      = GENERIC_READ;
          disposition = OPEN_EXISTING;
          break;
       case RETRO_VFS_FILE_ACCESS_WRITE:
          access      = GENERIC_WRITE;
          disposition = CREATE_ALWAYS;
          break;
       case RETRO_VFS_FILE_ACCESS_READ_WRITE:
          access      = GENERIC_READ | GENERIC_WRITE;
          disposition = CREATE_ALWAYS;
          break;
       case RETRO_VFS_FILE_ACCESS_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING:
       case RETRO_VFS_FILE_ACCESS_READ_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING:
          access      = GENERIC_READ | GENERIC_WRITE;
          disposition = OPEN_ALWAYS;
          break;
       default:
          return NULL;
    }

#ifdef VFS_FRONTEND
    if (!strncmp(path, "vfsonly://", sizeof("vfsonly://") - 1))
        path        += sizeof("vfsonly://") - 1;
#endif

    /* The path lives behind the stream */
    path_len = strlen(path) + 1;
    if (!(stream = (libretro_vfs_implementation_file*)
                malloc(sizeof(*stream) + path_len)))
        return NULL;
    memset(stream, 0, sizeof(*stream));
    stream->fd        = -1;
    stream->fh        = INVALID_HANDLE_VALUE;
    stream->hints     = hints & ~RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS;
    stream->scheme    = VFS_SCHEME_NONE;
    stream->orig_path = (char*)(stream + 1);
    memcpy(stream->orig_path, path, path_len);
#ifdef VFS_HAVE_AT_HANDLE
    retro_atomic_ptr_init(&stream->at_handle, NULL);
    retro_atomic_ptr_init(&stream->at_ovl, NULL);
    retro_atomic_int_init(&stream->at_ev_busy, 0);
    retro_atomic_int_init(&stream->at_sync_busy, 0);
#endif

#ifdef HAVE_SMBCLIENT
    if (uwp_path_is_smb(path))
    {
        stream->scheme = VFS_SCHEME_SMB;
        if (!retro_vfs_file_open_smb(stream, path, mode, hints))
            goto error;
    }
#endif
#ifdef HAVE_NFSCLIENT
    if (uwp_path_is_nfs(path))
    {
        stream->scheme = VFS_SCHEME_NFS;
        if (!retro_vfs_file_open_nfs(stream, path, mode, hints))
            goto error;
    }
#endif
    if (stream->scheme != VFS_SCHEME_NONE)
    {
        /* A truncating open leaves nothing to measure */
        if (disposition != CREATE_ALWAYS)
        {
            if (retro_vfs_file_seek_internal(stream, 0, SEEK_END) != 0)
                stream->size = -1;
            else
            {
                stream->size = retro_vfs_file_tell_impl(stream);
                if (retro_vfs_file_seek_internal(stream, 0, SEEK_SET) != 0)
                    goto error;
            }
        }
        return stream;
    }

    /* Others may read and write the file, but not rename or replace it:
     * uwp_positional_handle() opens it by its path again */
    if ((stream->fh = uwp_open_handle(path, access,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                disposition, 0)) == INVALID_HANDLE_VALUE)
        goto error;

    stream->size = GetFileSizeEx(stream->fh, &file_size)
        ? (int64_t)file_size.QuadPart : -1;
    return stream;

error:
    retro_vfs_file_close_impl(stream);
    return NULL;
}

/* Creates @dir, and whatever is missing above it first: 0 if it was
 * created, -2 if it was already there, -1 otherwise. @dir is cut and
 * restored on the way. */
static int uwp_mkdir_wide(wchar_t *dir)
{
    size_t len = wcslen(dir);
    size_t parent_len;

    if (!len)
        return -1;

    /* A root has no parent to look for */
    if ((parent_len = uwp_wide_path_parent_len(dir, len)) < len)
    {
        wchar_t saved   = dir[parent_len];
        int ret         = 0;
        dir[parent_len] = L'\0';
        /* Try to create parent dir */
        if (!uwp_wide_path_is_directory(dir))
            ret         = uwp_mkdir_wide(dir);
        dir[parent_len] = saved;
        if (ret != 0 && ret != -2)
            return ret;
    }

    /* Try Win32 first, this should work in AppData */
    if (CreateDirectoryFromAppW(dir, NULL))
        return 0;

    if (GetLastError() == ERROR_ALREADY_EXISTS)
        return -2;

    return -1;
}

int retro_vfs_mkdir_impl(const char* dir)
{
    wchar_t local[MAX_PATH];
    wchar_t *wide;
    int ret;

#ifdef HAVE_SMBCLIENT
    if (uwp_path_is_smb(dir))
        return retro_vfs_mkdir_smb(dir);
#endif
#ifdef HAVE_NFSCLIENT
    if (uwp_path_is_nfs(dir))
        return retro_vfs_mkdir_nfs(dir);
#endif

    if (!(wide = uwp_wide_path(dir, local, true)))
        return -1;

    ret = uwp_mkdir_wide(wide);
    UWP_WIDE_PATH_FREE(wide, local);
    return ret;
}

/* Removes the empty directory @dir: 0 on success, -1 otherwise,
 * including a directory that is not empty */
int retro_vfs_rmdir_impl(const char *dir)
{
   wchar_t local[MAX_PATH];
   wchar_t *wide;
   BOOL ret;

#ifdef HAVE_SMBCLIENT
   if (uwp_path_is_smb(dir))
      return retro_vfs_rmdir_smb(dir);
#endif
#ifdef HAVE_NFSCLIENT
   if (uwp_path_is_nfs(dir))
      return retro_vfs_rmdir_nfs(dir);
#endif

   if (!(wide = uwp_wide_path(dir, local, true)))
      return -1;

   ret = RemoveDirectoryFromAppW(wide);
   UWP_WIDE_PATH_FREE(wide, local);
   return ret ? 0 : -1;
}

int retro_vfs_restrict_permissions_impl(const char* path)
{
    /* UWP app data is already private to the package; there is no
     * per-user permission model to tighten. Nothing to do. */
    (void)path;
    return 0;
}

/* MoveFileFromAppW cannot replace an existing file, so a destination in
 * the way is moved aside, the source moved into place, and the moved-aside
 * copy deleted only then - or put back if the source could not be moved.
 * The aside is "<new>.old".  A file already there may be the only copy
 * left by an interrupted run, or the user's own, so it is never deleted:
 * the first free of "<new>.old2" ... "<new>.old99" is taken instead. */
static bool uwp_move_file_replacing(const wchar_t *old_path,
      const wchar_t *new_path)
{
    WIN32_FILE_ATTRIBUTE_DATA target_info;
    WIN32_FILE_ATTRIBUTE_DATA aside_info;
    wchar_t *aside = NULL;

    /* Names differing only in case are one file here: moving it aside
     * would take the source along. */
    if (     _wcsicmp(old_path, new_path) != 0
          && GetFileAttributesExFromAppW(new_path,
                GetFileExInfoStandard, &target_info)
          && target_info.dwFileAttributes != INVALID_FILE_ATTRIBUTES
          && target_info.dwFileAttributes != 0
          && !(target_info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        size_t new_len = wcslen(new_path);
        unsigned n     = 1;

        /* The name, ".old", two digits and the end */
        if (!(aside = (wchar_t*)malloc((new_len + 7) * sizeof(wchar_t))))
            return false;

        memcpy(aside, new_path, new_len * sizeof(wchar_t));
        memcpy(aside + new_len, L".old", 5 * sizeof(wchar_t));

        /* Both return nonzero on success. */
        if (!MoveFileFromAppW(new_path, aside))
        {
            /* A free name is looked for only when "<new>.old" is taken */
            while (GetFileAttributesExFromAppW(aside,
                     GetFileExInfoStandard, &aside_info))
            {
                wchar_t *digit = aside + new_len + 4;
                if (++n > 99)
                    break;
                if (n > 9)
                    *digit++ = (wchar_t)(L'0' + n / 10);
                *digit++     = (wchar_t)(L'0' + n % 10);
                *digit       = L'\0';
            }
            if (     n == 1
                  || n > 99
                  || !MoveFileFromAppW(new_path, aside))
            {
                free(aside);
                return false;
            }
        }
    }

    if (!MoveFileFromAppW(old_path, new_path))
    {
        if (aside)
        {
            MoveFileFromAppW(aside, new_path);
            free(aside);
        }
        return false;
    }

    if (aside)
    {
        DeleteFileFromAppW(aside);
        free(aside);
    }

    /* Set ACL */
    uwp_set_acl(new_path, L"S-1-15-2-1");
    return true;
}

/* Moves what the directory @old_path holds into @new_path, which is
 * there already, directories and all, even empty ones, and removes
 * @old_path once nothing is left in it.
 *
 * This will fail even if a single file cannot be moved. */
static int uwp_move_dir(const wchar_t *old_path, const wchar_t *new_path)
{
    HANDLE search;
    WIN32_FIND_DATAW find_data;
    bool fail        = false;
    /* First we have to get a list of files in the dir. */
    wchar_t *pattern = uwp_wide_path_join(old_path, L"*.*");

    if (!pattern)
        return -1;

    search = FindFirstFileExFromAppW(
          pattern, FindExInfoBasic, &find_data,
          FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pattern);

    if (search != INVALID_HANDLE_VALUE)
    {
        do
        {
            wchar_t *temp_old;
            wchar_t *temp_new;

            if (     wcscmp(find_data.cFileName, L".")  == 0
                  || wcscmp(find_data.cFileName, L"..") == 0)
                continue;

            temp_old = uwp_wide_path_join(old_path, find_data.cFileName);
            temp_new = uwp_wide_path_join(new_path, find_data.cFileName);

            if (!temp_old || !temp_new)
                fail = true;
            else if (find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            {
                CreateDirectoryFromAppW(temp_new, NULL);
                if (uwp_move_dir(temp_old, temp_new) != 0)
                    fail = true;
            }
            else if (!uwp_move_file_replacing(temp_old, temp_new))
                fail = true;

            free(temp_old);
            free(temp_new);
        } while (FindNextFileW(search, &find_data));

        FindClose(search);
    }

    if (fail)
        return -1;

    RemoveDirectoryFromAppW(old_path);
    return 0;
}

bool retro_vfs_rename_leaves_aside_impl(void)
{
    return true;
}

int retro_vfs_file_rename_impl(const char* old_path, const char* new_path)
{
    WIN32_FILE_ATTRIBUTE_DATA info;
    wchar_t old_local[MAX_PATH];
    wchar_t new_local[MAX_PATH];
    wchar_t *old_wide;
    wchar_t *new_wide;
    int ret = -1;

    if (!old_path || !new_path)
        return -1;

    /* A self-rename is a no-op; it must not reach the replace logic,
     * which would delete the destination - and the source with it. */
    if (strcmp(old_path, new_path) == 0)
        return 0;

#ifdef HAVE_SMBCLIENT
    if (uwp_path_is_smb(old_path) || uwp_path_is_smb(new_path))
        return retro_vfs_file_rename_smb(old_path, new_path);
#endif
#ifdef HAVE_NFSCLIENT
    if (uwp_path_is_nfs(old_path) || uwp_path_is_nfs(new_path))
        return retro_vfs_file_rename_nfs(old_path, new_path);
#endif

    if (!(old_wide = uwp_wide_path(old_path, old_local, true)))
        return -1;

    if ((new_wide = uwp_wide_path(new_path, new_local, true)))
    {
        /* Make sure that source path exists, and that its attributes
         * are not null or empty */
        if (     GetFileAttributesExFromAppW(old_wide,
                    GetFileExInfoStandard, &info)
              && info.dwFileAttributes != INVALID_FILE_ATTRIBUTES
              && info.dwFileAttributes != 0)
        {
            if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            {
                /* create the target dir, then move what the source
                 * holds into it */
                CreateDirectoryFromAppW(new_wide, NULL);
                ret = uwp_move_dir(old_wide, new_wide);
            }
            else if (uwp_move_file_replacing(old_wide, new_wide))
                ret = 0;
        }

        UWP_WIDE_PATH_FREE(new_wide, new_local);
    }

    UWP_WIDE_PATH_FREE(old_wide, old_local);
    return ret;
}

const char *retro_vfs_file_get_path_impl(libretro_vfs_implementation_file *stream)
{
   /* Should never happen, do something noisy so caller can be fixed */
   if (!stream)
      abort();
   return stream->orig_path;
}

/* Neither is answerable from inside the app container. */
int retro_vfs_file_get_real_path_impl(libretro_vfs_implementation_file *stream,
      char *s, size_t len)
{
   (void)stream;
   (void)s;
   (void)len;
   return -1;
}

int retro_vfs_resolve_path_impl(char *s, size_t len)
{
   (void)s;
   (void)len;
   return -1;
}

int64_t retro_vfs_file_get_sparse_granularity_impl(
      libretro_vfs_implementation_file *stream)
{
   /* No sparse support here, so no granularity to report; see
    * retro_vfs_file_punch_hole_impl below. 0 is the documented "unknown"
    * answer and callers must not read it as "no alignment needed".
    *
    * Defined rather than omitted because this backend REPLACES
    * vfs_implementation.c on UWP: a missing definition is a link error at
    * the end of a long MSVC build, not a fallback. */
   (void)stream;
   return 0;
}

int retro_vfs_file_punch_hole_impl(libretro_vfs_implementation_file *stream,
      int64_t offset, int64_t len)
{
   /* UWP cannot punch holes. FSCTL_SET_ZERO_DATA is issued through
    * DeviceIoControl, which is not in the app container's API surface,
    * and this backend's handle comes from a StorageFile rather than
    * being one a filesystem control code can be sent to.
    *
    * -1 is the documented "not available" answer: filestream_punch_hole
    * is a capability, so callers write zeroes instead and lose the space
    * saving and nothing else. Defined here rather than omitted because
    * this backend REPLACES vfs_implementation.c on UWP, so a missing
    * definition is a link error at the end of a long MSVC build. */
   (void)stream;
   (void)offset;
   (void)len;
   return -1;
}

const uint8_t *retro_vfs_file_get_mapped_ptr_impl(
      libretro_vfs_implementation_file *stream, int64_t *len)
{
   /* This backend never maps a file: retro_vfs_file_open_impl() above
    * nulls 'mapped' and clears
    * RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS unconditionally.  NULL
    * is the documented answer for "no mapping here", and every caller
    * must already handle it - the hint is advisory on every backend -
    * so there is nothing to implement beyond saying so.
    *
    * It has to be said out loud rather than omitted, though:
    * filestream_get_mapped_ptr() calls this whenever no frontend VFS
    * is installed, and this file replaces vfs_implementation.c
    * wholesale on UWP, so leaving it out is a link error rather than
    * a fallback. */
   (void)stream;
   if (len)
      *len = 0;
   return NULL;
}

bool retro_vfs_file_identity_impl(libretro_vfs_implementation_file *stream,
      struct retro_vfs_file_identity *id)
{
   /* Only a stable or descriptor-path stream has one, and this backend
    * opens neither. Defined because it replaces vfs_implementation.c. */
   (void)stream;
   if (id)
      memset(id, 0, sizeof(*id));
   return false;
}

/* UWP handles own their path separately. Keep ordinary ownership. */
libretro_vfs_implementation_file *retro_vfs_file_open_cached_impl(
      const char *path, unsigned mode, unsigned hints, void **spare)
{
   (void)spare;
   return retro_vfs_file_open_impl(path, mode, hints);
}

int retro_vfs_file_close_cached_impl(libretro_vfs_implementation_file *stream,
      void **spare)
{
   (void)spare;
   return retro_vfs_file_close_impl(stream);
}

libretro_vfs_implementation_file *retro_vfs_file_open_stable_impl(
      const char *path, struct retro_vfs_file_identity *id)
{
   /* No stable open on this backend: see retro_vfs_file_open_impl() */
   (void)path;
   if (id)
      memset(id, 0, sizeof(*id));
   return NULL;
}

int retro_vfs_stat_identity_impl(const char *path,
      struct retro_vfs_file_identity *id)
{
   /* Not on this backend: it can't be told */
   (void)path;
   if (id)
      memset(id, 0, sizeof(*id));
   return -1;
}

bool retro_vfs_file_volume_impl(libretro_vfs_implementation_file *stream,
      unsigned want, struct retro_vfs_volume *vol)
{
   /* Not on this backend */
   (void)stream;
   (void)want;
   if (vol)
      memset(vol, 0, sizeof(*vol));
   return false;
}

int retro_vfs_stat_volume_impl(const char *path, unsigned want,
      struct retro_vfs_volume *vol)
{
   (void)path;
   (void)want;
   if (vol)
      memset(vol, 0, sizeof(*vol));
   return -1;
}

size_t retro_vfs_file_verity_measure_impl(
      libretro_vfs_implementation_file *stream, uint8_t *digest, size_t cap)
{
   /* No fs-verity here */
   (void)stream;
   (void)digest;
   (void)cap;
   return 0;
}

int retro_vfs_file_verity_enable_impl(
      libretro_vfs_implementation_file *stream)
{
   return stream ? 0 : -1;
}

const uint8_t *retro_vfs_file_map_impl(libretro_vfs_implementation_file *stream,
      int64_t *len)
{
   /* No mapping on this backend, as retro_vfs_file_get_mapped_ptr_impl */
   (void)stream;
   if (len)
      *len = 0;
   return NULL;
}

void retro_vfs_file_prefetch_impl(
      libretro_vfs_implementation_file *stream, uint64_t offset,
      uint64_t len)
{
   /* A hint, and one this backend has nothing to give: it never maps a
    * file, so there is no mapping to make resident, and its handles
    * come from the app's brokered file calls, which offer no read-ahead
    * request. Doing nothing is the documented answer where the OS has
    * none. Defined all the same, for the reason above:
    * filestream_prefetch() calls it whenever no frontend VFS is
    * installed. */
   (void)stream;
   (void)offset;
   (void)len;
}

int retro_vfs_stat_64_impl(const char *path, int64_t *size)
{
   WIN32_FILE_ATTRIBUTE_DATA attribdata;
   wchar_t local[MAX_PATH];
   wchar_t *wide;
   int ret       = 0;

#ifdef HAVE_SMBCLIENT
   if (uwp_path_is_smb(path))
      return retro_vfs_stat_smb(path, size, NULL);
#endif
#ifdef HAVE_NFSCLIENT
   if (uwp_path_is_nfs(path))
      return retro_vfs_stat_nfs(path, size, NULL);
#endif

   if (!(wide = uwp_wide_path(path, local, true)))
      return 0;

   /* Try Win32 first, this should work in AppData */
   if (     GetFileAttributesExFromAppW(wide,
               GetFileExInfoStandard, &attribdata)
         && attribdata.dwFileAttributes != INVALID_FILE_ATTRIBUTES)
   {
      ret = RETRO_VFS_STAT_IS_VALID;

      if (attribdata.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
         ret |= RETRO_VFS_STAT_IS_DIRECTORY;
      else if (size)
      {
         LARGE_INTEGER sz;
         sz.HighPart = attribdata.nFileSizeHigh;
         sz.LowPart  = attribdata.nFileSizeLow;
         *size       = sz.QuadPart;
      }

      if (attribdata.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
         ret |= RETRO_VFS_STAT_IS_READONLY;
   }

   UWP_WIDE_PATH_FREE(wide, local);
   return ret;
}

bool retro_vfs_quiet_impl(const char *path, int waits)
{
#ifdef HAVE_SMBCLIENT
   if (uwp_path_is_smb(path))
      return retro_vfs_quiet_smb(waits);
#endif
#ifdef HAVE_NFSCLIENT
   if (uwp_path_is_nfs(path))
      return retro_vfs_quiet_nfs(path, waits);
#endif
   (void)path;
   (void)waits;
   return false;
}

int retro_vfs_presence_impl(const char *path)
{
   /* An unreachable share is not a missing file */
#ifdef HAVE_SMBCLIENT
   if (uwp_path_is_smb(path))
      return retro_vfs_presence_smb(path);
#endif
#ifdef HAVE_NFSCLIENT
   if (uwp_path_is_nfs(path))
      return retro_vfs_presence_nfs(path);
#endif
   return (retro_vfs_stat_64_impl(path, NULL) & RETRO_VFS_STAT_IS_VALID) ? 1 : 0;
}

/* VFS API v5 ------------------------------------------------------- */

static int64_t uwp_filetime_to_unix(const FILETIME *ft)
{
    uint64_t t = ((uint64_t)ft->dwHighDateTime << 32) | (uint64_t)ft->dwLowDateTime;
    if (t < UWP_FILETIME_EPOCH_DIFF)
        return -(int64_t)((UWP_FILETIME_EPOCH_DIFF - t) / UWP_FILETIME_TICKS_PER_S);
    return (int64_t)((t - UWP_FILETIME_EPOCH_DIFF) / UWP_FILETIME_TICKS_PER_S);
}

/* FILETIME covers 1601-01-01 .. ~30828 AD; out-of-range values clamp
 * to the nearest end rather than wrapping.  -unix_s is never formed. */
static void uwp_unix_to_filetime(int64_t unix_s, FILETIME *ft)
{
    const int64_t min_unix = -(int64_t)(UWP_FILETIME_EPOCH_DIFF / UWP_FILETIME_TICKS_PER_S);
    const int64_t max_unix = (int64_t)((0x7fffffffffffffffULL - UWP_FILETIME_EPOCH_DIFF) / UWP_FILETIME_TICKS_PER_S);
    uint64_t t;
    if (unix_s <= min_unix)
        t = 0;
    else if (unix_s >= max_unix)
        t = 0x7fffffffffffffffULL;
    else if (unix_s < 0)
        t = UWP_FILETIME_EPOCH_DIFF - ((uint64_t)0 - (uint64_t)unix_s) * UWP_FILETIME_TICKS_PER_S;
    else
        t = UWP_FILETIME_EPOCH_DIFF + (uint64_t)unix_s * UWP_FILETIME_TICKS_PER_S;
    ft->dwLowDateTime  = (DWORD)(t & 0xffffffffULL);
    ft->dwHighDateTime = (DWORD)(t >> 32);
}

int retro_vfs_set_readonly_impl(const char *path, int readonly)
{
    WIN32_FILE_ATTRIBUTE_DATA attribdata;
    wchar_t local[MAX_PATH];
    wchar_t *wide = uwp_wide_path(path, local, true);
    BOOL ok       = FALSE;

    if (!wide)
        return -1;

    if (     GetFileAttributesExFromAppW(wide, GetFileExInfoStandard, &attribdata)
          && attribdata.dwFileAttributes != INVALID_FILE_ATTRIBUTES)
    {
        DWORD attrs = attribdata.dwFileAttributes;
        if (readonly)
            attrs |=  FILE_ATTRIBUTE_READONLY;
        else
            attrs &= ~FILE_ATTRIBUTE_READONLY;
        /* No FromApp variant exists; the plain call is in the UWP API
         * set and works on any path the app already has access to. */
        ok = SetFileAttributesW(wide, attrs);
    }

    UWP_WIDE_PATH_FREE(wide, local);
    return ok ? 0 : -1;
}

int retro_vfs_get_mtime_impl(const char *path, int64_t *mtime)
{
    WIN32_FILE_ATTRIBUTE_DATA attribdata;
    wchar_t local[MAX_PATH];
    wchar_t *wide;
    BOOL ok;

    if (!mtime)
        return -1;

    /* Left as it is when the server reports no time */
#ifdef HAVE_SMBCLIENT
    if (uwp_path_is_smb(path))
    {
        int64_t t = 0;
        if (!retro_vfs_stat_smb(path, NULL, &t) || !t)
            return -1;
        *mtime = t;
        return 0;
    }
#endif
#ifdef HAVE_NFSCLIENT
    if (uwp_path_is_nfs(path))
    {
        int64_t t = 0;
        if (!retro_vfs_stat_nfs(path, NULL, &t) || !t)
            return -1;
        *mtime = t;
        return 0;
    }
#endif

    if (!(wide = uwp_wide_path(path, local, true)))
        return -1;

    ok = GetFileAttributesExFromAppW(wide, GetFileExInfoStandard, &attribdata);
    UWP_WIDE_PATH_FREE(wide, local);

    if (!ok || attribdata.dwFileAttributes == INVALID_FILE_ATTRIBUTES)
        return -1;

    *mtime = uwp_filetime_to_unix(&attribdata.ftLastWriteTime);
    return 0;
}

int retro_vfs_set_mtime_impl(const char *path, int64_t mtime)
{
    HANDLE h;
    FILETIME ft;
    wchar_t local[MAX_PATH];
    wchar_t *wide = uwp_wide_path(path, local, true);
    BOOL ok;

    if (!wide)
        return -1;

    uwp_unix_to_filetime(mtime, &ft);

    h = CreateFile2FromAppW(wide, FILE_WRITE_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, NULL);
    UWP_WIDE_PATH_FREE(wide, local);

    if (h == INVALID_HANDLE_VALUE)
        return -1;

    ok = SetFileTime(h, NULL, NULL, &ft);
    CloseHandle(h);
    return ok ? 0 : -1;
}

static void uwp_copy_release_ends(struct retro_vfs_copy_handle *h)
{
    if (h->in)  { retro_vfs_file_close_impl(h->in);  h->in  = NULL; }
    if (h->out) { retro_vfs_file_close_impl(h->out); h->out = NULL; }
}

static void uwp_copy_handle_free(struct retro_vfs_copy_handle *h)
{
    if (!h)
        return;
    uwp_copy_release_ends(h);
    free(h->buf);
    free(h);
}

struct retro_vfs_copy_handle *retro_vfs_copy_begin_impl(
        const char *src, const char *dst, unsigned flags)
{
    struct retro_vfs_copy_handle *h;
    int64_t src_size = 0;
    size_t dst_len;
    int sflags, dflags;

    if (!src || !*src || !dst || !*dst)
        return NULL;
    if (_stricmp(src, dst) == 0)
        return NULL;

    sflags = retro_vfs_stat_64_impl(src, &src_size);
    if (!(sflags & RETRO_VFS_STAT_IS_VALID) || (sflags & RETRO_VFS_STAT_IS_DIRECTORY))
        return NULL;

    dflags = retro_vfs_stat_64_impl(dst, NULL);
    if (dflags & RETRO_VFS_STAT_IS_VALID)
    {
        if (dflags & RETRO_VFS_STAT_IS_DIRECTORY)
            return NULL;
        if (!(flags & RETRO_VFS_COPY_OVERWRITE))
            return NULL;
        /* cp -f: a read-only stale dst must not defeat an explicit
         * overwrite; Windows refuses to delete a read-only file, so
         * clear the attribute and try once more. */
        if (retro_vfs_file_remove_impl(dst) != 0)
        {
            if (   !(dflags & RETRO_VFS_STAT_IS_READONLY)
                || retro_vfs_set_readonly_impl(dst, 0) != 0
                || retro_vfs_file_remove_impl(dst) != 0)
                return NULL;
        }
    }
#if defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT)
    else if (uwp_path_is_share(dst))
    {
        char *dir = strdup(dst);
        char *sep = dir ? find_last_slash(dir) : NULL;
        bool ok   = false;
        if (sep)
        {
            *sep  = '\0';
            ok    = uwp_share_make_dirs(dir);
        }
        free(dir);
        if (!ok)
            return NULL;
    }
#endif
    else
    {
        wchar_t local[MAX_PATH];
        wchar_t *wide = uwp_wide_path(dst, local, true);
        bool ok       = true;

        if (!wide)
            return NULL;

        /* A destination with a directory part needs it to be there */
        wide[uwp_wide_path_parent_len(wide, wcslen(wide))] = L'\0';

        if (*wide)
        {
            uwp_mkdir_wide(wide);
            ok = uwp_wide_path_is_directory(wide);
        }

        UWP_WIDE_PATH_FREE(wide, local);

        if (!ok)
            return NULL;
    }

    dst_len = strlen(dst) + 1;
    if (!(h = (struct retro_vfs_copy_handle*)calloc(1, sizeof(*h) + dst_len)))
        return NULL;
    h->dst     = (char*)(h + 1);
    memcpy(h->dst, dst, dst_len);
    h->total   = src_size;
    h->status  = RETRO_VFS_COPY_RUNNING;
    h->buf_len = UWP_COPY_BUF_MAX;
    if (src_size > 0 && src_size < (int64_t)h->buf_len)
        h->buf_len = (size_t)src_size;
    if (h->buf_len < UWP_COPY_BUF_MIN)
        h->buf_len = UWP_COPY_BUF_MIN;
    h->in = retro_vfs_file_open_impl(src, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
    if (!h->in)
        goto fail;
    h->out = retro_vfs_file_open_impl(dst, RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
    if (!h->out)
        goto fail;
    return h;

fail:
    uwp_copy_handle_free(h);
    retro_vfs_file_remove_impl(dst);
    return NULL;
}

/* Up to @want bytes of the source, borrowed from it in *@span until its
 * next call where it lends any, else read into the transfer buffer. */
static int64_t uwp_copy_take(struct retro_vfs_copy_handle *h, size_t want,
        const uint8_t **span)
{
    int64_t n = retro_vfs_file_view_impl(h->in, want, span);
    if (n >= 0)
        return n;
    if (!h->buf && !(h->buf = (char*)malloc(h->buf_len)))
    {
        h->buf_len = UWP_COPY_BUF_MIN;
        if (!(h->buf = (char*)malloc(h->buf_len)))
            return -1;
    }
    if (want > h->buf_len)
        want = h->buf_len;
    *span = (const uint8_t*)h->buf;
    return retro_vfs_file_read_impl(h->in, h->buf, want);
}

int retro_vfs_copy_step_impl(struct retro_vfs_copy_handle *h,
        int64_t max_bytes, int64_t *bytes_done, int64_t *bytes_total)
{
    if (!h)
        return RETRO_VFS_COPY_FAILED;
    if (h->status == RETRO_VFS_COPY_RUNNING)
    {
        int64_t budget = max_bytes > 0 ? max_bytes : UWP_COPY_DEFAULT_STEP;
        while (budget > 0 && h->status == RETRO_VFS_COPY_RUNNING)
        {
            const uint8_t *span = NULL;
            size_t  want = h->buf_len;
            int64_t n;
            if ((int64_t)want > budget)
                want = (size_t)budget;
            n = uwp_copy_take(h, want, &span);
            if (n < 0)
                h->status = RETRO_VFS_COPY_FAILED;
            else if (n == 0)
            {
                libretro_vfs_implementation_file *out = h->out;
                h->out = NULL;
                h->status = (retro_vfs_file_close_impl(out) == 0)
                        ? RETRO_VFS_COPY_DONE : RETRO_VFS_COPY_FAILED;
            }
            else if (retro_vfs_file_write_impl(h->out, span, (uint64_t)n) != n)
                h->status = RETRO_VFS_COPY_FAILED;
            else
            {
                h->done += n;
                budget  -= n;
            }
        }
        if (h->status == RETRO_VFS_COPY_FAILED)
        {
            uwp_copy_release_ends(h);
            retro_vfs_file_remove_impl(h->dst);
        }
    }
    if (bytes_done)
        *bytes_done  = h->done;
    if (bytes_total)
        *bytes_total = h->total;
    return h->status;
}

int retro_vfs_copy_close_impl(struct retro_vfs_copy_handle *h)
{
    int status;
    if (!h)
        return -1;
    status = h->status;
    if (status == RETRO_VFS_COPY_RUNNING)
    {
        uwp_copy_release_ends(h);
        retro_vfs_file_remove_impl(h->dst);
    }
    uwp_copy_handle_free(h);
    return status == RETRO_VFS_COPY_DONE ? 0 : -1;
}

int retro_vfs_stat_impl(const char *path, int32_t *size)
{
   int64_t size64 = 0;
   int ret = retro_vfs_stat_64_impl(path, size ? &size64 : NULL);

   /* if a file is larger than 2 GB, size64 will hold the correct value
    * but the cast to int32_t will truncate it.
    * new code should migrate to retro_vfs_stat_64_t
   */
   if (size)
      *size = (int32_t)size64;

   return ret;
}

libretro_vfs_implementation_dir* retro_vfs_opendir_impl(
    const char* name, bool include_hidden)
{
    /* The path, a separator and the "*" the search appends */
    wchar_t local[MAX_PATH + 2];
    wchar_t *wide;
    wchar_t *pattern;
    size_t len;
    libretro_vfs_implementation_dir* rdir;

    /* Reject NULL or empty string paths*/
    if (!name || (*name == 0))
        return NULL;

    /*Allocate RDIR struct. Tidied later with retro_closedir*/
    len  = strlen(name) + 1;
    if (!(rdir = (libretro_vfs_implementation_dir*)malloc(sizeof(*rdir) + len)))
        return NULL;

    rdir->orig_path  = (char*)(rdir + 1);
    memcpy(rdir->orig_path, name, len);
    rdir->directory  = INVALID_HANDLE_VALUE;
    rdir->next       = false;
    rdir->read_error = false;
    rdir->name_valid = false;
#ifdef HAVE_NFSCLIENT
    rdir->nfs_handle = NULL;
#endif
#ifdef HAVE_SMBCLIENT
    rdir->smb_handle = NULL;
    rdir->smb_is_dir = false;

    if (uwp_path_is_smb(name))
    {
        if (!(rdir->smb_handle = retro_vfs_opendir_smb(name, include_hidden)))
        {
            free(rdir);
            return NULL;
        }
        return rdir;
    }
#endif
#ifdef HAVE_NFSCLIENT
    if (uwp_path_is_nfs(name))
    {
        if (!(rdir->nfs_handle = retro_vfs_opendir_nfs(name, include_hidden)))
        {
            free(rdir);
            return NULL;
        }
        return rdir;
    }
#endif

    /* The name is searched as it was given: its slashes are not turned */
    if (!(wide = uwp_wide_path(name, local, false)))
    {
        retro_vfs_closedir_impl(rdir);
        return NULL;
    }

    len     = wcslen(wide);
    pattern = wide;

    if (wide != local)
    {
        /* Too long for the buffer: room for the pattern is made */
        if ((pattern = (wchar_t*)realloc(wide,
                    (len + 3) * sizeof(wchar_t))))
            wide = pattern;
    }

    if (pattern)
    {
        /* Non-NT platforms don't like extra slashes in the path */
        if (pattern[len - 1] != L'\\')
            pattern[len++] = L'\\';
        pattern[len]       = L'*';
        pattern[len + 1]   = L'\0';

        rdir->directory    = FindFirstFileExFromAppW(
              pattern, FindExInfoStandard, &rdir->entry,
              FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    }

    UWP_WIDE_PATH_FREE(wide, local);

    if (rdir->directory && rdir->directory != INVALID_HANDLE_VALUE)
    {
        if (include_hidden)
            rdir->entry.dwFileAttributes |= FILE_ATTRIBUTE_HIDDEN;
        else
            rdir->entry.dwFileAttributes &= ~FILE_ATTRIBUTE_HIDDEN;
        return rdir;
    }

    retro_vfs_closedir_impl(rdir);
    return NULL;
}

bool retro_vfs_readdir_impl(libretro_vfs_implementation_dir* rdir)
{
#ifdef HAVE_SMBCLIENT
    if (rdir && rdir->smb_handle)
    {
        struct smbc_dirent *de = retro_vfs_readdir_smb(rdir->smb_handle);
        if (!de)
        {
            rdir->read_error = rdir->smb_handle->error;
            return false;
        }

        rdir->smb_is_dir = (de->type == RETRO_SMB_DIRENT_DIR);
        return true;
    }
#endif
#ifdef HAVE_NFSCLIENT
    if (rdir && rdir->nfs_handle)
    {
        if (retro_vfs_readdir_nfs(rdir->nfs_handle))
            return true;
        rdir->read_error = rdir->nfs_handle->error;
        return false;
    }
#endif

    rdir->name_valid = false;

    if (rdir->next)
    {
        BOOL found = FindNextFileW(rdir->directory, &rdir->entry);
        if (!found && GetLastError() != ERROR_NO_MORE_FILES)
            rdir->read_error = true;
        return (found != 0);
    }

    rdir->next = true;
    return (rdir->directory != INVALID_HANDLE_VALUE);
}

bool retro_vfs_dirent_error_impl(libretro_vfs_implementation_dir* rdir)
{
    return rdir && rdir->read_error;
}

const char* retro_vfs_dirent_get_name_impl(libretro_vfs_implementation_dir* rdir)
{
    if (!rdir)
        return NULL;
#ifdef HAVE_SMBCLIENT
    /* The listing's own entry, lent until the next one is read */
    if (rdir->smb_handle)
       return rdir->smb_handle->entry_valid
          ? rdir->smb_handle->ent.name : NULL;
#endif
#ifdef HAVE_NFSCLIENT
    if (rdir->nfs_handle)
       return rdir->nfs_handle->ent.name;
#endif
    /* Converted once an entry, however often it is asked for */
    if (!rdir->name_valid)
    {
        if (!WideCharToMultiByte(CP_UTF8, 0, rdir->entry.cFileName,
                 -1, rdir->name_utf8, sizeof(rdir->name_utf8), NULL, NULL))
            return NULL;
        rdir->name_valid = true;
    }
    return rdir->name_utf8;
}

bool retro_vfs_dirent_is_dir_impl(libretro_vfs_implementation_dir* rdir)
{
#ifdef HAVE_SMBCLIENT
    if (rdir && rdir->smb_handle)
       return rdir->smb_is_dir;
#endif
#ifdef HAVE_NFSCLIENT
    if (rdir && rdir->nfs_handle)
       return rdir->nfs_handle->ent.type == RETRO_NFS_DIRENT_DIR;
#endif
    return (rdir->entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool retro_vfs_dirent_is_link_impl(libretro_vfs_implementation_dir *rdir)
{
   if (!rdir)
      return false;
#ifdef HAVE_SMBCLIENT
   if (rdir->smb_handle)
      return false;
#endif
#ifdef HAVE_NFSCLIENT
   if (rdir->nfs_handle)
      return false;
#endif
   return UWP_FIND_DATA_IS_LINK(&rdir->entry);
}

int retro_vfs_path_link_status_impl(const char *path)
{
   WIN32_FIND_DATAW fd;
   HANDLE h;
   wchar_t local[MAX_PATH];
   wchar_t *wide = uwp_wide_path(path, local, true);
   int status;
   if (!wide)
      return -1;
   h = FindFirstFileExFromAppW(wide, FindExInfoBasic, &fd,
         FindExSearchNameMatch, NULL, 0);
   if (h == INVALID_HANDLE_VALUE)
   {
      DWORD err = GetLastError();
      status = (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
         ? 0 : -1;
   }
   else
   {
      status = UWP_FIND_DATA_IS_LINK(&fd) ? 1 : 0;
      FindClose(h);
   }
   UWP_WIDE_PATH_FREE(wide, local);
   return status;
}

bool retro_vfs_path_is_link_impl(const char *path)
{
   return retro_vfs_path_link_status_impl(path) == 1;
}

int retro_vfs_dirent_stat_impl(libretro_vfs_implementation_dir* rdir,
        int64_t *size, int64_t *mtime)
{
    int ret = RETRO_VFS_STAT_IS_VALID;

    if (!rdir)
        return 0;
#ifdef HAVE_SMBCLIENT
    /* What the listing already holds for the entry: no request */
    if (rdir->smb_handle)
       return retro_vfs_dirent_stat_smb(rdir->smb_handle, size, mtime);
#endif
#ifdef HAVE_NFSCLIENT
    if (rdir->nfs_handle)
       return retro_vfs_dirent_stat_nfs(rdir->nfs_handle, rdir->orig_path,
             size, mtime);
#endif
    /* All of it is already in the find data: no I/O. */
    if (size)
        *size = (int64_t)(((uint64_t)rdir->entry.nFileSizeHigh << 32)
                | (uint64_t)rdir->entry.nFileSizeLow);
    if (mtime)
        *mtime = uwp_filetime_to_unix(&rdir->entry.ftLastWriteTime);
    if (rdir->entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        ret |= RETRO_VFS_STAT_IS_DIRECTORY;
    if (rdir->entry.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
        ret |= RETRO_VFS_STAT_IS_READONLY;
    return ret;
}

int retro_vfs_closedir_impl(libretro_vfs_implementation_dir* rdir)
{
    if (!rdir)
        return -1;

#ifdef HAVE_SMBCLIENT
    if (rdir->smb_handle)
    {
        retro_vfs_closedir_smb(rdir->smb_handle);
        rdir->smb_handle = NULL;
    }
#endif
#ifdef HAVE_NFSCLIENT
    if (rdir->nfs_handle)
    {
        retro_vfs_closedir_nfs(rdir->nfs_handle);
        rdir->nfs_handle = NULL;
    }
#endif

    if (rdir->directory && rdir->directory != INVALID_HANDLE_VALUE)
        FindClose(rdir->directory);

    free(rdir);
    return 0;
}

void uwp_set_acl(const wchar_t* path, const wchar_t* AccessString)
{
    PSECURITY_DESCRIPTOR SecurityDescriptor = NULL;
    EXPLICIT_ACCESSW ExplicitAccess         = { 0 };
    ACL* AccessControlCurrent               = NULL;
    ACL* AccessControlNew                   = NULL;
    SECURITY_INFORMATION SecurityInfo       = DACL_SECURITY_INFORMATION;
    PSID SecurityIdentifier                 = NULL;
    HANDLE original_file                    = CreateFileFromAppW(path,
          GENERIC_READ    | GENERIC_WRITE | WRITE_DAC,
          FILE_SHARE_READ | FILE_SHARE_WRITE,
          NULL, OPEN_EXISTING, 0, NULL);

    if (original_file != INVALID_HANDLE_VALUE)
    {
       if (
             GetSecurityInfo(
                original_file,
                SE_FILE_OBJECT,
                DACL_SECURITY_INFORMATION,
                NULL,
                NULL,
                &AccessControlCurrent,
                NULL,
                &SecurityDescriptor
                ) == ERROR_SUCCESS
          )
       {
          ConvertStringSidToSidW(AccessString, &SecurityIdentifier);
          if (SecurityIdentifier)
          {
             ExplicitAccess.grfAccessPermissions= GENERIC_READ | GENERIC_EXECUTE | GENERIC_WRITE;
             ExplicitAccess.grfAccessMode       = SET_ACCESS;
             ExplicitAccess.grfInheritance      = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
             ExplicitAccess.Trustee.TrusteeForm = TRUSTEE_IS_SID;
             ExplicitAccess.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
             ExplicitAccess.Trustee.ptstrName   = (wchar_t*)SecurityIdentifier;

             if (
                   SetEntriesInAclW(
                      1,
                      &ExplicitAccess,
                      AccessControlCurrent,
                      &AccessControlNew
                      ) == ERROR_SUCCESS
                )
                SetSecurityInfo(
                      original_file,
                      SE_FILE_OBJECT,
                      SecurityInfo,
                      NULL,
                      NULL,
                      AccessControlNew,
                      NULL
                      );
          }
       }
       if (SecurityDescriptor)
          LocalFree((HLOCAL)SecurityDescriptor);
       if (AccessControlNew)
          LocalFree((HLOCAL)AccessControlNew);
       CloseHandle(original_file);
    }
}
