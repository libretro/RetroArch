/* Copyright  (C) 2010-2020 The RetroArch team
*
* ---------------------------------------------------------------------------------------
* The following license statement only applies to this file (vfs_implementation.c).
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

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>  /* INT_MAX, LONG_MAX -- both C89 */
#include <sys/types.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#if defined(_WIN32)
#  ifdef _MSC_VER
#    define setmode _setmode
#  endif
#include <sys/stat.h>
#  ifdef _XBOX
#    include <xtl.h>
#    define INVALID_FILE_ATTRIBUTES -1
#  else

#    include <fcntl.h>
#    include <direct.h>
#    include <share.h>
#    include <windows.h>
#  endif
#    include <io.h>
#else
#  if defined(PSP)
#    include <pspiofilemgr.h>
#  endif
#  include <sys/types.h>
#  include <sys/stat.h>
#  if !defined(VITA)
#  include <dirent.h>
#  endif
#  include <unistd.h>
#  if defined(WIIU)
#  include <malloc.h>
#  endif
#endif

#include <fcntl.h>
/* uClibc (OpenDingux GCW0) declares it only under _GNU_SOURCE */
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#if defined(__linux__)
#include <linux/falloc.h>
#endif

/* TODO: Some things are duplicated but I'm really afraid of breaking other platforms by touching this */
#if defined(VITA)
#  include <unistd.h>
#  include <psp2/io/fcntl.h>
#  include <psp2/io/dirent.h>
#  include <psp2/io/stat.h>
#  include <psp2/rtc.h>
#elif !defined(_WIN32)
#  if defined(PSP)
#    include <pspiofilemgr.h>
#  endif
#  include <sys/types.h>
#  include <sys/stat.h>
#  include <dirent.h>
#  include <unistd.h>
#endif

#if defined(__QNX__) || defined(PSP)
#include <unistd.h> /* stat() is defined here */
#endif

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#ifdef __MACH__
#include <TargetConditionals.h>
#endif
#endif
#ifdef __HAIKU__
#include <kernel/image.h>
#endif
#ifndef __MACH__
#include <compat/strl.h>
#include <compat/posix_string.h>
#endif
#include <compat/strcasestr.h>
#include <retro_miscellaneous.h>
#include <encodings/utf.h>

#if defined(_WIN32)
#ifndef _XBOX
#if defined(_MSC_VER) && _MSC_VER <= 1200
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#endif
#endif
#elif defined(VITA)
#define SCE_ERROR_ERRNO_EEXIST 0x80010011
#include <psp2/io/fcntl.h>
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#else
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#endif


#if defined(PSP)
#include <pspkernel.h>
#endif

#if defined(__PS3__) || defined(__PSL1GHT__)
#define FS_SUCCEEDED 0
#define FS_TYPE_DIR 1
#ifdef __PSL1GHT__
#include <lv2/sysfs.h>
#ifndef O_RDONLY
#define O_RDONLY SYS_O_RDONLY
#endif
#ifndef O_WRONLY
#define O_WRONLY SYS_O_WRONLY
#endif
#ifndef O_CREAT
#define O_CREAT SYS_O_CREAT
#endif
#ifndef O_TRUNC
#define O_TRUNC SYS_O_TRUNC
#endif
#ifndef O_RDWR
#define O_RDWR SYS_O_RDWR
#endif
#else
#include <cell/cell_fs.h>
#ifndef O_RDONLY
#define O_RDONLY CELL_FS_O_RDONLY
#endif
#ifndef O_WRONLY
#define O_WRONLY CELL_FS_O_WRONLY
#endif
#ifndef O_CREAT
#define O_CREAT CELL_FS_O_CREAT
#endif
#ifndef O_TRUNC
#define O_TRUNC CELL_FS_O_TRUNC
#endif
#ifndef O_RDWR
#define O_RDWR CELL_FS_O_RDWR
#endif
#ifndef sysFsStat
#define sysFsStat cellFsStat
#endif
#ifndef sysFSDirent
#define sysFSDirent CellFsDirent
#endif
#ifndef sysFsOpendir
#define sysFsOpendir cellFsOpendir
#endif
#ifndef sysFsReaddir
#define sysFsReaddir cellFsReaddir
#endif
#ifndef sysFSDirent
#define sysFSDirent CellFsDirent
#endif
#ifndef sysFsClosedir
#define sysFsClosedir cellFsClosedir
#endif
#endif
#endif

#if defined(VITA)
#define FIO_S_ISDIR SCE_S_ISDIR
#endif

#if defined(__QNX__) || defined(PSP)
#include <unistd.h> /* stat() is defined here */
#endif

#if defined(_WIN32)
#if defined(_MSC_VER) && _MSC_VER >= 1400
#define ATLEAST_VC2005
#endif
#endif

#include <vfs/vfs_implementation.h>
#include <vfs/vfs_implementation_file.h>
#include <file/archive_mount.h>
#ifdef VFS_HAVE_WRITEV
#include <sys/uio.h>
#endif
#include <libretro.h>
#if defined(HAVE_MMAP)
#include <memmap.h>
#include <sys/mman.h>
#endif
#include <encodings/utf.h>
#include <compat/fopen_utf8.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#if defined(_WIN32) && !defined(_XBOX) && !defined(HAVE_MMAP) && defined(HAVE_THREADS)
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#endif

#if defined(_WIN32) && !defined(_XBOX) && !defined(HAVE_MMAP)
static void vfs_win32_readahead(libretro_vfs_implementation_file *stream,
      uint64_t pos, uint64_t len);
#ifdef HAVE_THREADS
static void vfs_win32_warm_free(void *data);
#endif
#endif

/* VFS API v5 metadata operations (read-only state, modification time)
 * are implemented on the platforms whose libc exposes chmod()/utimes()
 * with a permission model behind them, and on Win32 via attributes.
 * Everywhere else they report failure rather than pretend. */
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) \
      || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__) \
      || defined(__HAIKU__) || defined(__QNX__) || defined(ANDROID) \
      || defined(__sun__)
#define VFS_HAVE_POSIX_METADATA 1
#include <sys/time.h>
#endif

/* Bionic exposes fallocate, posix_fallocate and posix_fadvise from API 21. */
#if defined(__ANDROID__) && __ANDROID_API__ < 21
#define VFS_ANDROID_PRE_LOLLIPOP
#endif

/* fstatat(): POSIX.1-2008.  glibc, musl, bionic, the BSDs and Haiku have
 * it; QNX 6.5 does not, ORBIS's FreeBSD-derived libc does not, and on
 * Apple it arrived with the 10.10 SDK, which the PowerPC cross SDK
 * predates.  Everyone else takes the join+stat path in dirent_stat. */
#if defined(VFS_HAVE_POSIX_METADATA) && !defined(__QNX__) && !defined(ORBIS)
#if defined(__APPLE__)
#include <AvailabilityMacros.h>
#if defined(MAC_OS_X_VERSION_MIN_REQUIRED) && MAC_OS_X_VERSION_MIN_REQUIRED >= 101000
#define VFS_HAVE_FSTATAT 1
#elif !defined(MAC_OS_X_VERSION_MIN_REQUIRED) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
#define VFS_HAVE_FSTATAT 1
#endif
#else
#define VFS_HAVE_FSTATAT 1
#endif
#endif
/* clonefile(): APFS constant-time copy.  Needs the 10.12+ SDK and a
 * deployment target that has the symbol; the PowerPC and other legacy
 * SDKs have neither, and __has_include keeps them from even looking. */
#if defined(__APPLE__) && !defined(VFS_COPY_NO_FASTPATH)
#include <AvailabilityMacros.h>
#if defined(__has_include)
#if __has_include(<sys/clonefile.h>) \
      && defined(MAC_OS_X_VERSION_MIN_REQUIRED) \
      && MAC_OS_X_VERSION_MIN_REQUIRED >= 101200
#include <sys/clonefile.h>
#define VFS_HAVE_CLONEFILE 1
#endif
#endif
#endif
/* copy_file_range() through syscall(): the glibc wrapper is only
 * declared under _GNU_SOURCE, which standalone consumers of this file
 * need not define, and the raw syscall number has been in the kernel
 * headers since 4.5.  Define VFS_COPY_NO_FASTPATH to force the
 * portable loop (used by the samples to test that path on a host
 * that would otherwise never take it). */
#if defined(__linux__) && !defined(VFS_COPY_NO_FASTPATH)
#include <sys/syscall.h>
#if defined(SYS_copy_file_range)
#define VFS_HAVE_COPY_FILE_RANGE 1
#endif
#endif

/* Volume facts: statfs() where it tells the filesystem and its mount
 * flags in one call, statvfs() for the flags elsewhere */
#if defined(__linux__) && !defined(VITA) && !defined(PSP) && !defined(PS2) \
   && !defined(ORBIS)
#include <sys/vfs.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/ioctl.h>
#define VFS_VOLUME_MAGIC 1
#elif (defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) \
   || defined(__DragonFly__)) && !defined(ORBIS)
#include <sys/param.h>
#include <sys/mount.h>
#define VFS_VOLUME_NAME 1
#elif defined(__NetBSD__) || defined(__HAIKU__)
#include <sys/statvfs.h>
#define VFS_VOLUME_STATVFS 1
#endif

/* Windows FILETIME is 100 ns ticks since 1601-01-01; Unix time is
 * seconds since 1970-01-01.  Both conversions run in uint64_t so the
 * epoch offset can never be a signed-overflow UB site. */
#if defined(_WIN32)
#define VFS_FILETIME_EPOCH_DIFF   116444736000000000ULL
#define VFS_FILETIME_TICKS_PER_S  10000000ULL
static int64_t vfs_filetime_to_unix(const FILETIME *ft)
{
   uint64_t t = ((uint64_t)ft->dwHighDateTime << 32) | (uint64_t)ft->dwLowDateTime;
   if (t < VFS_FILETIME_EPOCH_DIFF)
      return -(int64_t)((VFS_FILETIME_EPOCH_DIFF - t) / VFS_FILETIME_TICKS_PER_S);
   return (int64_t)((t - VFS_FILETIME_EPOCH_DIFF) / VFS_FILETIME_TICKS_PER_S);
}

/* FILETIME covers 1601-01-01 .. ~30828 AD.  Anything outside is clamped
 * to the nearest end rather than wrapped; -unix_s is never formed, so
 * INT64_MIN is safe. */
#define VFS_FILETIME_MIN_UNIX  (-(int64_t)(VFS_FILETIME_EPOCH_DIFF / VFS_FILETIME_TICKS_PER_S))
#define VFS_FILETIME_MAX_UNIX  ((int64_t)((0x7fffffffffffffffULL - VFS_FILETIME_EPOCH_DIFF) / VFS_FILETIME_TICKS_PER_S))
static void vfs_unix_to_filetime(int64_t unix_s, FILETIME *ft)
{
   uint64_t t;
   if (unix_s <= VFS_FILETIME_MIN_UNIX)
      t = 0;
   else if (unix_s >= VFS_FILETIME_MAX_UNIX)
      t = 0x7fffffffffffffffULL;
   else if (unix_s < 0)
      t = VFS_FILETIME_EPOCH_DIFF - ((uint64_t)0 - (uint64_t)unix_s) * VFS_FILETIME_TICKS_PER_S;
   else
      t = VFS_FILETIME_EPOCH_DIFF + (uint64_t)unix_s * VFS_FILETIME_TICKS_PER_S;
   ft->dwLowDateTime  = (DWORD)(t & 0xffffffffULL);
   ft->dwHighDateTime = (DWORD)(t >> 32);
}
#endif

#ifdef HAVE_CDROM
#include <vfs/vfs_implementation_cdrom.h>
#endif

#if defined(ANDROID) && defined(HAVE_SAF)
#include <vfs/vfs_implementation_saf.h>
#endif

#ifdef HAVE_SMBCLIENT
#include "vfs_implementation_smb.h"
#endif
#ifdef HAVE_NFSCLIENT
#include "vfs_implementation_nfs.h"
#endif

#if (defined(_POSIX_C_SOURCE) && (_POSIX_C_SOURCE - 0) >= 200112) || (defined(__POSIX_VISIBLE) && __POSIX_VISIBLE >= 200112) || (defined(_POSIX_VERSION) && _POSIX_VERSION >= 200112) || (defined(__USE_LARGEFILE) && __USE_LARGEFILE) || (defined(_FILE_OFFSET_BITS) && _FILE_OFFSET_BITS == 64)
#ifndef HAVE_64BIT_OFFSETS
#define HAVE_64BIT_OFFSETS
#endif
#endif

#define RFILE_HINT_UNBUFFERED (1 << 8)
/* opened both to read and to write ("w+b", "r+b") */
#define RFILE_HINT_UPDATE     (1 << 12)
/* mapped on demand by retro_vfs_file_map_impl(): the stream owns the
 * mapping, and reads and seeks never look at it */
#define RFILE_HINT_LENT_MAP   (1 << 13)
/* written on the descriptor path since stream->size was last right: the
 * size is asked of the file when wanted (vfs_descriptor_size) rather than
 * the position before every write */
#define RFILE_HINT_SIZE_STALE (1 << 14)
/* opened to read alone: found again once a drive that was pulled out is
 * back (vfs_mend) */
#define RFILE_HINT_READ_ONLY  (1 << 15)

/* A stream on Windows NT opens a handle of its own rather than a C
 * runtime FILE, keeps its own position and buffers up to 64 KiB.
 * Reads and writes use offsets on the same handle, without a CRT lock
 * or buffer along the way. The native buffer holds what
 * was last read or a run of writes not yet in the file, never both.
 * VFS_WIN32_NO_NATIVE keeps the C runtime;
 * samples/file/vfs/vfs_native_bench.c times the two. */
#if !defined(VFS_WIN32_NO_NATIVE) && defined(_WIN32) && !defined(_XBOX) \
   && !defined(__WINRT__) && defined(VFS_HAVE_AT_HANDLE)
#define VFS_NATIVE 1
#define RFILE_HINT_WIN32_NATIVE (1 << 9)
#define RFILE_HINT_NATIVE_WRITE (1 << 10) /* opened to write */
#define RFILE_HINT_NATIVE_READ  (1 << 11) /* opened to read */
#ifndef INVALID_FILE_SIZE
#define INVALID_FILE_SIZE ((DWORD)0xFFFFFFFF)
#endif
#define VFS_NATIVE_BUF          0x10000
static int     vfs_native_flush(libretro_vfs_implementation_file *stream);
static int64_t vfs_native_write(libretro_vfs_implementation_file *stream,
      const void *s, uint64_t len);
static int64_t vfs_native_seek(libretro_vfs_implementation_file *stream,
      int64_t offset, int whence);
static int64_t vfs_native_read(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len);
#endif

/* Largest count handed to one fread/fwrite/read/write call.  bionic's
 * stdio routes counts through an int-typed callback (aborting via
 * FORTIFY above INT_MAX) and one Linux read()/write() syscall moves at
 * most MAX_RW_COUNT; both fit comfortably under 1 GiB. */
#define VFS_STDIO_IO_CHUNK_MAX (1024 * 1024 * 1024)

/* 64-bit seek on the descriptor path.
 *
 * The buffered path seeks with _fseeki64/fseeko.  The descriptor path
 * - the one RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS selects, and
 * the only one a memory-mapped file ever uses - seeked with lseek()
 * and off_t.  off_t is 32 bits on every Windows build, 64-bit ones
 * included (long is 32-bit there), and on any Unix built without
 * large-file support.  A file of 2 GiB or more therefore could not be
 * seeked, and because retro_vfs_file_open_impl() sizes a new handle by
 * seeking to its end, the failure landed on stream->size and
 * stream->mapsize at open: the whole file came back as size 0 or a
 * negative one, and the mapping was skipped.  Disc images are exactly
 * the files that cross that line.
 *
 * The width is settled at compile time, in this order:
 *
 *   Windows    SetFilePointer with the high-order dword, on the
 *              handle behind the descriptor.  Deliberately not the
 *              CRT's _lseeki64: that arrived with Visual C++ 4 and is
 *              exported by the msvcrt.dll of that era onwards, but
 *              Windows 95 shipped without an msvcrt.dll at all and
 *              which one a 9x box ended up with came down to what an
 *              installer happened to drop there.  SetFilePointer has
 *              no such history - it is the original Win32 seek, in
 *              kernel32 since NT 3.1 and Windows 95 RTM, and it is
 *              what the CRT's own _lseeki64 calls underneath.  (Not
 *              SetFilePointerEx, which is XP and up and would be the
 *              one call here that 9x could not make.)  The Xbox XDKs
 *              have it too, alongside the _get_osfhandle this file
 *              already uses for the Win32 mapping path, so no console
 *              needs a case of its own.  Note that on the original
 *              Xbox the buffered path is stuck at 32 bits regardless:
 *              that CRT has fseek(long) and no _fseeki64, so a large
 *              file there is reachable only through this path.
 *
 *              INVALID_SET_FILE_POINTER is also a legitimate low
 *              dword for a file this size, hence the SetLastError
 *              dance rather than a bare comparison.
 *
 *              Store/UWP targets, where SetFilePointer is outside the
 *              app API partition, take _lseeki64 instead - every CRT
 *              new enough to build for that target has it.
 *
 *   Android    lseek64.  Bionic declares it in <unistd.h> at every
 *              API level with no feature macro required, which is the
 *              point: _FILE_OFFSET_BITS=64 is not usable on Android
 *              before API 24, where asking for it removes mmap() from
 *              the ABI rather than widening it.
 *
 *   otherwise  lseek with off_t, whose width is the build's business
 *              and not this file's.  An earlier version of this tried
 *              to widen it here by defining _FILE_OFFSET_BITS and
 *              _LARGEFILE64_SOURCE above the includes, which was wrong
 *              twice: this file is #included into griffin.c as the
 *              424th member of that translation unit, so "before every
 *              header" is not a promise it can keep, and the macros it
 *              set were read further down as capability tests -
 *              _LARGEFILE64_SOURCE selecting struct stat64/stat64(),
 *              which 3DS, PSP, DJGPP and Darwin do not have, and
 *              _FILE_OFFSET_BITS forcing HAVE_64BIT_OFFSETS and its
 *              fseeko/ftello onto every non-Windows target.  A build
 *              wanting a wider off_t passes -D_FILE_OFFSET_BITS=64
 *              itself, which is the only place it can be set
 *              consistently for a whole program anyway.  Where off_t
 *              is narrow, an offset it cannot represent is refused
 *              here rather than silently truncated.
 */
/* 64-bit seek on the buffered path.
 *
 * The existing ladder asked for _fseeki64 only under ATLEAST_VC2005
 * (an _MSC_VER test, so never true for MinGW) and otherwise for
 * fseeko under HAVE_64BIT_OFFSETS, whose POSIX feature macros no
 * Windows toolchain defines by itself.  A MinGW build that did not
 * happen to pass -D_FILE_OFFSET_BITS=64 therefore fell all the way
 * through to fseek(fp, (long)offset, whence) and could not seek a
 * stream past 2 GiB - the same failure as the descriptor path, in the
 * path callers reach without asking for any hint at all.  Measured on
 * an unfixed tree, both Windows targets: size -1073741824, seeks
 * failing, tell reporting the truncation.
 *
 * Windows tiers, widest provenance last:
 *
 *   _fseeki64      MSVC 2005 and up, and MinGW/MinGW-w64, which
 *                  declare it and import it from msvcrt.
 *   fgetpos/       C89, in every CRT that has ever existed, including
 *   fsetpos        the 2002 Xbox one - and on Windows fpos_t is a
 *                  64-bit scalar (__int64) rather than the struct the
 *                  standard permits, so it carries the whole range.
 *                  This is the tier VC6 and the Xbox XDK land on.
 *                  SEEK_END needs a length, taken from the handle
 *                  with GetFileSize rather than from a CRT call, for
 *                  the same reason SetFilePointer was chosen below.
 *   fseek          Anything else: unchanged behaviour, with an
 *                  unrepresentable offset refused rather than
 *                  silently truncated.
 */
#if defined(_WIN32)
#if defined(ATLEAST_VC2005) || defined(__MINGW32__)
#define RETRO_VFS_HAVE_FSEEKI64 1
#elif !defined(__STDC__) && defined(_INTEGRAL_MAX_BITS) && _INTEGRAL_MAX_BITS >= 64
#define RETRO_VFS_HAVE_FPOS64 1
#endif
#endif

#if defined(_WIN32) && !defined(RETRO_VFS_HAVE_FSEEKI64) && defined(RETRO_VFS_HAVE_FPOS64)
static int64_t retro_vfs_fp_length64(FILE *fp)
{
   HANDLE h;
   DWORD  lo, hi = 0;

   fflush(fp);
   h = (HANDLE)_get_osfhandle(_fileno(fp));
   if (h == INVALID_HANDLE_VALUE)
      return -1;

   SetLastError(NO_ERROR);
   lo = GetFileSize(h, &hi);
   if (lo == INVALID_FILE_SIZE && GetLastError() != NO_ERROR)
      return -1;

   return (int64_t)(((uint64_t)hi << 32) | (uint64_t)lo);
}
#endif

static int retro_vfs_fp_seek64(FILE *fp, int64_t offset, int whence)
{
#if defined(RETRO_VFS_HAVE_FSEEKI64)
   return _fseeki64(fp, offset, whence);
#elif defined(RETRO_VFS_HAVE_FPOS64)
   fpos_t pos;

   switch (whence)
   {
      case SEEK_SET:
         break;
      case SEEK_CUR:
         if (fgetpos(fp, &pos) != 0)
            return -1;
         offset += (int64_t)pos;
         break;
      case SEEK_END:
         {
            const int64_t len = retro_vfs_fp_length64(fp);
            if (len < 0)
               return -1;
            offset += len;
         }
         break;
      default:
         return -1;
   }

   if (offset < 0)
      return -1;
   pos = (fpos_t)offset;
   return fsetpos(fp, &pos) == 0 ? 0 : -1;
#elif defined(HAVE_64BIT_OFFSETS)
   return fseeko(fp, (off_t)offset, whence);
#else
   if (sizeof(long) < sizeof(int64_t))
   {
      if (     offset >  (int64_t)LONG_MAX
            || offset < -(int64_t)LONG_MAX - 1)
         return -1;
   }
   return fseek(fp, (long)offset, whence) != 0 ? -1 : 0;
#endif
}

static int64_t retro_vfs_fp_tell64(FILE *fp)
{
#if defined(RETRO_VFS_HAVE_FSEEKI64)
   return _ftelli64(fp);
#elif defined(RETRO_VFS_HAVE_FPOS64)
   fpos_t pos;
   if (fgetpos(fp, &pos) != 0)
      return -1;
   return (int64_t)pos;
#elif defined(HAVE_64BIT_OFFSETS)
   return ftello(fp);
#else
   return ftell(fp);
#endif
}

/* Before acting on a stdio stream's descriptor: the writes stdio holds
 * into the file, the stream's position returned for the caller to seek
 * back to after, which drops what was read ahead. ftell counts that
 * read-ahead on every C runtime; fflush writes what is held, though on
 * msvcrt it drops the read-ahead without seeking back, and glibc's fseek
 * to where the stream already is can keep a buffer it then serves reads
 * from - so neither alone. -1 when the stream cannot. */
static int64_t retro_vfs_fp_settle(FILE *fp)
{
   int64_t pos = retro_vfs_fp_tell64(fp);
   if (pos < 0 || fflush(fp) != 0)
      return -1;
   return pos;
}

/* A descriptor is read and seeked on the handle under it, both or
 * neither: a C runtime (Wine's) remembers that _read() met the end, and
 * goes on returning 0 after a seek it did not make itself. */
#if defined(_WIN32) && (!defined(WINAPI_FAMILY) || defined(_CRT_USE_WINAPI_FAMILY_DESKTOP_APP))
#define VFS_FD_HANDLE 1
#endif

static int64_t retro_vfs_fd_seek64(int fd, int64_t offset, int whence)
{
#ifdef VFS_FD_HANDLE
   HANDLE h = (HANDLE)_get_osfhandle(fd);
   LONG   hi;
   DWORD  lo;
   DWORD  method;

   if (h == INVALID_HANDLE_VALUE)
      return -1;

   switch (whence)
   {
      case SEEK_SET:
         method = FILE_BEGIN;
         break;
      case SEEK_CUR:
         method = FILE_CURRENT;
         break;
      case SEEK_END:
         method = FILE_END;
         break;
      default:
         return -1;
   }

   /* Two's complement split: a negative offset relative to CURRENT or
    * END arrives as a sign-extended high dword, which is what
    * SetFilePointer's signed PLONG wants. */
   hi = (LONG)(offset >> 32);
   SetLastError(NO_ERROR);
   lo = SetFilePointer(h, (LONG)(DWORD)(offset & 0xFFFFFFFFu), &hi, method);
   if (lo == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR)
      return -1;

   return (int64_t)(((uint64_t)(DWORD)hi << 32) | (uint64_t)lo);
#elif defined(_WIN32)
   return (int64_t)_lseeki64(fd, (__int64)offset, whence);
#elif defined(__ANDROID__)
   return (int64_t)lseek64(fd, (off64_t)offset, whence);
#elif defined(VITA)
   /* SCE_SEEK_SET/CUR/END are 0/1/2, the same values as SEEK_*. */
   {
      SceOff pos = sceIoLseek(fd, (SceOff)offset, whence);
      return (pos < 0) ? -1 : (int64_t)pos;
   }
#else
   /* Compile-time: the cast is lossless exactly when off_t is wide
    * enough, and the guard costs nothing when it is (the comparison
    * folds away). */
   if (sizeof(off_t) < sizeof(int64_t))
   {
      if (     offset >  (int64_t)LONG_MAX
            || offset < -(int64_t)LONG_MAX - 1)
         return -1;
   }
   return (int64_t)lseek(fd, (off_t)offset, whence);
#endif
}

/* Keeps a cold path that needs a PATH_MAX_LENGTH scratch buffer out of
 * a caller that would otherwise not need a frame at all. Under -Os the
 * compiler is already optimizing for size and the forced outlining only
 * buys a call, so it is disabled there. */
#if defined(__OPTIMIZE_SIZE__)
#define VFS_NOINLINE
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define VFS_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define VFS_NOINLINE __declspec(noinline)
#else
#define VFS_NOINLINE
#endif

#ifdef HAVE_CDROM
static int path_is_cdrom(const char *p)
{
   return (p
         && p[0] == 'c' && p[1] == 'd' && p[2] == 'r'
         && p[3] == 'o' && p[4] == 'm' && p[5] == ':'
         && p[6] == '/' && p[7] == '/' && p[8] != '\0');
}
#endif

#ifdef VFS_HAVE_MTP
static bool path_is_mtp(const char *path)
{
   return path && !strncmp(path, "mtp://", 6);
}

#endif
#ifdef HAVE_SMBCLIENT
static int path_is_smb(const char *p)
{
   return (p
         && p[0] == 's' && p[1] == 'm' && p[2] == 'b'
         && p[3] == ':' && p[4] == '/' && p[5] == '/');
}
#endif
#ifdef HAVE_NFSCLIENT
static int path_is_nfs(const char *p)
{
   return (p
         && p[0] == 'n' && p[1] == 'f' && p[2] == 's'
         && p[3] == ':' && p[4] == '/' && p[5] == '/'
         && p[6] != '\0');
}
#endif

#if defined(ANDROID) && defined(HAVE_SAF)
static int path_is_saf(const char *p)
{
   return (p
         && p[0] == 's' && p[1] == 'a' && p[2] == 'f'
         && p[3] == ':' && p[4] == '/' && p[5] == '/'
         && p[6] != '\0');
}

/* Match through the separator so a longer tree cannot match a prefix. */
static const char *vfs_saf_shared_suffix(const char *src, const char *suffix,
      const char *dst)
{
   size_t prefix = (size_t)(suffix - src);
   return src[prefix - 1] == '/' && !strncmp(src, dst, prefix)
      ? dst + prefix : NULL;
}
#endif

int64_t retro_vfs_file_seek_internal(
      libretro_vfs_implementation_file *stream,
      int64_t offset, int whence)
{
   if (!stream)
      return -1;

#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
      return vfs_native_seek(stream, offset, whence);
#endif
   if ((stream->hints & RFILE_HINT_UNBUFFERED) == 0)
   {
#ifdef HAVE_CDROM
      if (stream->scheme == VFS_SCHEME_CDROM)
         return retro_vfs_file_seek_cdrom(stream, offset, whence);
#endif
#ifdef VFS_HAVE_MTP
      if (stream->scheme == VFS_SCHEME_MTP)
         return vfs_mtp_seek(stream->mtp, offset, whence);
#endif
#ifdef HAVE_SMBCLIENT
      if (stream->scheme == VFS_SCHEME_SMB)
         return retro_vfs_file_seek_smb(stream, offset, whence);
#endif
#ifdef HAVE_NFSCLIENT
      if (stream->scheme == VFS_SCHEME_NFS)
         return retro_vfs_file_seek_nfs(stream, offset, whence);
#endif
      if (retro_vfs_fp_seek64(stream->fp, offset, whence) != 0)
      {
         stream->stdio_pos = -1;
         return -1;
      }
      if (whence == SEEK_SET)
         stream->stdio_pos = offset;
      else if (whence == SEEK_CUR && stream->stdio_pos >= 0)
         stream->stdio_pos += offset;
      else
         stream->stdio_pos = -1;
      return 0;
   }
#ifdef VFS_HAVE_FILE_MAPPING
   /* Need to check stream->mapped because this function is
    * called in filestream_open() */
   if (stream->mapped && (stream->hints &
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS))
   {
      /* fseek() returns error on under/overflow but
       * allows cursor > EOF for
       read-only file descriptors. */
      /* The file position must never be negative. */
      switch (whence)
      {
         case SEEK_SET:
            if (offset < 0)
               return -1;

            stream->mappos = offset;
            break;

         case SEEK_CUR:
            if ((int64_t)stream->mappos + offset < 0)
              return -1;

            stream->mappos += offset;
            break;

         case SEEK_END:
            /* RETRO_VFS_SEEK_POSITION_END states offset should be negative.
             * However, this is impractical because we would be forcing the
             * end of file to always be off by one.
             */
            if (offset > 0 || (int64_t)stream->mapsize + offset < 0)
               return -1;

            stream->mappos = stream->mapsize + offset;
            break;
      }
      return 0;
   }
#endif

   return retro_vfs_fd_seek64(stream->fd, offset, whence) == -1 ? -1 : 0;
}

/* The first aside name of @path (fill_pathname_aside()) that
 * does not exist.  NULL when all do, or on OOM. */
static char *retro_vfs_free_aside_name(const char *path)
{
   unsigned n;
   size_t aside_size = strlen(path) + PATH_ASIDE_SUFFIX_SIZE;
   char  *aside      = (char*)malloc(aside_size);

   if (!aside)
      return NULL;
   for (n = 1; fill_pathname_aside(aside, path, n, aside_size); n++)
      if (!retro_vfs_stat_impl(aside, NULL))
         return aside;
   free(aside);
   return NULL;
}

/* iOS can refuse to open an existing file for writing with EEXIST.
 * The file is moved aside for the reopen, removed once that succeeds
 * and put back if it fails. */
static FILE *retro_vfs_file_reopen_aside(const char *path,
      const char *mode_str)
{
   FILE *fp    = NULL;
   char *aside = retro_vfs_free_aside_name(path);

   if (!aside)
      return NULL;
   if (retro_vfs_file_rename_impl(path, aside) == 0)
   {
      if ((fp = (FILE*)fopen_utf8(path, mode_str)))
         retro_vfs_file_remove_impl(aside);
      else
         retro_vfs_file_rename_impl(aside, path);
   }
   free(aside);
   return fp;
}

/**
 * retro_vfs_file_open_impl:
 * @path               : path to file
 * @mode               : file mode to use when opening (read/write)
 * @hints              :
 *
 * Opens a file for reading or writing, depending on the requested mode.
 * Returns a pointer to an RFILE if opened successfully, otherwise NULL.
 **/

#if defined(_WIN32) && !defined(_XBOX)
/* The drive type of a path's drive letter (X:\ or \\?\X:\), or that
 * of a share's (\\server\...) */
static uint8_t vfs_volume_kind(const char *path)
{
   char root[4];
   if (!path)
      return 0;
   if (     (path[0] == '\\' || path[0] == '/')
         && (path[1] == '\\' || path[1] == '/')
         && path[2] == '?' && (path[3] == '\\' || path[3] == '/'))
      path += 4;
   else if (  (path[0] == '\\' || path[0] == '/')
         &&   (path[1] == '\\' || path[1] == '/')
         && path[2] && path[2] != '.' && path[2] != '?')
      return RETRO_VFS_VOLUME_REMOTE;
   if (     !(     (path[0] >= 'A' && path[0] <= 'Z')
               ||  (path[0] >= 'a' && path[0] <= 'z'))
         || path[1] != ':' || (path[2] != '\\' && path[2] != '/'))
      return 0;
   root[0] = path[0];
   root[1] = ':';
   root[2] = '\\';
   root[3] = '\0';
   switch (GetDriveTypeA(root))
   {
      case DRIVE_FIXED:     return RETRO_VFS_VOLUME_FIXED;
      case DRIVE_REMOVABLE:
      case DRIVE_CDROM:     return RETRO_VFS_VOLUME_REMOVABLE;
      case DRIVE_REMOTE:    return RETRO_VFS_VOLUME_REMOTE;
      case DRIVE_RAMDISK:   return RETRO_VFS_VOLUME_RAM;
      default:              break;
   }
   return 0;
}
#endif

/* A mapped file whose drive is pulled out, or that is cut short, faults
 * where it is touched next, and that ends the process with the game in it.
 * The pages that are no more are replaced with zeros there and then, and
 * the file says from then on that it cannot be read.
 *
 * In the frontend only: a core may be unloaded, and its handler with it. */
#if defined(VFS_HAVE_FILE_MAPPING) && defined(HAVE_MMAP) \
   && defined(RARCH_INTERNAL) && defined(RETRO_ATOMIC_HAS_PTR) \
   && (defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) \
      || defined(__NetBSD__) || defined(__OpenBSD__))
#define VFS_MAP_GUARD
#include <signal.h>
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#define VFS_MAP_GUARDS 64

struct vfs_map_guard
{
   retro_atomic_int_t claimed;
   retro_atomic_ptr_t base;     /* NULL while it is not to be looked at */
   size_t             size;
   retro_atomic_int_t lost;
};

static struct vfs_map_guard vfs_map_guards[VFS_MAP_GUARDS];
static retro_atomic_int_t   vfs_map_guard_installed;
static struct sigaction     vfs_map_old_bus;
static size_t               vfs_map_page;

/* Nothing but what a signal handler may do */
static void vfs_map_on_fault(int sig, siginfo_t *si, void *ctx)
{
   unsigned  i;
   int       err  = errno;
   uintptr_t addr = (uintptr_t)si->si_addr;
   for (i = 0; i < VFS_MAP_GUARDS; i++)
   {
      struct vfs_map_guard *g = &vfs_map_guards[i];
      uintptr_t base = (uintptr_t)retro_atomic_load_acquire_ptr(&g->base);
      if (base && addr >= base && addr - base < g->size)
      {
         /* to the end of it: what follows is no more there than this */
         uintptr_t at = addr & ~(uintptr_t)(vfs_map_page - 1);
         retro_atomic_store_release_int(&g->lost, 1);
         if (mmap((void*)at, g->size - (at - base), PROT_READ,
                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED)
            break;
         errno = err;
         return;
      }
   }
   errno = err;
   if ((vfs_map_old_bus.sa_flags & SA_SIGINFO) && vfs_map_old_bus.sa_sigaction)
      vfs_map_old_bus.sa_sigaction(sig, si, ctx);
   else if (   vfs_map_old_bus.sa_handler != SIG_DFL
            && vfs_map_old_bus.sa_handler != SIG_IGN)
      vfs_map_old_bus.sa_handler(sig);
   else /* it faults again, and for good */
      signal(sig, SIG_DFL);
}

static int vfs_map_guard_add(void *base, uint64_t size)
{
   unsigned i;
   if (retro_atomic_cas_int(&vfs_map_guard_installed, 0, 1))
   {
      struct sigaction sa;
      long page = sysconf(_SC_PAGESIZE);
      vfs_map_page = page > 0 ? (size_t)page : 4096;
      memset(&sa, 0, sizeof(sa));
      sigemptyset(&sa.sa_mask);
      sa.sa_sigaction = vfs_map_on_fault;
      sa.sa_flags     = SA_SIGINFO | SA_NODEFER;
      if (sigaction(SIGBUS, &sa, &vfs_map_old_bus) == 0)
         retro_atomic_store_release_int(&vfs_map_guard_installed, 2);
   }
   if (retro_atomic_load_acquire_int(&vfs_map_guard_installed) != 2)
      return 0;
   for (i = 0; i < VFS_MAP_GUARDS; i++)
   {
      struct vfs_map_guard *g = &vfs_map_guards[i];
      if (!retro_atomic_cas_int(&g->claimed, 0, 1))
         continue;
      g->size = (size_t)size;
      retro_atomic_store_release_int(&g->lost, 0);
      retro_atomic_store_release_ptr(&g->base, base);
      return (int)i + 1;
   }
   return 0;
}

static void vfs_map_guard_drop(int guard)
{
   if (!guard)
      return;
   retro_atomic_store_release_ptr(&vfs_map_guards[guard - 1].base, NULL);
   retro_atomic_store_release_int(&vfs_map_guards[guard - 1].claimed, 0);
}

static INLINE bool vfs_map_lost(const libretro_vfs_implementation_file *stream)
{
   return stream->map_guard && retro_atomic_load_acquire_int(
         &vfs_map_guards[stream->map_guard - 1].lost);
}
#else
#define vfs_map_guard_add(base, size) 0
#define vfs_map_guard_drop(guard)     ((void)0)
#define vfs_map_lost(stream)          false
#endif

/* Where positional I/O is had: see retro_vfs_file_read_at_impl.
 * pread()/pwrite() are POSIX.1-2001 and on every Unix host whether or
 * not the build maps files (Android's does not), so the hosts are named
 * here rather than read off HAVE_MMAP. The PS4 toolchain is FreeBSD-
 * derived and named out. */
#if defined(VFS_HAVE_FILE_MAPPING) && defined(HAVE_MMAP) && !defined(_WIN32)
#define VFS_POSITIONAL_POSIX 1
#elif (defined(__linux__) || defined(__ANDROID__) || defined(__APPLE__) \
      || defined(__FreeBSD__) || defined(__NetBSD__) \
      || defined(__OpenBSD__) || defined(__DragonFly__) \
      || defined(__HAIKU__) || defined(__QNX__) || defined(__sun)) \
   && !defined(ORBIS) && !defined(__ORBIS__) && !defined(__PS4__) \
   && !defined(__EMSCRIPTEN__)
#define VFS_POSITIONAL_POSIX 1
#elif defined(VFS_HAVE_AT_HANDLE) && !defined(_XBOX) && !defined(__WINRT__)
/* Every NT, whatever _WIN32_WINNT the build names: the second handle
 * is found at run time (vfs_positional_handle) */
#define VFS_POSITIONAL_WIN32 1
#endif
/* A glibc-derived C library declares pread() only under UNIX98 or
 * POSIX.1-2008, which the profile in force may not ask for (uClibc on
 * OpenDingux GCW0); positional I/O then reports -1 and the caller seeks */
#if defined(VFS_POSITIONAL_POSIX) && defined(__GLIBC__) \
   && !defined(__USE_UNIX98) && !defined(__USE_XOPEN2K8)
#undef VFS_POSITIONAL_POSIX
#endif

#if defined(VFS_POSITIONAL_POSIX) && defined(F_DUPFD)
#define VFS_MEND_POSIX
#endif

static retro_vfs_gone_cb_t vfs_gone_cb;
static retro_atomic_int_t  vfs_gone_told;

void retro_vfs_set_gone_cb(retro_vfs_gone_cb_t cb)
{
   vfs_gone_cb = cb;
}

/* Once for all the files of a drive */
static void vfs_gone_set(libretro_vfs_implementation_file *stream, int gone)
{
   if (stream->gone == gone)
      return;
   stream->gone = gone;
   if (vfs_gone_cb && retro_atomic_cas_int(&vfs_gone_told, !gone, gone))
      vfs_gone_cb(stream->orig_path, !gone);
}

#if defined(VFS_MEND_POSIX) || defined(VFS_NATIVE)
static bool vfs_mendable(const libretro_vfs_implementation_file *stream)
{
   return stream->scheme == VFS_SCHEME_NONE && stream->orig_path
      && (stream->hints & RFILE_HINT_READ_ONLY)
      && !(stream->hints & RETRO_VFS_FILE_ACCESS_HINT_IMPL_STABLE);
}
#endif

#ifdef VFS_MEND_POSIX
/* A read of @stream failed with @err, or what it has mapped is gone. Opens
 * the same file again in the place of its descriptor, whose offset it takes
 * over: whatever is above it, stdio's buffer say, goes on as it was. False
 * where the drive is not back, or the file is another one now. */
static bool vfs_mend(libretro_vfs_implementation_file *stream, int err)
{
   struct stat was, now;
   int64_t     at;
   int         old, fd;
   int         oflags = O_RDONLY;
   switch (err)
   {
      case EIO:
      case ENXIO:
      case ENODEV:
#ifdef ESTALE
      case ESTALE:
#endif
      case ENOTCONN:
         break;
      default:
         return false;
   }
   if (!vfs_mendable(stream))
      return false;
   old = (stream->hints & RFILE_HINT_UNBUFFERED) ? stream->fd
      : (stream->fp ? fileno(stream->fp) : -1);
#ifdef O_CLOEXEC
   oflags |= O_CLOEXEC;
#endif
   if (old < 0 || (fd = open(stream->orig_path, oflags)) < 0)
   {
      if (old >= 0)
         vfs_gone_set(stream, 1);
      return false;
   }
   at = retro_vfs_fd_seek64(old, 0, SEEK_CUR);
   if (     fstat(fd, &now) != 0
         || !S_ISREG(now.st_mode)
         || (int64_t)now.st_size != stream->size
         /* what is kept of the old one after its drive is gone */
         || (     fstat(old, &was) == 0
               && (int64_t)was.st_size == stream->size
               && was.st_mtime != now.st_mtime)
         || at < 0
         || retro_vfs_fd_seek64(fd, at, SEEK_SET) != at
         || dup2(fd, old) != old)
   {
      close(fd);
      return false;
   }
   close(fd);
#ifdef FD_CLOEXEC
   fcntl(old, F_SETFD, FD_CLOEXEC);
#endif
#ifdef VFS_MAP_GUARD
   if (vfs_map_lost(stream))
   {
      if (mmap(stream->mapped, (size_t)stream->mapsize, PROT_READ,
               MAP_SHARED | MAP_FIXED, old, 0) == MAP_FAILED)
         return false;
      retro_atomic_store_release_int(
            &vfs_map_guards[stream->map_guard - 1].lost, 0);
   }
#endif
   return true;
}
#else
#define vfs_mend(stream, err) false
#endif

#ifdef VFS_POSITIONAL_WIN32
/* @len bytes read into, or written from, @s at @offset of @h: with @ev
 * NULL a synchronous handle, its file pointer left to whatever ReadFile
 * makes of it; else an overlapped one, a call that goes pending waited
 * out on @ev. The bytes moved, short at the end of the file, or -1
 * when none could be. */
static int64_t vfs_win32_io(HANDLE h, HANDLE ev, void *s, uint64_t len,
      uint64_t offset, bool write)
{
   uint8_t *p     = (uint8_t*)s;
   uint64_t total = 0;
   while (len != 0)
   {
      OVERLAPPED ov;
      DWORD    _did   = 0;
      DWORD    _chunk = (len > 0x40000000u) ? 0x40000000u : (DWORD)len;
      uint64_t where  = offset + total;
      BOOL     ok;
      ov.Internal     = 0;
      ov.InternalHigh = 0;
      ov.Offset       = (DWORD)(where & 0xffffffffu);
      ov.OffsetHigh   = (DWORD)(where >> 32);
      ov.hEvent       = ev;
      ok = write ? WriteFile(h, p, _chunk, &_did, &ov)
                 : ReadFile(h, p, _chunk, &_did, &ov);
      if (!ok && ev && GetLastError() == ERROR_IO_PENDING)
         ok = GetOverlappedResult(h, &ov, &_did, TRUE);
      if (!ok)
      {
         if (!write && GetLastError() == ERROR_HANDLE_EOF)
            break;
         return (total != 0) ? (int64_t)total : -1;
      }
      if (_did == 0)
      {
         if (write)
            return (total != 0) ? (int64_t)total : -1;
         break;
      }
      total += _did;
      p     += _did;
      len   -= _did;
   }
   return (int64_t)total;
}
#endif

#if defined(_WIN32) && !defined(_XBOX) && (defined(VFS_NATIVE) \
   || defined(VFS_POSITIONAL_WIN32) || !defined(LEGACY_WIN32) \
   || defined(LEGACY_WIN32_RUNTIME))
/* Room for a path in UTF-16 on the stack: MAX_PATH, so that a call
 * takes little of a thread's stack, and every path but a long one fits */
#define VFS_WIDE_STACK MAX_PATH

static void vfs_wide_free(wchar_t *wide, const wchar_t *buf)
{
   if (wide && wide != buf)
      free(wide);
}
#endif

#ifdef VFS_NATIVE
enum vfs_native_result
{
   VFS_NATIVE_RETRY,
   VFS_NATIVE_OPENED,
   VFS_NATIVE_MISSING
};

/* Write streams as the C runtime opens them - "wb" and "w+b" create or
 * truncate, "r+b" opens what is there - shared for reading and writing
 * as it shares them; a read-only one also lets the file be renamed or
 * deleted under it. Opened to read as well as write, so reads at offsets
 * go through the handle itself. */
static enum vfs_native_result vfs_native_open(
      libretro_vfs_implementation_file *stream,
      const char *path, unsigned mode)
{
   wchar_t  wide_buf[VFS_WIDE_STACK];
   wchar_t *wide;
   HANDLE   h;
   DWORD    hi = 0, lo;
   char    *buf     = NULL;
   bool     write   = mode != RETRO_VFS_FILE_ACCESS_READ;
   DWORD    access  = write ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ;
   DWORD    share   = write ? (FILE_SHARE_READ | FILE_SHARE_WRITE)
      : (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
   DWORD    create  = ((mode & RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING)
         || !write) ? OPEN_EXISTING : CREATE_ALWAYS;
   /* NT only: 9x's ReadFile takes no offset on a file */
   if (     (GetVersion() & 0x80000000u)
         || !(wide = utf8_to_utf16_string_buf_or_alloc(path, wide_buf, VFS_WIDE_STACK)))
      return VFS_NATIVE_RETRY;
   h = CreateFileW(wide, access, share, NULL, create, FILE_ATTRIBUTE_NORMAL,
         NULL);
   if (h == INVALID_HANDLE_VALUE)
   {
      /* The wide CRT would repeat the same lookup on a missing read,
       * including the loose override probe for every mounted asset. */
#if !defined(LEGACY_WIN32) && !defined(LEGACY_WIN32_RUNTIME)
      DWORD error = GetLastError();
      if (!write && (error == ERROR_FILE_NOT_FOUND
                  || error == ERROR_PATH_NOT_FOUND))
      {
         vfs_wide_free(wide, wide_buf);
         return VFS_NATIVE_MISSING;
      }
#endif
      vfs_wide_free(wide, wide_buf);
      return VFS_NATIVE_RETRY;
   }
   vfs_wide_free(wide, wide_buf);
   lo = GetFileSize(h, &hi);
   if (     (lo == INVALID_FILE_SIZE && GetLastError() != NO_ERROR)
         || (write && !(buf = (char*)malloc(VFS_NATIVE_BUF))))
   {
      CloseHandle(h);
      return VFS_NATIVE_RETRY;
   }
   stream->fh        = h;
   stream->buf       = buf;
   stream->size      = (int64_t)(((uint64_t)hi << 32) | lo);
   stream->npos      = 0;
   stream->nbuf_at   = 0;
   stream->nbuf_len  = 0;
   stream->nbuf_capacity = VFS_NATIVE_BUF;
   stream->nerr      = 0;
   stream->ndirty    = 0;
   stream->hints    |= RFILE_HINT_WIN32_NATIVE;
   /* "wb" alone is the one the C runtime will not read from */
   if (mode != RETRO_VFS_FILE_ACCESS_WRITE)
      stream->hints |= RFILE_HINT_NATIVE_READ;
   if (write)
      stream->hints |= RFILE_HINT_NATIVE_WRITE;
   return VFS_NATIVE_OPENED;
}

/* The run of writes the buffer holds, into the file in one call. The
 * buffer then holds those bytes as read; a run that does not all go in
 * is dropped, and the stream's error set. */
static int vfs_native_flush(libretro_vfs_implementation_file *stream)
{
   int64_t put;
   if (!stream->ndirty)
      return 0;
   stream->ndirty = 0;
   if (!stream->nbuf_len)
      return 0;
   put = vfs_win32_io(stream->fh, NULL, stream->buf, stream->nbuf_len,
         stream->nbuf_at, true);
   if (put == (int64_t)stream->nbuf_len)
      return 0;
   stream->nbuf_len = 0;
   stream->nerr     = 1;
   return -1;
}

/* Into the buffer where the write carries on from the run it holds,
 * else the run goes to the file and a new one starts here; a write as
 * large as the buffer goes straight to the file. */
static int64_t vfs_native_write(libretro_vfs_implementation_file *stream,
      const void *s, uint64_t len)
{
   const uint8_t *p     = (const uint8_t*)s;
   uint64_t       total = 0;
   if (!(stream->hints & RFILE_HINT_NATIVE_WRITE))
   {
      stream->nerr = 1;
      return -1;
   }
   while (len != 0)
   {
      uint64_t at = stream->npos;
      if (     stream->ndirty
            && at == stream->nbuf_at + stream->nbuf_len
            && stream->nbuf_len < VFS_NATIVE_BUF)
      {
         size_t n = VFS_NATIVE_BUF - stream->nbuf_len;
         if ((uint64_t)n > len)
            n = (size_t)len;
         memcpy(stream->buf + stream->nbuf_len, p, n);
         stream->nbuf_len += n;
         stream->npos     += n;
         p                += n;
         total            += n;
         len              -= n;
         continue;
      }
      if (vfs_native_flush(stream) != 0)
         break;
      /* what was read from the buffer may be where this lands */
      stream->nbuf_len = 0;
      if (len >= VFS_NATIVE_BUF)
      {
         int64_t put = vfs_win32_io(stream->fh, NULL, (void*)p, len, at,
               true);
         if (put > 0)
         {
            stream->npos += (uint64_t)put;
            total        += (uint64_t)put;
            len          -= (uint64_t)put;
         }
         break;
      }
      stream->ndirty  = 1;
      stream->nbuf_at = at;
   }
   if ((int64_t)stream->npos > stream->size)
      stream->size = (int64_t)stream->npos;
   if (len != 0)
   {
      stream->nerr = 1;
      if (total == 0)
         return -1;
   }
   return (int64_t)total;
}

/* As fseek: anywhere from 0, past the end included. The end counts the
 * writes the buffer holds. */
static int64_t vfs_native_seek(libretro_vfs_implementation_file *stream,
      int64_t offset, int whence)
{
   int64_t base;
   switch (whence)
   {
      case SEEK_SET:
         base = 0;
         break;
      case SEEK_CUR:
         base = (int64_t)stream->npos;
         break;
      case SEEK_END:
         {
            DWORD hi = 0, lo = GetFileSize(stream->fh, &hi);
            if (lo == INVALID_FILE_SIZE && GetLastError() != NO_ERROR)
               return -1;
            base = (int64_t)(((uint64_t)hi << 32) | lo);
            if (     stream->ndirty
                  && (int64_t)(stream->nbuf_at + stream->nbuf_len) > base)
               base = (int64_t)(stream->nbuf_at + stream->nbuf_len);
         }
         break;
      default:
         return -1;
   }
   if (     (offset < 0 && base + offset < 0)
         || (offset > 0 && base > INT64_MAX - offset))
      return -1;
   stream->npos = (uint64_t)(base + offset);
   return 0;
}

/* After a read that failed: as vfs_mend(), with a handle in the place of
 * the one before. That one is kept until the file is closed: another
 * thread may be at a read of it. */
static bool vfs_native_mend(libretro_vfs_implementation_file *stream)
{
   wchar_t  wide_buf[VFS_WIDE_STACK];
   wchar_t *wide;
   HANDLE   h;
   FILETIME was, now;
   DWORD    hi = 0, lo;
   switch (GetLastError())
   {
      case ERROR_NOT_READY:
      case ERROR_GEN_FAILURE:
      case ERROR_WRONG_DISK:
      case ERROR_BAD_NETPATH:
      case ERROR_DEV_NOT_EXIST:
      case ERROR_UNEXP_NET_ERR:
      case ERROR_NETNAME_DELETED:
      case 433:  /* ERROR_NO_SUCH_DEVICE */
      case ERROR_FILE_INVALID:
      case ERROR_MEDIA_CHANGED:
      case ERROR_NO_MEDIA_IN_DRIVE:
      case ERROR_IO_DEVICE:
      case 1167: /* ERROR_DEVICE_NOT_CONNECTED */
      case 1617: /* ERROR_DEVICE_REMOVED */
         break;
      default:
         return false;
   }
   if (     !vfs_mendable(stream)
         || !(wide = utf8_to_utf16_string_buf_or_alloc(stream->orig_path,
               wide_buf, VFS_WIDE_STACK)))
      return false;
   h = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE
         | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
   vfs_wide_free(wide, wide_buf);
   if (h == INVALID_HANDLE_VALUE)
   {
      vfs_gone_set(stream, 1);
      return false;
   }
   lo = GetFileSize(h, &hi);
   if (     (lo == INVALID_FILE_SIZE && GetLastError() != NO_ERROR)
         || (int64_t)(((uint64_t)hi << 32) | lo) != stream->size
         || (     GetFileTime(stream->fh, NULL, NULL, &was)
               && GetFileTime(h, NULL, NULL, &now)
               && CompareFileTime(&was, &now) != 0))
   {
      CloseHandle(h);
      return false;
   }
   if (stream->fh_gone)
      CloseHandle(stream->fh_gone);
   stream->fh_gone = stream->fh;
   stream->fh      = h;
   return true;
}

/* From the buffer where it holds the position, else a read at the
 * position: straight into @s for a request as large as the buffer;
 * into the buffer for a smaller one - all of it where the read carries
 * on from the buffer's end or starts the file, and only the request,
 * rounded up to 4 KiB, after a seek elsewhere, so a reader jumping about
 * reads what it asks for and one that then reads on is sequential
 * again from the next refill */
static int64_t vfs_native_read(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len)
{
   uint8_t *p     = (uint8_t*)s;
   uint64_t total = 0;
   bool    mended = false;
   if (!(stream->hints & RFILE_HINT_NATIVE_READ))
   {
      stream->nerr = 1;
      return -1;
   }
   /* what was written goes to the file before anything is read back */
   if (stream->ndirty && vfs_native_flush(stream) != 0)
      return -1;
   /* Positional writers leave the shared cursor and its buffer alone.
    * Only the sequential reader drops cached bytes after a write. */
   if ((stream->hints & RFILE_HINT_NATIVE_WRITE)
         && retro_atomic_load_acquire_int(&stream->at_read_cache_stale))
   {
      retro_atomic_fetch_and_int(&stream->at_read_cache_stale, 0);
      stream->nbuf_len = 0;
   }
   while (len != 0)
   {
      uint64_t at = stream->npos;
      int64_t  got;
      if (at >= stream->nbuf_at && at - stream->nbuf_at < stream->nbuf_len)
      {
         size_t off = (size_t)(at - stream->nbuf_at);
         size_t n   = stream->nbuf_len - off;
         if ((uint64_t)n > len)
            n = (size_t)len;
         memcpy(p, stream->buf + off, n);
         p            += n;
         total        += n;
         len          -= n;
         stream->npos += n;
         continue;
      }
      /* A read-only handle needs scratch only for read-ahead. For a
       * whole file read use the caller's storage even below 64 KiB.
       * The size at open is a hint, never a cap on a growing file.
       * If scratch allocation fails, direct reads still work. */
      /* A tail probe needs little scratch. Restore sequential read-ahead
       * if a later request starts far enough before the known end, or
       * consumes a full refill from newly appended data. */
      if (stream->buf && stream->nbuf_capacity < VFS_NATIVE_BUF
            && len < VFS_NATIVE_BUF
            && ((at < (uint64_t)stream->size
                  && (uint64_t)stream->size - at >= VFS_NATIVE_BUF)
               || (at > (uint64_t)stream->size
                  && stream->nbuf_len == stream->nbuf_capacity
                  && at == stream->nbuf_at + stream->nbuf_len)))
      {
         char *grown = (char*)realloc(stream->buf, VFS_NATIVE_BUF);
         if (grown)
         {
            stream->buf = grown;
            stream->nbuf_capacity = VFS_NATIVE_BUF;
         }
      }
      if (!stream->buf && len < stream->nbuf_capacity
            && at < (uint64_t)stream->size
            && len < (uint64_t)stream->size - at)
      {
         /* Round up for random refills, including after the file grows. */
         if ((uint64_t)stream->size - at < VFS_NATIVE_BUF)
            stream->nbuf_capacity = ((unsigned)((uint64_t)stream->size - at) + 4095u) & ~4095u;
         stream->buf = (char*)malloc(stream->nbuf_capacity);
      }
      if (!stream->buf || len >= stream->nbuf_capacity)
      {
         if ((got = vfs_win32_io(stream->fh, NULL, p, len, at, false)) < 0)
         {
            if (!mended && (mended = vfs_native_mend(stream)))
               continue;
            break;
         }
         vfs_gone_set(stream, 0);
         stream->npos += (uint64_t)got;
         /* A successful read beyond the opening size proves the file
          * grew. Buffer subsequent small reads through the new data. */
         if (got > 0 && len < VFS_NATIVE_BUF
               && stream->npos > (uint64_t)stream->size
               && (!stream->buf || at == stream->nbuf_at + stream->nbuf_len))
         {
            char *grown = (char*)realloc(stream->buf, VFS_NATIVE_BUF);
            if (grown)
            {
               stream->buf = grown;
               stream->nbuf_capacity = VFS_NATIVE_BUF;
            }
         }
         total        += (uint64_t)got;
         return (int64_t)total;
      }
      {
         uint64_t fill = stream->nbuf_capacity;
         if (     at != stream->nbuf_at + stream->nbuf_len
               && (at != 0 || stream->nbuf_len))
            fill = (len + 4095) & ~(uint64_t)4095;
         /* Limit speculative read-ahead near the known end. Always
          * request at least len so a growing file stays visible. */
         if (at < (uint64_t)stream->size)
         {
            uint64_t remaining = (uint64_t)stream->size - at;
            if (fill > remaining)
               fill = remaining < len ? len : remaining;
         }
         got = vfs_win32_io(stream->fh, NULL, stream->buf, fill, at, false);
      }
      if (got <= 0)
      {
         if (got == 0)
            return (int64_t)total;
         /* the buffer may have been read into */
         stream->nbuf_len = 0;
         if (!mended && (mended = vfs_native_mend(stream)))
            continue;
         break;
      }
      vfs_gone_set(stream, 0);
      stream->nbuf_at  = at;
      stream->nbuf_len = (size_t)got;
   }
   if (len != 0)
   {
      stream->nerr = 1;
      if (total == 0)
         return -1;
   }
   return (int64_t)total;
}
#endif

#ifdef VFS_POSITIONAL_POSIX
/* pread/pwrite at a 64-bit offset, as retro_vfs_fd_seek64 seeks:
 * pread64 on 32-bit Android (off_t stays 32 bits there before API 24,
 * and pread64 is declared from 21), otherwise off_t, refusing what a
 * narrow one cannot hold - the caller then seeks, which reaches it. */
#if defined(__ANDROID__) && !defined(__LP64__) \
   && defined(__ANDROID_API__) && __ANDROID_API__ >= 21
#define VFS_PREAD(fd, p, n, off)  pread64((fd), (p), (n), (off64_t)(off))
#define VFS_PWRITE(fd, p, n, off) pwrite64((fd), (p), (n), (off64_t)(off))
#define VFS_POSITIONAL_FITS(off, n) 1
#else
/* The offset's type on its way in; vfs_positional_off32_test builds
 * this file with a 32-bit one to hold the refusal on a 64-bit host. */
#ifndef VFS_POSITIONAL_OFF_T
#define VFS_POSITIONAL_OFF_T off_t
#endif
#define VFS_PREAD(fd, p, n, off)  pread((fd), (p), (n), \
   (VFS_POSITIONAL_OFF_T)(off))
#define VFS_PWRITE(fd, p, n, off) pwrite((fd), (p), (n), \
   (VFS_POSITIONAL_OFF_T)(off))
#define VFS_POSITIONAL_FITS(off, n) \
   (sizeof(VFS_POSITIONAL_OFF_T) >= sizeof(int64_t) \
   || ((uint64_t)(off) <= (uint64_t)INT32_MAX \
      && (uint64_t)(n) <= (uint64_t)INT32_MAX - (uint64_t)(off)))
#endif
#endif

/* Hosts whose stdio streams and descriptors fstat() answers for: a
 * console's C library may stub it, and keeps the seek-and-tell probe */
#if (defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) \
      || defined(__NetBSD__) || defined(__OpenBSD__) \
      || defined(__DragonFly__) || defined(__HAIKU__)) \
   && !defined(VITA) && !defined(PSP) && !defined(PS2) && !defined(ORBIS)
#define VFS_OPEN_FSTAT 1
#endif

/* A file's size as just opened, in one system call or none: the native
 * Windows stream read it opening, fstat() asks the descriptor. -1 where
 * neither answers, and the caller seeks to the end and back. */
static int64_t vfs_open_size(libretro_vfs_implementation_file *stream)
{
#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
      return stream->size;
#endif
#ifdef VFS_OPEN_FSTAT
   if (stream->scheme == VFS_SCHEME_NONE)
   {
      struct stat st;
      int         fd = stream->fd;
      if (!(stream->hints & RFILE_HINT_UNBUFFERED))
         fd = stream->fp ? fileno(stream->fp) : -1;
#ifdef VFS_HAVE_FILE_MAPPING
      /* a mapped stream's size is the mapping's */
      else if (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)
         return -1;
#endif
      if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode))
         return (int64_t)st.st_size;
   }
#endif
   (void)stream;
   return -1;
}

#if defined(_WIN32) && !defined(_XBOX)
/* Windows CRT _fseeki64() on a pipe or character device can report
 * success without seeking, so skip the end-seek probe for non-disk handles. */
static bool vfs_open_nonseekable(
      const libretro_vfs_implementation_file *stream)
{
   HANDLE h = INVALID_HANDLE_VALUE;
   if (stream->scheme != VFS_SCHEME_NONE)
      return false;
#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
      h = stream->fh;
   else
#endif
   if (stream->hints & RFILE_HINT_UNBUFFERED)
   {
      if (stream->fd >= 0)
         h = (HANDLE)_get_osfhandle(stream->fd);
   }
   else if (stream->fp)
   {
      int fd = _fileno(stream->fp);
      if (fd >= 0)
         h = (HANDLE)_get_osfhandle(fd);
   }
   return h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_DISK;
}
#endif

/* Where a descriptor's size can be asked of the file in one call, a
 * descriptor write needn't track it by asking the position first */
#if defined(VFS_OPEN_FSTAT) || (defined(_WIN32) && !defined(_XBOX))
#define VFS_SIZE_LAZY 1

/* A descriptor-path stream's size as the file has it now: one fstat()
 * (_fstati64() on Windows), or a seek to the end and back if that
 * fails. -1 when nothing answers. */
static int64_t vfs_descriptor_size(libretro_vfs_implementation_file *stream)
{
   int64_t cur, end;
#if defined(_WIN32)
   struct _stati64 st;
   if (_fstati64(stream->fd, &st) == 0)
      return (int64_t)st.st_size;
#else
   struct stat st;
   if (fstat(stream->fd, &st) == 0 && S_ISREG(st.st_mode))
      return (int64_t)st.st_size;
#endif
   if ((cur = retro_vfs_file_tell_impl(stream)) < 0)
      return -1;
   end = retro_vfs_file_seek_internal(stream, 0, SEEK_END) == 0
      ? retro_vfs_file_tell_impl(stream) : -1;
   retro_vfs_file_seek_internal(stream, cur, SEEK_SET);
   return end;
}

/* Any stream's size now. A descriptor writes straight to the file, so
 * the file's size is it; stdio and the native Windows stream may still
 * hold bytes of their own, so theirs is the larger of the file's and
 * what their own writes reached. -1 when nothing answers. */
static int64_t vfs_current_size(libretro_vfs_implementation_file *stream)
{
   int64_t file = -1;
   int     fd;
#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
   {
      LARGE_INTEGER sz;
      if (!GetFileSizeEx(stream->fh, &sz))
         return -1;
      return (int64_t)sz.QuadPart > stream->size
         ? (int64_t)sz.QuadPart : stream->size;
   }
#endif
   if (stream->hints & RFILE_HINT_UNBUFFERED)
      return stream->fd >= 0 ? vfs_descriptor_size(stream) : -1;
   if (!stream->fp || (fd = fileno(stream->fp)) < 0)
      return -1;
   {
#if defined(_WIN32)
      struct _stati64 st;
      if (_fstati64(fd, &st) == 0)
         file = (int64_t)st.st_size;
#else
      struct stat st;
      if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode))
         file = (int64_t)st.st_size;
#endif
   }
   if (file < 0)
      return -1;
   return file > stream->size ? file : stream->size;
}
#endif

#if defined(_WIN32) && !defined(_XBOX)
/* FILE_BASIC_INFO and FILE_ID_INFO, which older SDKs lack */
struct vfs_file_basic_info
{
   LARGE_INTEGER creation;
   LARGE_INTEGER access;
   LARGE_INTEGER write;
   LARGE_INTEGER change;
   DWORD attributes;
};

struct vfs_file_id_info
{
   ULONGLONG volume;
   BYTE id[16];
};

/* GetFileInformationByHandleEx, Vista and later */
typedef BOOL (WINAPI *vfs_file_info_ex_t)(HANDLE, int, LPVOID, DWORD);
#define VFS_FILE_BASIC_INFO 0
#define VFS_FILE_ID_INFO    18

/* FILETIME ticks (100 ns from 1601) to seconds from 1970 */
static void vfs_file_time(uint64_t ticks, int64_t *sec, uint32_t *nsec)
{
   *sec  = (int64_t)(ticks / 10000000) - (int64_t)11644473600LL;
   *nsec = (uint32_t)(ticks % 10000000) * 100;
}

/* retro_vfs_file_identity_impl()'s answer for an open handle */
static bool vfs_identity_handle(HANDLE h, struct retro_vfs_file_identity *id)
{
   BY_HANDLE_FILE_INFORMATION info;
   struct vfs_file_basic_info basic;
   struct vfs_file_id_info fid;
   vfs_file_info_ex_t info_ex;
   unsigned i;
   if (!GetFileInformationByHandle(h, &info))
      return false;
   /* Only a file on a volume answers: a directory or a plain file */
   id->type = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
      ? RETRO_VFS_IDENTITY_DIRECTORY : RETRO_VFS_IDENTITY_REGULAR;
   id->dev  = info.dwVolumeSerialNumber;
   id->size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
   for (i = 0; i < 4; i++)
   {
      id->id[8 + i]  = (uint8_t)(info.nFileIndexHigh >> (24 - 8 * i));
      id->id[12 + i] = (uint8_t)(info.nFileIndexLow  >> (24 - 8 * i));
   }
   vfs_file_time(((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32)
         | info.ftLastWriteTime.dwLowDateTime, &id->mtime, &id->mtime_nsec);
   if ((info_ex = (vfs_file_info_ex_t)GetProcAddress(
               GetModuleHandleA("kernel32.dll"),
               "GetFileInformationByHandleEx")))
   {
      /* 128-bit ids: ReFS can reuse a 64-bit index */
      if (info_ex(h, VFS_FILE_ID_INFO, &fid, sizeof(fid)))
      {
         id->dev = fid.volume;
         memcpy(id->id, fid.id, sizeof(id->id));
      }
      if (info_ex(h, VFS_FILE_BASIC_INFO, &basic, sizeof(basic)))
         vfs_file_time((uint64_t)basic.change.QuadPart,
               &id->ctime, &id->ctime_nsec);
   }
   return true;
}
#elif defined(VFS_OPEN_FSTAT)
/* retro_vfs_file_identity_impl()'s answer from an fstat() */
static void vfs_identity_stat(const struct stat *st,
      struct retro_vfs_file_identity *id)
{
   uint64_t ino = (uint64_t)st->st_ino;
   unsigned i;
   id->dev   = (uint64_t)st->st_dev;
   id->size  = (uint64_t)st->st_size;
   id->mtime = (int64_t)st->st_mtime;
   id->ctime = (int64_t)st->st_ctime;
#if defined(__APPLE__)
   id->mtime_nsec = (uint32_t)st->st_mtimespec.tv_nsec;
   id->ctime_nsec = (uint32_t)st->st_ctimespec.tv_nsec;
#elif defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__) \
   || defined(__OpenBSD__) || defined(__DragonFly__)
   id->mtime_nsec = (uint32_t)st->st_mtim.tv_nsec;
   id->ctime_nsec = (uint32_t)st->st_ctim.tv_nsec;
#endif
   for (i = 0; i < 8; i++)
      id->id[8 + i] = (uint8_t)(ino >> (56 - 8 * i));
   id->uid   = (uint32_t)st->st_uid;
   id->gid   = (uint32_t)st->st_gid;
   id->perm  = (uint16_t)(st->st_mode & 07777);
   id->flags = RETRO_VFS_IDENTITY_HAS_OWNER;
   id->type  = S_ISREG(st->st_mode) ? RETRO_VFS_IDENTITY_REGULAR
      : S_ISDIR(st->st_mode) ? RETRO_VFS_IDENTITY_DIRECTORY
      : RETRO_VFS_IDENTITY_OTHER;
}
#endif

/* A stable open's file size, or -1 unless it is a regular file: one
 * fstat() on POSIX, GetFileType and a size query on Windows. The open
 * takes its size from here rather than probing again. With id, the
 * file's identity as well, from the same answer on POSIX and with the
 * identity's own queries standing in for the size query on Windows. */
static int64_t vfs_stable_size(libretro_vfs_implementation_file *stream,
      struct retro_vfs_file_identity *id)
{
#if defined(_WIN32) && !defined(_XBOX)
   HANDLE h = (HANDLE)_get_osfhandle(stream->fd);
   if (h == INVALID_HANDLE_VALUE || GetFileType(h) != FILE_TYPE_DISK)
      return -1;
   if (id)
      return vfs_identity_handle(h, id) ? (int64_t)id->size : -1;
#if defined(LEGACY_WIN32)
   {
      DWORD hi = 0;
      DWORD lo = GetFileSize(h, &hi);
      if (lo == (DWORD)0xFFFFFFFF && GetLastError() != NO_ERROR)
         return -1;
      return (int64_t)(((uint64_t)hi << 32) | lo);
   }
#else
   {
      LARGE_INTEGER sz;
      if (!GetFileSizeEx(h, &sz))
         return -1;
      return (int64_t)sz.QuadPart;
   }
#endif
#elif defined(VFS_OPEN_FSTAT)
   struct stat st;
   if (fstat(stream->fd, &st) != 0 || !S_ISREG(st.st_mode))
      return -1;
   if (id)
      vfs_identity_stat(&st, id);
   return (int64_t)st.st_size;
#else
   /* No stable open where there is no fstat to vouch for the file */
   (void)stream;
   (void)id;
   return -1;
#endif
}

/* Keep the path alive with the handle, including during failed-open
 * cleanup. Only the handle needs clearing before the path is copied. */
/* Only scoped batches supply a spare. Its tail always holds at least
 * 256 bytes, including when a scheme prefix was stripped before open. */
static libretro_vfs_implementation_file *vfs_file_alloc(const char *path,
      void **spare)
{
   libretro_vfs_implementation_file *stream;
   size_t len;
   if (!path)
      return NULL;
   len = strlen(path);
   if (len > SIZE_MAX - sizeof(*stream) - 1)
      return NULL;
   if (spare && *spare && len < 256)
   {
      stream = (libretro_vfs_implementation_file*)*spare;
      *spare = NULL;
   }
   else
      stream = (libretro_vfs_implementation_file*)malloc(sizeof(*stream)
            + (spare && len < 256 ? 256 : len + 1));
   if (!stream)
      return NULL;
   memset(stream, 0, sizeof(*stream));
   stream->fd = -1;
   stream->orig_path = (char*)(stream + 1);
   memcpy(stream->orig_path, path, len + 1);
   return stream;
}

static libretro_vfs_implementation_file *vfs_file_open(
      const char *path, unsigned mode, unsigned hints,
      struct retro_vfs_file_identity *id, void **spare)
{
   int64_t                      stable_size = -1;
   int                                flags = 0;
   const char                     *mode_str = NULL;
   libretro_vfs_implementation_file *stream;
#ifdef HAVE_CDROM
   int cdrom;
#endif

#ifdef VFS_FRONTEND
   if (     path
         && path[0] == 'v'
         && path[1] == 'f'
         && path[2] == 's'
         && path[3] == 'o'
         && path[4] == 'n'
         && path[5] == 'l'
         && path[6] == 'y'
         && path[7] == ':'
         && path[8] == '/'
         && path[9] == '/')
         path             += sizeof("vfsonly://")-1;
#endif

#ifdef HAVE_CDROM
   cdrom = path_is_cdrom(path);
   if (cdrom)
      path += sizeof("cdrom://") - 1;
#endif
   if (!(stream = vfs_file_alloc(path, spare)))
      return NULL;
   stream->hints  = hints;
   stream->scheme = VFS_SCHEME_NONE;
   if (mode == RETRO_VFS_FILE_ACCESS_READ)
      stream->hints |= RFILE_HINT_READ_ONLY;

#ifdef HAVE_CDROM
   if (cdrom)
   {
      /* The sector cache and cue sheet state only exist for cdrom://
       * handles, so they are allocated here rather than carried by
       * every open file. Zeroed, because the old inline member was
       * zeroed with the handle and the cdrom paths rely on
       * that (cue_buf NULL, last_frame_valid false, cur_track 0). */
      if (!(stream->cdrom = (vfs_cdrom_t*)calloc(1, sizeof(*stream->cdrom))))
      {
         free(stream);
         return NULL;
      }
      stream->scheme = VFS_SCHEME_CDROM;
   }
#endif

#ifdef VFS_HAVE_MTP
   if (path_is_mtp(path))
      stream->scheme = VFS_SCHEME_MTP;
#endif
#ifdef HAVE_SMBCLIENT
   if (path_is_smb(path))
   {
      stream->scheme    = VFS_SCHEME_SMB;
   }
#endif
#ifdef HAVE_NFSCLIENT
   if (path_is_nfs(path))
      stream->scheme    = VFS_SCHEME_NFS;
#endif

#if defined(ANDROID) && defined(HAVE_SAF)
   if (path_is_saf(path))
   {
      stream->scheme    = VFS_SCHEME_SAF;
   }
#endif

#ifdef VFS_HAVE_FILE_MAPPING
#if defined(_WIN32) && !defined(_XBOX) && !defined(HAVE_MMAP)
   /* One that is pulled out takes the process with it where its file is
    * mapped; reads only fail */
   if (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)
   {
      uint8_t kind = vfs_volume_kind(path);
      if (     kind == RETRO_VFS_VOLUME_REMOVABLE
            || kind == RETRO_VFS_VOLUME_REMOTE)
         stream->hints &= ~RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS;
   }
#endif
   /* Only a descriptor can be mapped: plain files, and SAF, which the
    * descriptor branch opens. cdrom://, smb:// and nfs:// streams are
    * opened by their own backends in the buffered branch and read
    * through them, unmapped. */
   if (     (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)
         && mode == RETRO_VFS_FILE_ACCESS_READ
         && (     stream->scheme == VFS_SCHEME_NONE
#if defined(ANDROID) && defined(HAVE_SAF)
               || stream->scheme == VFS_SCHEME_SAF
#endif
            ))
      stream->hints |= RFILE_HINT_UNBUFFERED;
   else
#endif
      stream->hints &= ~RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS;

#ifdef VFS_HAVE_DESCRIPTOR_IO
   /* A read-once-and-close stream wants the descriptor path for the
    * opposite reason a mapped one does: not to keep the bytes around,
    * but to avoid a buffer it will never reuse.  Deliberately after
    * the block above and never touching the mapping hint, so a
    * stream asking for both still maps and behaves exactly as before.
    *
    * Restricted to VFS_SCHEME_NONE: the descriptor branch below knows
    * about plain files and (on Android) SAF, and has no case for
    * cdrom:// or smb://, which have their own read/seek entry points
    * that only the buffered branch dispatches to. */
   if (     (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)
         && mode == RETRO_VFS_FILE_ACCESS_READ
         && stream->scheme == VFS_SCHEME_NONE)
      stream->hints |= RFILE_HINT_UNBUFFERED;
#ifdef VFS_HAVE_DESCRIPTOR_WRITE
   /* A write-once stream is the same shape: every byte it will ever
    * write arrives in one call, so a stdio buffer only adds a copy
    * and a flush. */
   if (     (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)
         && (     (mode & ~RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING)
                  == RETRO_VFS_FILE_ACCESS_WRITE
               || (mode & ~RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING)
                  == RETRO_VFS_FILE_ACCESS_READ_WRITE)
         && stream->scheme == VFS_SCHEME_NONE)
      stream->hints |= RFILE_HINT_UNBUFFERED;
#endif
#endif

   switch (mode)
   {
      case RETRO_VFS_FILE_ACCESS_READ:
         mode_str = "rb";

         flags    = O_RDONLY;
#ifdef _WIN32
         flags   |= O_BINARY;
#endif
         break;

      case RETRO_VFS_FILE_ACCESS_WRITE:
         mode_str = "wb";

         flags    = O_WRONLY | O_CREAT | O_TRUNC;
#if defined(_WIN32)
         flags   |= O_BINARY;
#endif
         break;

      case RETRO_VFS_FILE_ACCESS_READ_WRITE:
         mode_str = "w+b";
         flags    = O_RDWR | O_CREAT | O_TRUNC;
#if defined(_WIN32)
         flags   |= O_BINARY;
#endif
         break;

      case RETRO_VFS_FILE_ACCESS_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING:
      case RETRO_VFS_FILE_ACCESS_READ_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING:
         mode_str = "r+b";

         flags    = O_RDWR;
#if defined(_WIN32)
         flags   |= O_BINARY;
#endif
         break;

      default:
         goto error;
   }
   if (     mode != RETRO_VFS_FILE_ACCESS_READ
         && mode != RETRO_VFS_FILE_ACCESS_WRITE)
      stream->hints |= RFILE_HINT_UPDATE;

   /* A stable open is a plain file read on the descriptor path; any
    * other mode or scheme opens as it always has */
   if (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_IMPL_STABLE)
   {
      if (     mode == RETRO_VFS_FILE_ACCESS_READ
            && stream->scheme == VFS_SCHEME_NONE)
         stream->hints |= RFILE_HINT_UNBUFFERED;
      else
         stream->hints &= ~RETRO_VFS_FILE_ACCESS_HINT_IMPL_STABLE;
   }

   if ((stream->hints & RFILE_HINT_UNBUFFERED) == 0)
   {
      FILE *fp;
      switch (stream->scheme)
      {
#ifdef HAVE_CDROM
         case VFS_SCHEME_CDROM:
            retro_vfs_file_open_cdrom(stream, path, mode, hints);
#if defined(_WIN32) && !defined(_XBOX)
            if (!stream->fh || stream->fh == INVALID_HANDLE_VALUE)
               goto error;
#elif defined(__APPLE__)
            if (!stream->iokit_mmc)
               goto error;
#else
            if (!stream->fp)
               goto error;
#endif
            break;
#endif

#ifdef VFS_HAVE_MTP
         case VFS_SCHEME_MTP:
            if (mode != RETRO_VFS_FILE_ACCESS_READ ||
                  !(stream->mtp = vfs_mtp_open(stream->orig_path, &stable_size)))
               goto error;
            break;
#endif
#ifdef HAVE_SMBCLIENT
         case VFS_SCHEME_SMB:
            if (!retro_vfs_file_open_smb(stream, path, mode, hints))
               goto error;
            break;
#endif
#ifdef HAVE_NFSCLIENT
         case VFS_SCHEME_NFS:
            if (!retro_vfs_file_open_nfs(stream, path, mode, hints))
               goto error;
            break;
#endif

#if defined(ANDROID) && defined(HAVE_SAF)
         case VFS_SCHEME_SAF:
            {
               struct retro_vfs_saf_path_buffer saf_buf;
               int fd;
               if (!retro_vfs_path_buffer_saf(&saf_buf, path))
                  goto error;
               fd = retro_vfs_file_open_saf(saf_buf.view.tree, saf_buf.view.path, mode);
               retro_vfs_path_buffer_free_saf(&saf_buf);
               if (fd == -1)
                  goto error;
               stream->fp = fdopen(fd, mode_str);
               if (!stream->fp)
               {
                  close(fd);
                  goto error;
               }
            }
            break;
#endif

         default:
#ifdef VFS_NATIVE
            if (!(stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS))
            {
               enum vfs_native_result result = vfs_native_open(stream, path, mode);
               if (result == VFS_NATIVE_OPENED)
                  break;
               if (result == VFS_NATIVE_MISSING)
               {
                  errno = ENOENT;
                  goto error;
               }
            }
#endif
            errno = 0;
            if (!(fp = (FILE*)fopen_utf8(path, mode_str)))
            {
               if (     errno == EEXIST
                     && (mode & RETRO_VFS_FILE_ACCESS_WRITE)
                     && !(mode & RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING))
                  fp = retro_vfs_file_reopen_aside(path, mode_str);
               if (!fp)
                  goto error;
            }
            stream->fp  = fp;
            break;
      }

      /* Regarding setvbuf:
       *
       * https://www.freebsd.org/cgi/man.cgi?query=setvbuf&apropos=0&sektion=0&manpath=FreeBSD+11.1-RELEASE&arch=default&format=html
       *
       * If the size argument is not zero but buf is NULL,
       * a buffer of the given size will be allocated immediately, and
       * released on close. This is an extension to ANSI C.
       *
       * Since C89 does not support specifying a NULL buffer
       * with a non-zero size, we create and track our own buffer for it.
       */
      /* stdio sizes a file stream's buffer from st_blksize, which the
       * filesystem reports and which is 4 KiB on every platform
       * checked.  Callers here write in much smaller pieces than that
       * - a JSON writer flushing a kilobyte at a time, for instance -
       * so that default decides how many syscalls a file costs.
       *
       * Measured writing 8 MiB in 1 KiB pieces, default against
       * 64 KiB:
       *
       *   desktop Linux   14.02 ms -> 3.05 ms   reads 1.68 -> 0.75 ms
       *   macOS            9.35 ms -> 1.58 ms   reads 1.59 -> 0.80 ms
       *
       * Sixteen times fewer syscalls for the same bytes, and the
       * dearer a syscall is the more that is worth - which is why the
       * platforms with the slowest storage are the ones that already
       * did this, and with the largest buffers.
       *
       * This is deliberately not gated on a platform list.  Such a
       * list has to be maintained, is wrong the moment a target is
       * added, and would leave that target silently on 4 KiB forever -
       * which is exactly the state everything but the two consoles
       * below was in.  The rest of this codebase does not gate it
       * either: config_file.c and verbosity.c both buffer
       * unconditionally.
       *
       * The memory is one allocation per open file, released when the
       * file closes, and a handful of files are open at once.  Where
       * even that is too much the allocation simply fails and the C
       * library default is used, so a platform under real pressure
       * degrades rather than breaks.  A platform wanting a different
       * size says so, as the two below do.
       *
       * It is malloc rather than calloc because nothing ever reads
       * these bytes before stdio writes them - the buffer is handed
       * straight to setvbuf and otherwise only freed, and the WiiU
       * path below has always used non-zeroing memalign.  Zeroing it
       * was the single dearest part of opening a small file: 3000
       * opens of 256-byte files measured 2.9-3.1 us each with the
       * zeroing and 1.8 us without, so scan-shaped and thumbnail-
       * shaped workloads - thousands of opens, few bytes each - spent
       * more time clearing buffers than reading files. */
#if defined(_3DS)
      if (stream->scheme != VFS_SCHEME_CDROM)
      {
         stream->buf = (char*)malloc(0x10000);
         if (stream->fp)
            setvbuf(stream->fp, stream->buf, _IOFBF, 0x10000);
      }
#elif defined(WIIU)
      if (stream->scheme != VFS_SCHEME_CDROM)
      {
         const int bufsize = 128 * 1024;
         stream->buf = (char*)memalign(0x40, bufsize);
         if (stream->fp)
            setvbuf(stream->fp, stream->buf, _IOFBF, bufsize);
      }
#else
      if (stream->scheme != VFS_SCHEME_CDROM)
      {
         const int bufsize = 64 * 1024;
         /* NULL rather than a buffer of our own, so the C library
          * allocates and owns it.
          *
          * Who owns the buffer is not a detail on every library.
          * Apple's fread() has a fast path that reads a large request
          * straight into the caller's buffer instead of copying it
          * through the stream, and gates it on __SMBF - "this buffer
          * is mine" - which setvbuf() clears when handed a buffer
          * from outside (Libc stdio/FreeBSD/setvbuf.c sets __SMBF
          * only on the branch that allocates, and fread.c tests it;
          * see also radars 5980080 and 6180417).  So the 64 KiB
          * buffer added here for write throughput was disqualifying
          * the read fast path on every Apple target, and measured at
          * roughly half the whole-file read speed on macOS.
          *
          * The size argument still applies, so writes keep the buffer
          * they were given.  A library that will not allocate for a
          * NULL buffer leaves the stream on its own default, which is
          * slower for small writes but correct - the same outcome the
          * malloc failing used to produce. */
         if (stream->fp)
            setvbuf(stream->fp, NULL, _IOFBF, bufsize);
      }
#endif
   }
   else
   {
      switch (stream->scheme)
      {
#if defined(ANDROID) && defined(HAVE_SAF)
         case VFS_SCHEME_SAF:
            {
               struct retro_vfs_saf_path_buffer saf_buf;
               if (!retro_vfs_path_buffer_saf(&saf_buf, path))
                  goto error;
               stream->fd = retro_vfs_file_open_saf(saf_buf.view.tree, saf_buf.view.path, mode);
               retro_vfs_path_buffer_free_saf(&saf_buf);
            }
            break;
#endif

         default:
            {
#if defined(_WIN32) && !defined(_XBOX)
               /* A stable open shares the file for reading only: while
                * it is open nothing writes, truncates or deletes it */
               bool stable = (stream->hints
                     & RETRO_VFS_FILE_ACCESS_HINT_IMPL_STABLE) != 0;
               int  sflags = flags | _O_NOINHERIT | _O_SEQUENTIAL;
#if defined(LEGACY_WIN32_RUNTIME)
               if (win32_needs_local_encoding())
               {
                  char local_buf[MAX_PATH];
                  char *path_local    = utf8_to_local_string_buf_or_alloc(path,
                        local_buf, sizeof(local_buf));
                  if (stable)
                     stream->fd       = path_local
                        ? _sopen(path_local, sflags, _SH_DENYWR) : -1;
                  else
                     stream->fd       = path_local ? open(path_local, flags,
                        _S_IREAD | _S_IWRITE) : -1;
                  if (path_local != local_buf)
                     free(path_local);
               }
               else
               {
                  wchar_t   path_buf[VFS_WIDE_STACK];
                  wchar_t * path_wide = utf8_to_utf16_string_buf_or_alloc(path, path_buf,
                        VFS_WIDE_STACK);
                  if (stable)
                     stream->fd       = path_wide
                        ? _wsopen(path_wide, sflags, _SH_DENYWR) : -1;
                  else
                     stream->fd       = _wopen(path_wide, flags,
                        _S_IREAD | _S_IWRITE);
                  vfs_wide_free(path_wide, path_buf);
               }
#elif defined(LEGACY_WIN32)
               char local_buf[MAX_PATH];
               char *path_local    = utf8_to_local_string_buf_or_alloc(path,
                     local_buf, sizeof(local_buf));
               if (stable)
                  stream->fd       = path_local
                     ? _sopen(path_local, sflags, _SH_DENYWR) : -1;
               else
                  stream->fd       = path_local ? open(path_local, flags,
                     _S_IREAD | _S_IWRITE) : -1;
               if (path_local != local_buf)
                  free(path_local);
#else
               wchar_t   path_buf[VFS_WIDE_STACK];
               wchar_t * path_wide = utf8_to_utf16_string_buf_or_alloc(path, path_buf, VFS_WIDE_STACK);
               /* A file this creates is writable afterwards, as one
                * fopen() makes is: without _S_IWRITE it would be made
                * read-only */
               if (stable)
                  stream->fd       = path_wide
                     ? _wsopen(path_wide, sflags, _SH_DENYWR) : -1;
#if defined(VFS_NATIVE) && defined(VFS_HAVE_FILE_MAPPING)
               else if (path_wide && (stream->hints
                        & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS))
               {
                  /* Share deletion like vfs_native_open so a new recording
                   * can take the name while this reader holds the old file. */
                  HANDLE h = CreateFileW(path_wide, GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                  stream->fd = h == INVALID_HANDLE_VALUE ? -1
                     : _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY);
                  if (stream->fd < 0 && h != INVALID_HANDLE_VALUE)
                     CloseHandle(h);
               }
#endif
               else
                  stream->fd       = _wopen(path_wide, flags,
                     _S_IREAD | _S_IWRITE);
               vfs_wide_free(path_wide, path_buf);
#endif
#elif defined(VITA)
               {
                  int sce_flags = 0;
                  SceUID uid;

                  /* The POSIX flags above are for the open() targets. */
                  (void)flags;

                  switch (mode)
                  {
                     case RETRO_VFS_FILE_ACCESS_READ:
                        sce_flags = SCE_O_RDONLY;
                        break;
                     case RETRO_VFS_FILE_ACCESS_WRITE:
                        sce_flags = SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC;
                        break;
                     case RETRO_VFS_FILE_ACCESS_READ_WRITE:
                        sce_flags = SCE_O_RDWR | SCE_O_CREAT | SCE_O_TRUNC;
                        break;
                     default:
                        sce_flags = SCE_O_RDWR;
                        break;
                  }

                  /* SceUID error codes are negative; the descriptor
                   * path only ever tests for -1. */
                  uid        = sceIoOpen(path, sce_flags, 0777);
                  stream->fd = (uid < 0) ? -1 : (int)uid;
               }
#else
               /* A stable open never waits for a FIFO's writer, never
                * takes a controlling terminal and stays out of a child */
               if (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_IMPL_STABLE)
               {
#ifdef O_NONBLOCK
                  flags |= O_NONBLOCK;
#endif
#ifdef O_NOCTTY
                  flags |= O_NOCTTY;
#endif
                  flags |= O_CLOEXEC;
               }
               /* What fopen() creates a file with, less the umask */
               stream->fd          = open(path, flags,
                     S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP
                     | S_IROTH | S_IWOTH);
#endif
            }
            break;
      }

      if (stream->fd == -1)
         goto error;

      /* A stable open is of a regular file only, its size taken from
       * the same call that says so */
      if (     (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_IMPL_STABLE)
            && (stable_size = vfs_stable_size(stream, id)) < 0)
         goto error;

#ifdef VFS_HAVE_FILE_MAPPING
      if (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)
      {
         stream->mappos  = 0;
         stream->mapped  = NULL;

         retro_vfs_file_seek_internal(stream, 0, SEEK_END);

         stream->mapsize = retro_vfs_file_tell_impl(stream);
         if (stream->mapsize == (uint64_t)-1)
            goto error;

         retro_vfs_file_seek_internal(stream, 0, SEEK_SET);

#if defined(HAVE_MMAP)
         /* mmap() takes a size_t.  On a 32-bit host a file larger than
          * the address space would truncate to its low bits on the way
          * in - and a truncated length can still map successfully,
          * leaving a short mapping while mapsize goes on claiming the
          * whole file, so every read past the cut would fault instead
          * of coming up short.  Refuse the mapping and let the
          * descriptor path below serve the file, exactly as a failed
          * mmap() does.  Folds away where size_t is 64 bits. */
         if (stream->mapsize > (uint64_t)(size_t)-1)
         {
            stream->mapped = NULL;
            stream->hints &= ~RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS;
         }
         else if ((stream->mapped = (uint8_t*)mmap((void*)0,
               (size_t)stream->mapsize, PROT_READ,  MAP_SHARED, stream->fd, 0)) == MAP_FAILED)
         {
            stream->mapped = NULL;
            stream->hints &= ~RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS;
         }
         else
            stream->map_guard = vfs_map_guard_add(stream->mapped, stream->mapsize);
#else
         {
            /* Win32 file mapping.  A zero-length file cannot be mapped
             * (CreateFileMapping rejects it), and a failed mapping of
             * any kind - including a >4GB file on a 32-bit process,
             * where MapViewOfFile cannot find address space - degrades
             * to the ordinary descriptor path by dropping the hint,
             * exactly as the POSIX branch does. */
            HANDLE fh = (HANDLE)_get_osfhandle(stream->fd);
            stream->map_handle = NULL;
            if (fh != INVALID_HANDLE_VALUE && stream->mapsize > 0)
               stream->map_handle = CreateFileMapping(fh, NULL,
                     PAGE_READONLY, 0, 0, NULL);
            if (stream->map_handle)
            {
               stream->mapped = (uint8_t*)MapViewOfFile(stream->map_handle,
                     FILE_MAP_READ, 0, 0, 0);
               if (!stream->mapped)
               {
                  CloseHandle(stream->map_handle);
                  stream->map_handle = NULL;
               }
            }
            if (!stream->mapped)
               stream->hints &= ~RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS;
         }
#endif
      }
#endif
   }
#ifdef HAVE_CDROM
   if (stream->scheme == VFS_SCHEME_CDROM)
   {
      retro_vfs_file_seek_cdrom(stream, 0, SEEK_END);

      stream->size = retro_vfs_file_tell_impl(stream);

      retro_vfs_file_seek_cdrom(stream, 0, SEEK_SET);
   }
   else
#endif
   /* A truncating open leaves a zero-length file positioned at 0,
    * so the probe below - a seek to the end, a tell and a seek back,
    * each a system call - would only ever confirm that. */
   if (     mode != RETRO_VFS_FILE_ACCESS_WRITE
         && mode != RETRO_VFS_FILE_ACCESS_READ_WRITE)
   {
      int64_t known = stable_size >= 0 ? stable_size
         : vfs_open_size(stream);
      if (known >= 0)
         stream->size = known;
#if defined(_WIN32) && !defined(_XBOX)
      else if (vfs_open_nonseekable(stream))
         stream->size = -1;
#endif
      else if (retro_vfs_file_seek_internal(stream, 0, SEEK_END) != 0)
         stream->size = -1; /* Nonseekable streams can still be read. */
      else
      {
         stream->size = retro_vfs_file_tell_impl(stream);
         if (retro_vfs_file_seek_internal(stream, 0, SEEK_SET) != 0)
            goto error;
      }
   }
#if defined(_WIN32) && !defined(_XBOX) && !defined(HAVE_MMAP) && defined(HAVE_ZIP_ASSETS)
   /* A Win32 view keeps the section alive on its own. Holding the CRT
    * descriptor open would deny a rename over the archive on update. */
   if (stream->mapped && (hints & RETRO_VFS_FILE_ACCESS_HINT_IMPL_ARCHIVE)
         && !(hints & RETRO_VFS_FILE_ACCESS_HINT_IMPL_STABLE))
   {
      CloseHandle(stream->map_handle);
      stream->map_handle = NULL;
      close(stream->fd);
      stream->fd = -1;
   }
#endif
   /* Appends (retro_vfs_file_write_at_impl) start at the end as opened */
   retro_atomic_size_init(&stream->append_end,
         stream->size > 0 ? (size_t)stream->size : 0);
   retro_atomic_int_init(&stream->size_grown, 0);
#ifdef VFS_HAVE_AT_HANDLE
   retro_atomic_ptr_init(&stream->at_handle, NULL);
   retro_atomic_ptr_init(&stream->at_ovl, NULL);
   retro_atomic_int_init(&stream->at_ev_busy, 0);
   retro_atomic_int_init(&stream->at_sync_busy, 0);
   retro_atomic_int_init(&stream->at_read_cache_stale, 0);
#endif
   return stream;

error:
   retro_vfs_file_close_impl(stream);
   return NULL;
}

libretro_vfs_implementation_file *retro_vfs_file_open_impl(
      const char *path, unsigned mode, unsigned hints)
{
   return retro_vfs_file_open_cached_impl(path, mode, hints, NULL);
}

libretro_vfs_implementation_file *retro_vfs_file_open_cached_impl(
      const char *path, unsigned mode, unsigned hints, void **spare)
{
   libretro_vfs_implementation_file *s = vfs_file_open(path, mode, hints, NULL, spare);
#ifdef HAVE_ASSET_MOUNTS
   if (     !s && path && mode == RETRO_VFS_FILE_ACCESS_READ
         && !(hints & RETRO_VFS_FILE_ACCESS_HINT_IMPL_NO_ARCHIVE))
   {
      uint8_t *bytes;
      uint64_t size;
      void *lease = file_archive_acquire(path, &bytes, &size);
      if (lease)
      {
         s = vfs_file_alloc(path, spare);
         if (!s)
         {
            file_archive_release(lease);
            return NULL;
         }
         s->archive_lease = lease;
         s->mapped = bytes;
         s->mapsize = s->size = size;
         s->hints = RFILE_HINT_UNBUFFERED | RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS;
#ifdef VFS_SIZE_LAZY
         retro_atomic_int_init(&s->size_grown, 0);
#endif
      }
   }
#endif
   return s;
}

libretro_vfs_implementation_file *retro_vfs_file_open_stable_impl(
      const char *path, struct retro_vfs_file_identity *id)
{
   libretro_vfs_implementation_file *stream;
   if (!id)
      return NULL;
   memset(id, 0, sizeof(*id));
   stream = vfs_file_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_IMPL_STABLE, id, NULL);
   /* A scheme opened another way drops the hint, and fills no id */
   if (stream && !(stream->hints & RETRO_VFS_FILE_ACCESS_HINT_IMPL_STABLE))
   {
      retro_vfs_file_close_impl(stream);
      memset(id, 0, sizeof(*id));
      return NULL;
   }
   return stream;
}

int retro_vfs_file_close_impl(libretro_vfs_implementation_file *stream)
{
   return retro_vfs_file_close_cached_impl(stream, NULL);
}

int retro_vfs_file_close_cached_impl(libretro_vfs_implementation_file *stream,
      void **spare)
{
   int result = 0;
#ifdef HAVE_ASSET_MOUNTS
   if (stream && stream->archive_lease)
   {
      file_archive_release(stream->archive_lease);
      free(stream);
      return 0;
   }
#endif
   if (!stream)
      return -1;

   /* Closed and never read again: the next one is told of */
   if (stream->gone)
      retro_atomic_store_release_int(&vfs_gone_told, 0);

#ifdef HAVE_CDROM
   if (stream->scheme == VFS_SCHEME_CDROM)
   {
      result = retro_vfs_file_close_cdrom(stream);
      goto end;
   }
#endif

#ifdef VFS_HAVE_MTP
   if (stream->scheme == VFS_SCHEME_MTP)
   {
      if (stream->mtp)
         vfs_mtp_close(stream->mtp);
      free(stream);
      return 0;
   }
#endif
#ifdef HAVE_SMBCLIENT
   if (stream->scheme == VFS_SCHEME_SMB)
   {
      result = retro_vfs_file_close_smb(stream);
      goto netend;
   }
#endif
#ifdef HAVE_NFSCLIENT
   if (stream->scheme == VFS_SCHEME_NFS)
   {
      result = retro_vfs_file_close_nfs(stream);
      goto netend;
   }
#endif

#ifdef VFS_POSITIONAL_WIN32
   {
      HANDLE at  = (HANDLE)retro_atomic_load_acquire_ptr(&stream->at_handle);
      HANDLE ovl = (HANDLE)retro_atomic_load_acquire_ptr(&stream->at_ovl);
      int    i;
      /* a native stream's at_handle is its own, closed with it */
      if (at && at != stream->fh)
         CloseHandle(at);
      if (ovl)
         CloseHandle(ovl);
      for (i = 0; i < 8; i++)
         if (stream->at_ev[i])
            CloseHandle(stream->at_ev[i]);
   }
#endif

#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
   {
      if (vfs_native_flush(stream) != 0)
         result = -1;
      if (!CloseHandle(stream->fh))
         result = -1;
      if (stream->fh_gone)
         CloseHandle(stream->fh_gone);
      stream->fh = NULL;
   }
   else
#endif
   if ((stream->hints & RFILE_HINT_UNBUFFERED) == 0)
   {
      if (stream->fp)
         if (fclose(stream->fp) != 0)
            result = -1;
   }
   else
   {
#ifdef VFS_HAVE_FILE_MAPPING
      if (     stream->mapped
            && (stream->hints & (RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS
                  | RFILE_HINT_LENT_MAP)))
      {
#if defined(HAVE_MMAP)
         vfs_map_guard_drop(stream->map_guard);
         munmap(stream->mapped, stream->mapsize);
#else
#ifdef HAVE_THREADS
         if (stream->warm)
            vfs_win32_warm_free(stream->warm);
         stream->warm = NULL;
#endif
         UnmapViewOfFile(stream->mapped);
         if (stream->map_handle)
         {
            CloseHandle(stream->map_handle);
            stream->map_handle = NULL;
         }
#endif
      }
#endif
   }

   if (stream->fd >= 0)
   {
#if defined(VITA)
      if (sceIoClose((SceUID)stream->fd) < 0)
         result = -1;
#else
      /* Only a negative return is a failure: on PS2, ps2sdk's close()
       * passes iomanX's result through, which is the closed descriptor
       * number on success. */
      if (close(stream->fd) < 0)
         result = -1;
#endif
   }
#ifdef HAVE_CDROM
end:
   /* Reached both by the goto above and by fall-through from the
    * non-cdrom path, where stream->cdrom is NULL. */
   if (stream->cdrom)
   {
      if (stream->cdrom->cue_buf)
         free(stream->cdrom->cue_buf);
      free(stream->cdrom);
      stream->cdrom = NULL;
   }
#endif
#if defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT)
netend:
#endif

   if (stream->buf)
      free(stream->buf);

   if (spare && !*spare)
      *spare = stream;
   else
      free(stream);

   return result;
}

int retro_vfs_file_error_impl(libretro_vfs_implementation_file *stream)
{
#ifdef HAVE_ASSET_MOUNTS
   if (stream && stream->archive_lease)
      return 0;
#endif
   if (!stream)
      return -1;
#ifdef HAVE_CDROM
   if (stream->scheme == VFS_SCHEME_CDROM)
      return retro_vfs_file_error_cdrom(stream);
#endif
#ifdef VFS_HAVE_MTP
   if (stream->scheme == VFS_SCHEME_MTP)
      return vfs_mtp_error(stream->mtp);
#endif
#ifdef HAVE_SMBCLIENT
    if (stream->scheme == VFS_SCHEME_SMB)
        return retro_vfs_file_error_smb(stream);
#endif
#ifdef HAVE_NFSCLIENT
    if (stream->scheme == VFS_SCHEME_NFS)
        return retro_vfs_file_error_nfs(stream);
#endif
#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
      return stream->nerr;
#endif
   if (!stream->fp)
      return -1;
   return ferror(stream->fp);
}

int64_t retro_vfs_file_size_impl(libretro_vfs_implementation_file *stream)
{
   if (!stream)
      return 0;
#ifdef VFS_SIZE_LAZY
   if (     (stream->hints & RFILE_HINT_SIZE_STALE)
         || retro_atomic_load_acquire_int(&stream->size_grown))
   {
      int64_t size;
      /* Cleared before the file is asked: a positional write landing
       * after this marks it again, so none is missed */
      int grown = retro_atomic_fetch_and_int(&stream->size_grown, 0);
      if ((size = (stream->hints & RFILE_HINT_SIZE_STALE)
               ? vfs_descriptor_size(stream) : vfs_current_size(stream)) >= 0)
      {
         stream->size   = size;
         stream->hints &= ~RFILE_HINT_SIZE_STALE;
      }
      else if (grown)
         retro_atomic_fetch_or_int(&stream->size_grown, 1);
   }
#endif
   return stream->size;
}

/* Deallocate a range without changing the file's length. See
 * filestream_punch_hole for why this is a capability rather than a
 * guarantee: most backends cannot do it, and callers fall back to writing
 * zeroes. Returns 0 on success, -1 otherwise. */
#if defined(_WIN32) && !defined(_XBOX)
/* The pieces of winioctl.h that retro_vfs_file_punch_hole_impl needs,
 * declared here rather than by including that header.
 *
 * winioctl.h defines the storage class GUIDs, and in a unity build --
 * griffin.c, where this file is compiled alongside the D3D headers that
 * set INITGUID -- those definitions collide with the ones already emitted
 * in the same translation unit, which is twenty-odd C2374 "redefinition;
 * multiple initialization" errors on MSVC. Nothing here needs a GUID.
 *
 * The two control codes are the documented CTL_CODE expansions:
 *   FSCTL_SET_SPARSE    = CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 49, METHOD_BUFFERED, FILE_SPECIAL_ACCESS)
 *   FSCTL_SET_ZERO_DATA = CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 50, METHOD_BUFFERED, FILE_WRITE_DATA)
 * They carry their own names so a translation unit that also sees
 * winioctl.h holds one definition of each. */
#define RA_FSCTL_SET_SPARSE    0x000900c4
#define RA_FSCTL_SET_ZERO_DATA 0x000980c8
#ifndef FILE_ZERO_DATA_INFORMATION_DEFINED
#define FILE_ZERO_DATA_INFORMATION_DEFINED
typedef struct _RETRO_FILE_ZERO_DATA_INFORMATION
{
   LARGE_INTEGER FileOffset;
   LARGE_INTEGER BeyondFinalZero;
} RETRO_FILE_ZERO_DATA_INFORMATION;
#endif
#endif

#if defined(_WIN32) && !defined(__WINRT__) && !defined(_XBOX)
/* ntdll's own, declared here: winternl.h is not in every SDK this
 * builds with */
typedef struct
{
   USHORT Length;
   USHORT MaximumLength;
   WCHAR *Buffer;
} vfs_rp_string_t;
typedef struct
{
   void *status;
   void *information;
} vfs_rp_iosb_t;
typedef LONG (WINAPI *vfs_rp_query_object_t)(HANDLE, int, void*,
      ULONG, ULONG*);
typedef LONG (WINAPI *vfs_rp_query_file_t)(HANDLE, vfs_rp_iosb_t*,
      void*, ULONG, int);
typedef DWORD (WINAPI *vfs_rp_long_name_t)(LPCWSTR, LPWSTR, DWORD);
typedef struct
{
   ULONG Length;
   HANDLE RootDirectory;
   vfs_rp_string_t *ObjectName;
   ULONG Attributes;
   void *SecurityDescriptor;
   void *SecurityQualityOfService;
} vfs_rp_attributes_t;
typedef LONG (WINAPI *vfs_rp_open_link_t)(HANDLE*, ULONG,
      vfs_rp_attributes_t*);
typedef LONG (WINAPI *vfs_rp_query_link_t)(HANDLE, vfs_rp_string_t*,
      ULONG*);
typedef LONG (WINAPI *vfs_rp_close_t)(HANDLE);
typedef LONG (WINAPI *vfs_rp_query_volume_t)(HANDLE, vfs_rp_iosb_t*,
      void*, ULONG, int);
typedef DWORD (WINAPI *vfs_rp_final_name_t)(HANDLE, LPWSTR, DWORD, DWORD);

#define VFS_RP_OBJECT_NAME_INFORMATION     1
#define VFS_RP_FILE_NORMALIZED_NAME_INFO  48
#define VFS_RP_FS_SIZE_INFORMATION         3
#define VFS_RP_FS_ATTRIBUTE_INFORMATION    5
/* the kernel's "the buffer is too small", in the forms it comes in */
#define VFS_RP_TOO_SMALL(st) ((st) == (LONG)0x80000005L \
      || (st) == (LONG)0xC0000004L || (st) == (LONG)0xC0000023L)

/* Each looked up once it is found; a word-sized store, so a thread
 * reading one either sees it or looks it up again */
static vfs_rp_query_object_t vfs_rp_query_object;
static vfs_rp_query_file_t   vfs_rp_query_file;
static vfs_rp_long_name_t       vfs_rp_long_name;
static vfs_rp_open_link_t    vfs_rp_open_link;
static vfs_rp_query_link_t   vfs_rp_query_link;
static vfs_rp_close_t        vfs_rp_close;
static vfs_rp_query_volume_t vfs_rp_query_volume;
/* Vista and later; only for a volume without a drive letter */
static vfs_rp_final_name_t   vfs_rp_final_name;
/* The system has no normalized names at all (XP answers
 * STATUS_INVALID_INFO_CLASS, Wine STATUS_NOT_IMPLEMENTED): not asked
 * again.  A file system without them says so per file instead. */
static int                    vfs_rp_no_normalized;

/* The device drive @root ("C:") stands for, into @dev: "\??\C:" read
 * as the symbolic link it is - what QueryDosDeviceW() answers, without
 * the \?? directory it opens first.  QueryDosDeviceW() where these are
 * missing. */
static bool vfs_rp_drive_device(const WCHAR *root, WCHAR *dev, size_t cap)
{
   if (!vfs_rp_open_link)
   {
      HMODULE nt = GetModuleHandleA("ntdll.dll");
      if (nt)
      {
         vfs_rp_query_link = (vfs_rp_query_link_t)(void (*)(void))
            GetProcAddress(nt, "NtQuerySymbolicLinkObject");
         vfs_rp_close      = (vfs_rp_close_t)(void (*)(void))
            GetProcAddress(nt, "NtClose");
         vfs_rp_open_link  = (vfs_rp_open_link_t)(void (*)(void))
            GetProcAddress(nt, "NtOpenSymbolicLinkObject");
      }
   }
   if (vfs_rp_open_link && vfs_rp_query_link && vfs_rp_close)
   {
      WCHAR name[7];
      vfs_rp_string_t link, target;
      vfs_rp_attributes_t attr;
      HANDLE h = NULL;
      ULONG got = 0;
      LONG status;
      name[0] = L'\\';
      name[1] = L'?';
      name[2] = L'?';
      name[3] = L'\\';
      name[4] = root[0];
      name[5] = L':';
      name[6] = L'\0';
      link.Length              = 6 * sizeof(WCHAR);
      link.MaximumLength       = 7 * sizeof(WCHAR);
      link.Buffer              = name;
      attr.Length              = sizeof(attr);
      attr.RootDirectory       = NULL;
      attr.ObjectName          = &link;
      attr.Attributes          = 0x40; /* OBJ_CASE_INSENSITIVE */
      attr.SecurityDescriptor  = NULL;
      attr.SecurityQualityOfService = NULL;
      /* SYMBOLIC_LINK_QUERY */
      if (vfs_rp_open_link(&h, 1, &attr) >= 0)
      {
         target.Length        = 0;
         target.MaximumLength = (USHORT)((cap - 1) * sizeof(WCHAR));
         target.Buffer        = dev;
         status = vfs_rp_query_link(h, &target, &got);
         vfs_rp_close(h);
         if (status >= 0)
         {
            dev[target.Length / sizeof(WCHAR)] = L'\0';
            return true;
         }
         return false;
      }
   }
   return QueryDosDeviceW(root, dev, (DWORD)cap) != 0;
}

/* The drive whose device the @n characters at @name are on, its
 * device's length in @dev_len: @drive first, as it nearly always is;
 * another only when a junction led off that volume */
static WCHAR vfs_rp_drive_of(const WCHAR *name, size_t n, WCHAR drive,
      size_t *dev_len)
{
   WCHAR dev[128];
   WCHAR root[3];
   DWORD mask = 0;
   int i;
   if (drive >= L'a' && drive <= L'z')
      drive = (WCHAR)(drive - L'a' + L'A');
   root[1] = L':';
   root[2] = L'\0';
   for (i = -1; i < 26; i++)
   {
      size_t dl;
      if (i < 0)
      {
         if (drive < L'A' || drive > L'Z')
            continue;
         root[0] = drive;
      }
      else
      {
         /* the drives there are, asked only now: not cheap everywhere */
         if (i == 0)
            mask = GetLogicalDrives();
         root[0] = (WCHAR)(L'A' + i);
         if (!(mask & (1UL << i)) || root[0] == drive)
            continue;
      }
      if (!vfs_rp_drive_device(root, dev, sizeof(dev) / sizeof(dev[0])))
         continue;
      dl = wcslen(dev);
      if (dl && dl <= n && !_wcsnicmp(name, dev, dl)
            && (dl == n || name[dl] == L'\\'))
      {
         *dev_len = dl;
         return root[0];
      }
   }
   return 0;
}

/* @prefix (ASCII) and then the @n UTF-16 characters at @w, as UTF-8
 * into @s: the one conversion the name goes through */
static size_t vfs_rp_emit(char *s, size_t len, const char *prefix,
      const WCHAR *w, size_t n)
{
   size_t pl = strlen(prefix);
   int    out = 0;
   if (pl + 1 > len)
      return 0;
   memcpy(s, prefix, pl);
   if (n)
   {
      out = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, s + pl,
            (int)(len - pl - 1), NULL, NULL);
      if (out <= 0)
         return 0;
   }
   s[pl + out] = '\0';
   return pl + out;
}

/* Where the file @handle is open on really is, UTF-8, into @s: what
 * GetFinalPathNameByHandleW() with FILE_NAME_NORMALIZED and
 * VOLUME_NAME_DOS answers, without its "\\?\".  From ntdll: the object
 * name, the normalized name where the file system has one, the drive's
 * symbolic link - no device driver reached, and the name converted
 * once, from where the kernel wrote it, into @s.  @drive is the letter
 * it was opened through, or 0.  Returns the length, 0 where it cannot
 * tell. */
static size_t vfs_win32_handle_path(void *handle, wchar_t drive,
      char *s, size_t len)
{
   static const WCHAR mup[]    = L"\\Device\\Mup\\";
   static const WCHAR lanman[] = L"\\Device\\LanmanRedirector\\";
   /* most names fit here; a pointer's alignment, as the kernel wants */
   union { void *align; WCHAR w[512]; } stack_buf;
   WCHAR *buf   = stack_buf.w;
   size_t cap   = sizeof(stack_buf.w) / sizeof(WCHAR);
   WCHAR *heap  = NULL;
   const WCHAR *name;
   vfs_rp_iosb_t iosb;
   ULONG got    = 0;
   size_t n;
   size_t dev_len = 0;
   size_t ret   = 0;
   WCHAR letter;
   LONG status;
   char prefix[3];
   if (!vfs_rp_query_object || !vfs_rp_query_file)
   {
      HMODULE nt = GetModuleHandleA("ntdll.dll");
      if (!nt)
         return 0;
      vfs_rp_query_object = (vfs_rp_query_object_t)(void (*)(void))
         GetProcAddress(nt, "NtQueryObject");
      vfs_rp_query_file   = (vfs_rp_query_file_t)(void (*)(void))
         GetProcAddress(nt, "NtQueryInformationFile");
      if (!vfs_rp_query_object || !vfs_rp_query_file)
         return 0;
   }
   if (!handle || handle == INVALID_HANDLE_VALUE || !s || len < 4)
      return 0;

   /* "\Device\HarddiskVolume2\dir\file", where any junction or symlink
    * on the way led; left where the kernel writes it */
   status = vfs_rp_query_object((HANDLE)handle,
         VFS_RP_OBJECT_NAME_INFORMATION, buf, (ULONG)(cap * sizeof(WCHAR)),
         &got);
   if (VFS_RP_TOO_SMALL(status))
   {
      /* a name is at most 32767 characters */
      cap  = 32768 + 16;
      if (!(heap = (WCHAR*)malloc(cap * sizeof(WCHAR))))
         return 0;
      buf    = heap;
      status = vfs_rp_query_object((HANDLE)handle,
            VFS_RP_OBJECT_NAME_INFORMATION, buf,
            (ULONG)(cap * sizeof(WCHAR)), &got);
   }
   if (status < 0)
      goto end;
   name = ((const vfs_rp_string_t*)buf)->Buffer;
   n    = ((const vfs_rp_string_t*)buf)->Length / sizeof(WCHAR);

   /* A share: "\\server\share\file" */
   {
      size_t rest = 0;
      if (n > 12 && !_wcsnicmp(name, mup, 12))
         rest = 12;
      else if (n > 8 && !_wcsnicmp(name, L"\\??\\UNC\\", 8))
         rest = 8;
      else if (n > 25 && !_wcsnicmp(name, lanman, 25))
      {
         rest = 25;
         /* XP names a mapped drive's share ";Z:0000000000012345\server" */
         if (name[25] == L';')
         {
            while (rest < n && name[rest] != L'\\')
               rest++;
            if (++rest >= n)
               goto end;
         }
      }
      if (rest)
      {
         ret = vfs_rp_emit(s, len, "\\\\", name + rest, n - rest);
         goto end;
      }
   }

   /* "\??\C:\dir", already a drive's (Wine names files so) */
   if (n >= 6 && name[0] == L'\\' && name[1] == L'?' && name[2] == L'?'
         && name[3] == L'\\' && name[5] == L':'
         && (n == 6 || name[6] == L'\\'))
   {
      letter  = name[4];
      dev_len = 6;
   }
   else if (!(letter = vfs_rp_drive_of(name, n, drive, &dev_len)))
   {
      /* A volume mounted on a folder, not a letter: the mount manager
       * knows where, so here the system's own call is asked */
      if (!vfs_rp_final_name)
         vfs_rp_final_name = (vfs_rp_final_name_t)(void (*)(void))
            GetProcAddress(GetModuleHandleA("kernel32.dll"),
                  "GetFinalPathNameByHandleW");
      if (vfs_rp_final_name)
      {
         DWORD fl = vfs_rp_final_name((HANDLE)handle, buf, (DWORD)cap, 0);
         if (fl && fl < cap)
         {
            if (!wcsncmp(buf, L"\\\\?\\UNC\\", 8))
               ret = vfs_rp_emit(s, len, "\\\\", buf + 8, fl - 8);
            else if (!wcsncmp(buf, L"\\\\?\\", 4))
               ret = vfs_rp_emit(s, len, "", buf + 4, fl - 4);
            else
               ret = vfs_rp_emit(s, len, "", buf, fl);
         }
      }
      goto end;
   }
   prefix[0] = (char)letter;
   prefix[1] = ':';
   prefix[2] = '\0';

   /* On-disk case and long names, from the file system (Vista and
    * later), asked into the room past the name, so that where the file
    * system cannot tell, the name is still there */
   {
      size_t at  = ((size_t)(name + n - buf) + 2 + 1) & ~(size_t)1;
      ULONG *nfi = (ULONG*)(buf + at);
      status     = 0;
      if (     !vfs_rp_no_normalized
            && cap > at + 2 + 8
            && (status = vfs_rp_query_file((HANDLE)handle, &iosb, nfi,
               (ULONG)((cap - at) * sizeof(WCHAR)),
               VFS_RP_FILE_NORMALIZED_NAME_INFO)) >= 0)
      {
         ret = vfs_rp_emit(s, len, prefix, (const WCHAR*)(nfi + 1),
               *nfi / sizeof(WCHAR));
         goto end;
      }
      if (status == (LONG)0xC0000002L || status == (LONG)0xC0000003L)
         vfs_rp_no_normalized = 1;
   }

   /* Before Vista (and on Wine): the name as it was opened, its case
    * included; an 8.3 name made long, which GetLongPathNameW() does by
    * reading each component's directory, so only when one looks short */
   if (n < dev_len)
      goto end;
   if (n == dev_len)
   {
      ret = vfs_rp_emit(s, len, prefix, L"\\", 1);
      goto end;
   }
   {
      const WCHAR *rest = name + dev_len;
      size_t rn         = n - dev_len, k;
      bool shrt         = false;
      for (k = 0; k < rn; k++)
         if (rest[k] == L'~')
         {
            shrt = true;
            break;
         }
      if (shrt)
      {
         if (!vfs_rp_long_name)
            vfs_rp_long_name = (vfs_rp_long_name_t)(void (*)(void))
               GetProcAddress(GetModuleHandleA("kernel32.dll"),
                     "GetLongPathNameW");
         if (vfs_rp_long_name)
         {
            WCHAR *full = (WCHAR*)malloc((rn + 3 + 32768) * sizeof(WCHAR));
            if (full)
            {
               DWORD ll;
               full[0] = letter;
               full[1] = L':';
               memcpy(full + 2, rest, rn * sizeof(WCHAR));
               full[rn + 2] = L'\0';
               /* the same buffer for both is allowed */
               ll = vfs_rp_long_name(full, full, (DWORD)(rn + 3 + 32768));
               if (ll && ll < rn + 3 + 32768)
                  ret = vfs_rp_emit(s, len, "", full, ll);
               free(full);
               if (ret)
                  goto end;
            }
         }
      }
      ret = vfs_rp_emit(s, len, prefix, rest, rn);
   }
end:
   free(heap);
   return ret;
}

/* 95, 98 and ME: no links to follow, and none of the wide calls - they
 * are stubs there, failing.  The path made absolute and each component
 * that exists given its long name, in the case it has on disk, with the
 * ANSI calls; FindFirstFileA() rather than GetLongPathNameA(), which 95
 * does not have and which fails on a path that is not all there. */
static bool vfs_win9x_resolve(char *s, size_t len)
{
   WIN32_FIND_DATAA fd;
   wchar_t *scratch, *w;
   char *in, *full, *acc;
   size_t i, n, root;
   bool ok = false;

   /* The three ANSI path buffers and one reusable, aligned wide buffer. */
   scratch = (wchar_t*)malloc(MAX_PATH * (sizeof(*scratch) + 3));
   if (!scratch)
      return false;
   in   = (char*)(scratch + MAX_PATH);
   full = in + MAX_PATH;
   acc  = full + MAX_PATH;
   w = utf8_to_utf16_string_buf_or_alloc(s, scratch, MAX_PATH);
   if (!w)
      goto end;
   i = WideCharToMultiByte(CP_ACP, 0, w, -1, in, MAX_PATH, NULL, NULL);
   if (w != scratch)
      free(w);
   if (!i)
      goto end;
   n = GetFullPathNameA(in, MAX_PATH, full, NULL);
   if (!n || n >= MAX_PATH)
      goto end;

   /* The root stays as it is: "C:\" or "\\server\share\" */
   if (full[0] && full[1] == ':')
      root = (full[2] == '\\') ? 3 : 2;
   else if (full[0] == '\\' && full[1] == '\\')
   {
      unsigned seps = 0;
      for (root = 2; full[root]; root++)
      {
         if (IsDBCSLeadByte((BYTE)full[root]) && full[root + 1])
            root++;
         else if (full[root] == '\\' && ++seps == 2)
         {
            root++;
            break;
         }
      }
   }
   else
      goto end;
   memcpy(acc, full, root);
   acc[root] = '\0';

   for (i = root; full[i]; )
   {
      size_t k, at = strlen(acc);
      bool wild = false;
      HANDLE h;
      /* one component; a '\\' can be a DBCS trail byte */
      for (k = i; full[k] && full[k] != '\\'; k++)
      {
         if (full[k] == '*' || full[k] == '?')
            wild = true;
         if (IsDBCSLeadByte((BYTE)full[k]) && full[k + 1])
            k++;
      }
      if (at + (k - i) + 2 > MAX_PATH)
         goto end;
      memcpy(acc + at, full + i, k - i);
      acc[at + (k - i)] = '\0';
      if (    wild
          || (h = FindFirstFileA(acc, &fd)) == INVALID_HANDLE_VALUE)
      {
         /* not there (yet): the rest as it was given */
         if (at + strlen(full + i) + 1 > MAX_PATH)
            goto end;
         strcpy(acc + at, full + i);
         break;
      }
      FindClose(h);
      if (at + strlen(fd.cFileName) + 2 > MAX_PATH)
         goto end;
      strcpy(acc + at, fd.cFileName);
      if (full[k] == '\\')
      {
         strcat(acc, "\\");
         k++;
      }
      i = k;
   }

   {
      char *out;
      if (!MultiByteToWideChar(CP_ACP, 0, acc, -1, scratch, MAX_PATH))
         goto end;
      out = utf16_to_utf8_string_buf_or_alloc(scratch, s, len);
      if (out)
      {
         if (out != s)
         {
            strlcpy(s, out, len);
            free(out);
         }
         ok = true;
      }
   }
end:
   free(scratch);
   return ok;
}
#endif


static char *vfs_resolve_weak(char *s, size_t len)
{
/* No realpath() in these C libraries */
#if defined(RARCH_CONSOLE) || defined(__WINRT__) || defined(_XBOX) \
      || defined(PS2) || defined(PSP) || defined(VITA) \
      || defined(__PS3__) || defined(__PSL1GHT__) || defined(ORBIS) \
      || defined(_3DS) || defined(GEKKO) || defined(WIIU) \
      || defined(HAVE_LIBNX)
   (void)s;
   (void)len;
   return NULL;
#elif defined(_WIN32)
   /* Once _wfullpath has consumed the input, reuse that buffer for
    * successively shorter prefixes. Keep the full path for its tail. */
   wchar_t local[2 * MAX_PATH];
   wchar_t *head = local;
   size_t cap = MAX_PATH < PATH_MAX_LENGTH ? MAX_PATH : PATH_MAX_LENGTH;
   wchar_t *full = local + cap;
   size_t cut;
   size_t r_len        = 0;
   const wchar_t *tail = NULL;
   bool ok             = false;
   if (!s || !*s)
      return NULL;
   /* the high bit: 95, 98 or ME */
   if (GetVersion() & 0x80000000UL)
      return vfs_win9x_resolve(s, len) ? s : NULL;
   if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, head, (int)cap)
         || !_wfullpath(full, head, cap))
   {
      if (cap == PATH_MAX_LENGTH)
         return NULL;
      cap = PATH_MAX_LENGTH;
      if (!(head = (wchar_t*)malloc(2 * cap * sizeof(*head))))
         return NULL;
      full = head + cap;
      if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, head, (int)cap)
            || !_wfullpath(full, head, cap))
         goto end;
   }
   wcscpy(head, full);
   cut = wcslen(full);
   for (;;)
   {
      HANDLE h = CreateFileW(head, 0,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
      if (h != INVALID_HANDLE_VALUE)
      {
         r_len = vfs_win32_handle_path(h,
               (head[1] == L':') ? head[0] : 0, s, len);
         CloseHandle(h);
         if (r_len)
            tail = full + cut;
         break;
      }
      /* Drop the last component */
      while (cut > 0 && (full[cut - 1] == L'\\' || full[cut - 1] == L'/'))
         cut--;
      while (cut > 0 && full[cut - 1] != L'\\' && full[cut - 1] != L'/')
         cut--;
      if (cut == 0)
         break;
      wcsncpy(head, full, cut);
      head[cut] = L'\0';
   }
   if (!tail)
   {
      /* Nothing to resolve links with (a volume without a letter on
       * XP): the absolute, lexically resolved path is the answer */
      ok = vfs_rp_emit(s, len, "", full, wcslen(full)) != 0;
      goto end;
   }
   if (*tail)
   {
      size_t tn = wcslen(tail);
      if (s[r_len - 1] != '\\')
      {
         if (r_len + 2 > len)
            goto end;
         s[r_len++] = '\\';
         s[r_len]   = '\0';
      }
      if (!vfs_rp_emit(s + r_len, len - r_len, "", tail, tn))
         goto end;
   }
   ok = true;
end:
   if (head != local)
      free(head);
   return ok ? s : NULL;
#else
   /* head and joined in one block on the heap: two paths are more than
    * a thread's stack on the small targets can spare */
   char *head;
   char *joined;
   char *ret       = NULL;
   size_t cut;
   char *real_path = NULL;
   size_t joined_cap = PATH_MAX_LENGTH;
#if defined(PATH_MAX) && PATH_MAX > 0
   /* realpath requires a PATH_MAX destination even for a short path. */
   if (joined_cap < PATH_MAX)
      joined_cap = PATH_MAX;
#endif
   if (!s || !*s || !(head = (char*)malloc(PATH_MAX_LENGTH + joined_cap)))
      return NULL;
   joined = head + PATH_MAX_LENGTH;
   if (strlcpy(head, s, PATH_MAX_LENGTH) >= PATH_MAX_LENGTH)
      goto end;
   cut = strlen(head);
   for (;;)
   {
      /* realpath() fails on a path that does not exist (yet): back
       * one component at a time until a leading part does */
#if defined(PATH_MAX) && PATH_MAX > 0
      real_path = realpath(head, joined);
#else
      real_path = realpath(head, NULL);
#endif
      if (real_path)
         break;
      while (cut > 0 && s[cut - 1] == '/')
         cut--;
      while (cut > 0 && s[cut - 1] != '/')
         cut--;
      if (cut == 0)
         break;
      /* The leading part, without its closing slash unless it is the root */
      head[cut > 1 ? cut - 1 : cut] = '\0';
   }
   if (!real_path)
   {
      /* No part of it exists: by its text alone */
      if (strlcpy(joined, s, PATH_MAX_LENGTH) >= PATH_MAX_LENGTH)
         goto end;
   }
   else
   {
      const char *tail = s + cut;
#if defined(PATH_MAX) && PATH_MAX > 0
      size_t _len = strlen(joined);
#else
      size_t _len = strlcpy(joined, real_path, PATH_MAX_LENGTH);
      free(real_path);
#endif
      if (_len >= PATH_MAX_LENGTH)
         goto end;
      if (*tail)
      {
         if (_len + 1 + strlen(tail) >= PATH_MAX_LENGTH)
            goto end;
         if (_len == 0 || joined[_len - 1] != '/')
            joined[_len++] = '/';
         strlcpy(joined + _len, tail, PATH_MAX_LENGTH - _len);
      }
   }
   if (!path_resolve_lexical_into(joined, head))
      goto end;
   strlcpy(s, head, len);
   ret = s;
end:
   free(head);
   return ret;
#endif
}


int retro_vfs_resolve_path_impl(char *s, size_t len)
{
   return vfs_resolve_weak(s, len) ? 0 : -1;
}

int retro_vfs_file_get_real_path_impl(libretro_vfs_implementation_file *stream,
      char *s, size_t len)
{
   if (!stream || !s || !len || stream->scheme != VFS_SCHEME_NONE)
      return -1;
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   {
      HANDLE handle = stream->fh;
      const char *orig = stream->orig_path;
      /* 95, 98 and ME: no links, and no name from a handle - the path
       * it was opened by, made long and given its case on disk */
      if (GetVersion() & 0x80000000UL)
      {
         if (!orig || strlcpy(s, orig, len) >= len)
            return -1;
         return vfs_win9x_resolve(s, len) ? 0 : -1;
      }
      if (!handle || handle == INVALID_HANDLE_VALUE)
      {
         if (!stream->fp)
            return -1;
         handle = (HANDLE)_get_osfhandle(_fileno(stream->fp));
         if (handle == INVALID_HANDLE_VALUE)
            return -1;
      }
      return vfs_win32_handle_path(handle,
            (orig && orig[0] && orig[1] == ':')
            ? (wchar_t)(unsigned char)orig[0] : 0, s, len) ? 0 : -1;
   }
#elif defined(_WIN32) || defined(RARCH_CONSOLE) || defined(PS2) \
      || defined(PSP) || defined(VITA) || defined(__PS3__) \
      || defined(__PSL1GHT__) || defined(ORBIS) || defined(_3DS) \
      || defined(GEKKO) || defined(WIIU) || defined(HAVE_LIBNX)
   return -1;
#else
   {
      int fd = stream->fd;
      if (fd < 0 && stream->fp)
         fd = fileno(stream->fp);
#if defined(__APPLE__) && defined(F_GETPATH)
      /* the name the kernel has for the open file */
      if (fd >= 0)
      {
#if PATH_MAX <= 1024
         char buf[1024];
         if (fcntl(fd, F_GETPATH, buf) != -1 && strlcpy(s, buf, len) < len)
            return 0;
#else
         char *buf = (char*)malloc(PATH_MAX);
         if (buf)
         {
            bool ok = fcntl(fd, F_GETPATH, buf) != -1 && strlcpy(s, buf, len) < len;
            free(buf);
            if (ok)
               return 0;
         }
#endif
      }
#endif
#if defined(__linux__)
      /* /proc's link to the open file; a file since removed is named
       * "... (deleted)" there, which is no path */
      if (fd >= 0)
      {
         char link[32];
         ssize_t r;
         sprintf(link, "/proc/self/fd/%d", fd);
         r = readlink(link, s, len - 1);
         if (r > 0 && (size_t)r < len - 1 && s[0] == '/')
         {
            s[r] = '\0';
            if (!(r > 10 && !strcmp(s + r - 10, " (deleted)")))
               return 0;
         }
      }
#endif
      /* elsewhere, or with no /proc: the path it was opened by */
      if (stream->orig_path)
      {
         char *r = realpath(stream->orig_path, NULL);
         if (r)
         {
            size_t l = strlcpy(s, r, len);
            free(r);
            if (l < len)
               return 0;
         }
      }
      return -1;
   }
#endif
}

/* Allocation unit of the filesystem holding this file: the smallest span
 * retro_vfs_file_punch_hole_impl can actually free. 0 when unknown.
 *
 * This exists so a caller never has to reach for the descriptor itself.
 * On NTFS this is the compression unit rather than the cluster, because
 * that is what the filesystem actually deallocates in.
 *
 * PCSX2's ATA backend derived both the cluster size and the filesystem
 * name by calling
 * GetFinalPathNameByHandle on a HANDLE it pulled out of a FILE*, which is
 * the one thing that kept it off the VFS -- the question is about the
 * filesystem, not the file, and the backend that owns the handle is the
 * right place to answer it. */
int64_t retro_vfs_file_get_sparse_granularity_impl(
      libretro_vfs_implementation_file *stream)
{
   if (!stream)
      return 0;

/* Excludes __WINRT__ for the same reason features_cpu.c does: the probe
 * below reaches kernel32 through GetModuleHandle, and that entry point is
 * not in the Windows Store API partition -- dylib_proc() says as much and
 * refuses to call it there.  A UWP build reports "unknown" and skips
 * sparse handling, which is already the documented behaviour for any
 * system that cannot resolve these names. */
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   {
      /* Both answers come from the volume the handle is on, through
       * ntdll: its allocation unit and its file system's name.  No path
       * to resolve first (a junction cannot mislead it, a volume mounted
       * on a folder is no harder), nothing allocated, and from NT 4.0 on.
       * 9x has no such call and reports "unknown". */
      struct
      {
         LARGE_INTEGER total;
         LARGE_INTEGER available;
         ULONG         sectors_per_unit;
         ULONG         bytes_per_sector;
      } size_info;
      union
      {
         void *align;
         struct
         {
            ULONG attributes;
            LONG  max_component;
            ULONG name_bytes;
            WCHAR name[32];
         } info;
      } fs;
      vfs_rp_iosb_t iosb;
      HANDLE        handle = stream->fh;
      int64_t       cluster;

      if (!vfs_rp_query_volume)
      {
         HMODULE nt = GetModuleHandleA("ntdll.dll");
         if (!nt || !(vfs_rp_query_volume = (vfs_rp_query_volume_t)
                  (void (*)(void))GetProcAddress(nt,
                     "NtQueryVolumeInformationFile")))
            return 0;
      }

      if (!handle || handle == INVALID_HANDLE_VALUE)
      {
         if (!stream->fp)
            return 0;
         handle = (HANDLE)_get_osfhandle(_fileno(stream->fp));
         if (handle == INVALID_HANDLE_VALUE)
            return 0;
      }

      if (vfs_rp_query_volume(handle, &iosb, &size_info, sizeof(size_info),
               VFS_RP_FS_SIZE_INFORMATION) < 0)
         return 0;
      cluster = (int64_t)size_info.sectors_per_unit
              * (int64_t)size_info.bytes_per_sector;

      /* On NTFS the cluster size is not the answer. A sparse file is
       * deallocated in compression units, which are 16 clusters, capped
       * at 64K -- so a 4K-cluster volume, the common case, frees in 64K
       * chunks and punching a single 4K cluster frees nothing at all.
       * Other filesystems deallocate by cluster, so the cluster size
       * stands.  A name longer than the room here is not "NTFS". */
      if (     vfs_rp_query_volume(handle, &iosb, &fs.info, sizeof(fs.info),
                  VFS_RP_FS_ATTRIBUTE_INFORMATION) >= 0
            && fs.info.name_bytes == 4 * sizeof(WCHAR)
            && !wcsncmp(fs.info.name, L"NTFS", 4))
      {
         const int64_t unit = cluster * 16;
         return (unit > 65536) ? 65536 : unit;
      }

      return cluster;
   }
#elif !defined(_WIN32) && !defined(VITA) && !defined(PSP) && !defined(PS2) && !defined(ORBIS) && !defined(GEKKO) && !defined(_3DS)
   {
      struct stat st;
      int         fd = stream->fd;

      if (fd < 0)
      {
         if (!stream->fp)
            return 0;
         fd = fileno(stream->fp);
         if (fd < 0)
            return 0;
      }

      if (fstat(fd, &st) != 0)
         return 0;
      if (st.st_blksize > 0)
         return (int64_t)st.st_blksize;
   }
#endif
   return 0;
}

int retro_vfs_file_punch_hole_impl(libretro_vfs_implementation_file *stream,
      int64_t offset, int64_t len)
{
   if (!stream || offset < 0 || len <= 0)
      return -1;

#if defined(_WIN32) && !defined(_XBOX)
   {
      RETRO_FILE_ZERO_DATA_INFORMATION zero_info;
      DWORD                      returned = 0;
      HANDLE                     handle   = stream->fh;
      int64_t                    fp_pos   = -1;
      BOOL                       ok;
#ifdef VFS_NATIVE
      /* the range zeroed in the file, not in the buffer */
      if (stream->hints & RFILE_HINT_WIN32_NATIVE)
      {
         if (vfs_native_flush(stream) != 0)
            return -1;
         stream->nbuf_len = 0;
      }
#endif

      if (!handle || handle == INVALID_HANDLE_VALUE)
      {
         /* writes stdio still holds go in first, so the range is zero */
         if (     !stream->fp
               || (fp_pos = retro_vfs_fp_settle(stream->fp)) < 0)
            return -1;
         handle = (HANDLE)_get_osfhandle(_fileno(stream->fp));
         if (handle == INVALID_HANDLE_VALUE)
         {
            retro_vfs_fp_seek64(stream->fp, fp_pos, SEEK_SET);
            return -1;
         }
      }

      /* The file has to be marked sparse before a zero-data range does
       * anything; on a non-sparse file the call succeeds and writes real
       * zeroes, which is correct but saves nothing. Marking is idempotent. */
      {
         DWORD tmp = 0;
         DeviceIoControl(handle, RA_FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &tmp, NULL);
      }

      zero_info.FileOffset.QuadPart      = offset;
      zero_info.BeyondFinalZero.QuadPart = offset + len;

      ok = DeviceIoControl(handle, RA_FSCTL_SET_ZERO_DATA, &zero_info,
            sizeof(zero_info), NULL, 0, &returned, NULL);
      if (fp_pos >= 0)
         retro_vfs_fp_seek64(stream->fp, fp_pos, SEEK_SET);
      return ok ? 0 : -1;
   }
/* fallocate() sits behind _GNU_SOURCE in glibc (it is gated on __USE_GNU),
 * so whether it is *declared* depends on the consumer's feature-test
 * macros rather than on anything this file controls.  <linux/falloc.h>
 * supplies FALLOC_FL_PUNCH_HOLE either way, so testing the flag alone
 * leaves a consumer that does not define _GNU_SOURCE calling an
 * undeclared function -- a warning today, an error on stricter
 * compilers, and wrong argument passing for the off_t pair on 32-bit.
 * Require the declaration too, and fall through to the unsupported
 * path when it is absent. uClibc declares it only from uClibc-ng 1.0
 * on, and only with its Linux-specific API enabled. */
#elif defined(__linux__) && !defined(VFS_ANDROID_PRE_LOLLIPOP) \
      && defined(FALLOC_FL_PUNCH_HOLE) \
      && (defined(_GNU_SOURCE) || defined(__USE_GNU)) \
      && (!defined(__UCLIBC__) || (defined(__UCLIBC_LINUX_SPECIFIC__) \
         && defined(__UCLIBC_MAJOR__) && __UCLIBC_MAJOR__ >= 1))
   {
      int     fd     = stream->fd;
      int64_t fp_pos = -1;
      int     ok;

      if (fd < 0)
      {
         /* writes stdio holds go in first, so the range is zero */
         if (     !stream->fp
               || (fp_pos = retro_vfs_fp_settle(stream->fp)) < 0)
            return -1;
         fd = fileno(stream->fp);
      }

      ok =   fd >= 0
          && fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
               (off_t)offset, (off_t)len) == 0;
      if (fp_pos >= 0)
         retro_vfs_fp_seek64(stream->fp, fp_pos, SEEK_SET);
      return ok ? 0 : -1;
   }
#else
   /* No hole punching on this platform. */
   (void)offset;
   (void)len;
   return -1;
#endif
}

int64_t retro_vfs_file_truncate_impl(libretro_vfs_implementation_file *stream, int64_t len)
{
   /* The descriptor itself on the descriptor path, the stream's below */
   int     fd     = -1;
   int     done   = 0;
   int64_t fp_pos = -1; /* the stdio stream's, to go back to */
#ifdef VFS_HAVE_MTP
   if (stream && stream->scheme == VFS_SCHEME_MTP)
      return -1;
#endif
#ifdef VFS_NATIVE
   /* The handle's end moved to @len, after the writes the buffer holds;
    * what it held as read may lie past the new end */
   if (stream && (stream->hints & RFILE_HINT_WIN32_NATIVE))
   {
      LONG hi = (LONG)((uint64_t)len >> 32);
      if (     len < 0
            || !(stream->hints & RFILE_HINT_NATIVE_WRITE)
            || vfs_native_flush(stream) != 0)
         return -1;
      stream->nbuf_len = 0;
      SetLastError(NO_ERROR);
      if (     (SetFilePointer(stream->fh, (LONG)(DWORD)(len & 0xffffffff), &hi,
                  FILE_BEGIN) == INVALID_SET_FILE_POINTER
               && GetLastError() != NO_ERROR)
            || !SetEndOfFile(stream->fh))
         return -1;
      stream->size = len;
      return 0;
   }
#endif
   if (stream)
   {
      if (stream->hints & RFILE_HINT_UNBUFFERED)
      {
#ifdef VFS_HAVE_FILE_MAPPING
         /* A mapped stream is read only */
         if (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)
            return -1;
#endif
         fd = stream->fd;
      }
      /* writes stdio still holds go in first, and are cut with the rest */
      else if (stream->fp
            && (fp_pos = retro_vfs_fp_settle(stream->fp)) >= 0)
#ifdef _WIN32
         fd = _fileno(stream->fp);
#elif !defined(VITA) && !defined(PSP) && !defined(PS2) && !defined(ORBIS)
         fd = fileno(stream->fp);
#else
         fd = -1;
#endif
   }
#ifdef _WIN32
   /* _chsize takes a long and silently truncates lengths > LONG_MAX
    * (2 GiB on Windows) -- present on all Windows CRTs including
    * VC6.  _chsize_s takes __int64 and was added in the Secure CRT
    * (VS 2005, _MSC_VER 1400).  Prefer the 64-bit variant when
    * available, and on older MSVC / MinGW with legacy msvcrt fall
    * back to _chsize only for lengths that fit in long -- return
    * an error for larger lengths rather than silently truncating
    * the file. */
#if defined(_MSC_VER) && _MSC_VER >= 1400
   done = fd >= 0 && _chsize_s(fd, len) == 0;
#else
   done =   fd >= 0 && len >= 0 && len <= (int64_t)LONG_MAX
         && _chsize(fd, (long)len) == 0;
#endif
#elif !defined(VITA) && !defined(PSP) && !defined(PS2) && !defined(ORBIS)
   done = fd >= 0 && ftruncate(fd, (off_t)len) == 0;
#else
   (void)fd;
#endif
   if (fp_pos >= 0)
      retro_vfs_fp_seek64(stream->fp, fp_pos, SEEK_SET);
   if (!done)
      return -1;
   stream->size   = len;
   stream->hints &= ~RFILE_HINT_SIZE_STALE;
   return 0;
}

int64_t retro_vfs_file_tell_impl(libretro_vfs_implementation_file *stream)
{
   if (!stream)
      return -1;

#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
      return (int64_t)stream->npos;
#endif
   if ((stream->hints & RFILE_HINT_UNBUFFERED) == 0)
   {
#ifdef HAVE_CDROM
      if (stream->scheme == VFS_SCHEME_CDROM)
         return retro_vfs_file_tell_cdrom(stream);
#endif
#ifdef VFS_HAVE_MTP
      if (stream->scheme == VFS_SCHEME_MTP)
         return vfs_mtp_tell(stream->mtp);
#endif
#ifdef HAVE_SMBCLIENT
      if (stream->scheme == VFS_SCHEME_SMB)
         return retro_vfs_file_tell_smb(stream);
#endif
#ifdef HAVE_NFSCLIENT
      if (stream->scheme == VFS_SCHEME_NFS)
         return retro_vfs_file_tell_nfs(stream);
#endif
      if (stream->stdio_pos < 0)
         stream->stdio_pos = retro_vfs_fp_tell64(stream->fp);
      return stream->stdio_pos;
   }
#ifdef VFS_HAVE_FILE_MAPPING
   /* Need to check stream->mapped because this function
    * is called in filestream_open() */
   if (stream->mapped && (stream->hints &
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS))
      return stream->mappos;
#endif
   return retro_vfs_fd_seek64(stream->fd, 0, SEEK_CUR);
}

int64_t retro_vfs_file_seek_impl(libretro_vfs_implementation_file *stream,
      int64_t offset, int seek_position)
{
   return retro_vfs_file_seek_internal(stream, offset, seek_position);
}

int64_t retro_vfs_file_view_impl(libretro_vfs_implementation_file *stream,
      uint64_t len, const uint8_t **ptr)
{
   if (!stream || !ptr || len > (uint64_t)INT64_MAX)
      return -1;

#ifdef VFS_NATIVE
   /* A small read may have fetched an entire buffer. Lend its tail
    * until the next operation on this handle. Leave refills to read,
    * which can bypass the buffer for large requests. */
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
   {
      uint64_t off = stream->npos - stream->nbuf_at;
      if ((stream->hints & RFILE_HINT_NATIVE_WRITE) || off >= stream->nbuf_len)
         return -1;
      if (len > stream->nbuf_len - off)
         len = stream->nbuf_len - off;
      *ptr = (const uint8_t*)stream->buf + (size_t)off;
      stream->npos += len;
      return (int64_t)len;
   }
#endif
   if ((stream->hints & RFILE_HINT_UNBUFFERED) == 0)
   {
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
#ifdef VFS_HAVE_FILE_MAPPING
   if (stream->mapped
         && (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS))
   {
      if (stream->mappos >= stream->mapsize)
         return stream->mappos == stream->mapsize && !vfs_map_lost(stream) ? 0 : -1;
      if (len > stream->mapsize - stream->mappos)
         len = stream->mapsize - stream->mappos;
#if defined(_WIN32) && !defined(_XBOX) && !defined(HAVE_MMAP)
      vfs_win32_readahead(stream, stream->mappos, len);
#endif
      if (vfs_map_lost(stream) && !vfs_mend(stream, EIO))
         return -1;
      *ptr             = &stream->mapped[stream->mappos];
      stream->mappos  += len;
      return (int64_t)len;
   }
#endif
   return -1;
}

int64_t retro_vfs_file_read_impl(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len)
{
   if (!stream || !s)
      return -1;

   /* A length with the top bit set is a negative int64 that arrived
    * through the unsigned parameter - no legitimate caller reads 8EiB.
    * The stdio path below hands len to fread() unclamped, where bionic
    * FORTIFY turns it into a process abort (observed in the field);
    * fail the read instead, like the mapped path's clamp below already
    * does for its overflow case. */
   if (len > (uint64_t)INT64_MAX)
      return -1;

#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
      return vfs_native_read(stream, s, len);
#endif
   if ((stream->hints & RFILE_HINT_UNBUFFERED) == 0)
   {
#ifdef HAVE_CDROM
      if (stream->scheme == VFS_SCHEME_CDROM)
         return retro_vfs_file_read_cdrom(stream, s, len);
#endif
#ifdef VFS_HAVE_MTP
      if (stream->scheme == VFS_SCHEME_MTP)
         return vfs_mtp_read(stream->mtp, s, len);
#endif
#ifdef HAVE_SMBCLIENT
      if (stream->scheme == VFS_SCHEME_SMB)
         return retro_vfs_file_read_smb(stream, s, len);
#endif
#ifdef HAVE_NFSCLIENT
      if (stream->scheme == VFS_SCHEME_NFS)
         return retro_vfs_file_read_nfs(stream, s, len);
#endif
      /* bionic's stdio dispatches fread through the FILE's int-typed
       * read callback: a single count above INT_MAX truncates to a
       * negative int inside libc, __sread sign-extends it back into
       * read(), and FORTIFY aborts the process ("read: count ... >
       * SSIZE_MAX").  Chunk the transfer so no single libc call sees
       * a count any stdio cannot take. */
      {
         uint8_t *p     = (uint8_t*)s;
         uint64_t total = 0;
#ifdef VFS_MEND_POSIX
         bool mended    = false;
         int64_t from   = stream->stdio_pos;
         if (from < 0)
            from        = stream->stdio_pos = retro_vfs_fp_tell64(stream->fp);
#endif
         while (len != 0)
         {
            size_t _chunk = (len > VFS_STDIO_IO_CHUNK_MAX)
                  ? (size_t)VFS_STDIO_IO_CHUNK_MAX : (size_t)len;
            size_t _got   = fread(p, 1, _chunk, stream->fp);
            total        += _got;
            if (_got < _chunk)
            {
               if (ferror(stream->fp))
               {
#ifdef VFS_MEND_POSIX
                  int err  = errno;
                  bool now = !mended && from >= 0 && vfs_mend(stream, err);
                  if (now || stream->gone)
                  {
                     /* From what this read has of it on, or, for the next
                      * one, from where it began */
                     int64_t at = now ? from + (int64_t)total : from;
                     clearerr(stream->fp);
                     if (retro_vfs_fp_seek64(stream->fp, at, SEEK_SET) == 0)
                     {
                        if (now)
                        {
                           mended = true;
                           p     += _got;
                           len   -= _got;
                           continue;
                        }
                        stream->stdio_pos = at;
                        return -1;
                     }
                  }
#endif
                  /* past an error, where it stands is stdio's to say */
                  stream->stdio_pos = -1;
                  return -1;
               }
               break;
            }
            p            += _got;
            len          -= _got;
         }
         if (stream->stdio_pos >= 0)
            stream->stdio_pos += (int64_t)total;
         vfs_gone_set(stream, 0);
         return (int64_t)total;
      }
   }
#ifdef VFS_HAVE_FILE_MAPPING
   if (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)
   {
      if (stream->mappos >= stream->mapsize)
      {
         /* At or past EOF: 0 bytes is the correct return for
          * fread-style semantics on a legitimate read that reached
          * EOF, -1 if we were already past EOF (corrupt state). */
         if (stream->mappos == stream->mapsize && !vfs_map_lost(stream))
            return 0;
         return -1;
      }

      /* Clamp len against the remaining mapped bytes.  Done as an
       * unsigned subtraction *before* computing mappos+len to avoid
       * integer overflow: mappos+len can wrap past mapsize when
       * both operands are large uint64_t values, defeating the
       * naive "mappos + len > mapsize" bound check. */
      {
         uint64_t remaining = stream->mapsize - stream->mappos;
         if (len > remaining)
            len = remaining;
      }

#if defined(_WIN32) && !defined(_XBOX) && !defined(HAVE_MMAP)
      vfs_win32_readahead(stream, stream->mappos, len);
#endif
      memcpy(s, &stream->mapped[stream->mappos], (size_t)len);
      if (vfs_map_lost(stream))
      {
         /* zeros, if it was lost before: read anew once it is back */
         if (!vfs_mend(stream, EIO))
            return -1;
         memcpy(s, &stream->mapped[stream->mappos], (size_t)len);
         if (vfs_map_lost(stream))
            return -1;
      }
      vfs_gone_set(stream, 0);
      stream->mappos += len;

      return (int64_t)len;
   }
#endif

   /* One read() moves at most MAX_RW_COUNT (INT_MAX & PAGE_MASK) on
    * Linux and returns short past it, so a large request needs the
    * same chunk loop as the stdio path to honor the full count. */
   {
      uint8_t *p     = (uint8_t*)s;
      uint64_t total = 0;
#ifdef VFS_MEND_POSIX
      bool mended    = false;
#endif
      while (len != 0)
      {
         size_t  _chunk = (len > VFS_STDIO_IO_CHUNK_MAX)
               ? (size_t)VFS_STDIO_IO_CHUNK_MAX : (size_t)len;
#if defined(VITA)
         ssize_t _got   = (ssize_t)sceIoRead((SceUID)stream->fd, p, (SceSize)_chunk);
#elif defined(VFS_FD_HANDLE)
         DWORD   _did   = 0;
         ssize_t _got   = ReadFile((HANDLE)_get_osfhandle(stream->fd), p,
               (DWORD)_chunk, &_did, NULL) ? (ssize_t)_did : -1;
#else
         ssize_t _got   = read(stream->fd, p, (unsigned)_chunk);
#if defined(_POSIX_VERSION)
         if (_got < 0 && errno == EINTR)
            continue;
#endif
#endif
#ifdef VFS_MEND_POSIX
         if (_got < 0 && !mended && vfs_mend(stream, errno))
         {
            mended = true;
            continue;
         }
#endif
         if (_got < 0)
            return (total != 0) ? (int64_t)total : -1;
         total += (uint64_t)_got;
         if ((size_t)_got < _chunk)
            break;
         p     += _got;
         len   -= (uint64_t)_got;
      }
      vfs_gone_set(stream, 0);
      return (int64_t)total;
   }
}

int64_t retro_vfs_file_write_impl(libretro_vfs_implementation_file *stream, const void *s, uint64_t len)
{
   int64_t pos = 0;
   ssize_t ret = -1;

   if (!stream)
      return -1;

#ifdef VFS_HAVE_MTP
   if (stream->scheme == VFS_SCHEME_MTP)
      return -1;
#endif
#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
      return vfs_native_write(stream, s, len);
#endif
   if ((stream->hints & RFILE_HINT_UNBUFFERED) == 0)
   {
#ifdef HAVE_NFSCLIENT
      if (stream->scheme == VFS_SCHEME_NFS)
      {
         pos = retro_vfs_file_tell_nfs(stream);
         ret = retro_vfs_file_write_nfs(stream, s, len);
         if (ret != -1 && pos + ret > stream->size)
            stream->size = pos + ret;
         return ret;
      }
#endif
#ifdef HAVE_SMBCLIENT
      if (stream->scheme == VFS_SCHEME_SMB)
      {
         pos = retro_vfs_file_tell_smb(stream);
         ret = retro_vfs_file_write_smb(stream, s, len);
         if (ret != -1 && pos + ret > stream->size)
            stream->size = pos + ret;
         return ret;
      }
#endif
      /* the position kept, so no tell per write; stdio asked once
       * where it is not known */
      pos = retro_vfs_file_tell_impl(stream);
      /* Same int-typed stdio callback contract as the read side:
       * chunk so no single fwrite count exceeds what bionic takes. */
      {
         const uint8_t *p = (const uint8_t*)s;
         uint64_t total   = 0;
         while (len != 0)
         {
            size_t _chunk = (len > VFS_STDIO_IO_CHUNK_MAX)
                  ? (size_t)VFS_STDIO_IO_CHUNK_MAX : (size_t)len;
            size_t _put   = fwrite(p, 1, _chunk, stream->fp);
            total        += _put;
            if (_put < _chunk)
               break;
            p            += _put;
            len          -= _put;
         }
         ret = (ssize_t)total;
         /* a short write leaves stdio's position its own to say */
         stream->stdio_pos = (len != 0 || pos < 0) ? -1
            : pos + (int64_t)total;
      }

      if (ret > 0 && pos + ret > stream->size)
         stream->size = pos + ret;

      return ret;
   }
#ifdef VFS_HAVE_FILE_MAPPING
   if (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)
      return -1;
#endif

#ifndef VFS_SIZE_LAZY
   pos = retro_vfs_file_tell_impl(stream);
#endif
   /* write() shares read()'s MAX_RW_COUNT clamp; loop for the full
    * count. */
   {
      const uint8_t *p = (const uint8_t*)s;
      uint64_t total   = 0;
      while (len != 0)
      {
         size_t  _chunk = (len > VFS_STDIO_IO_CHUNK_MAX)
               ? (size_t)VFS_STDIO_IO_CHUNK_MAX : (size_t)len;
#if defined(VITA)
         ssize_t _put   = (ssize_t)sceIoWrite((SceUID)stream->fd, p, (SceSize)_chunk);
#else
         ssize_t _put   = write(stream->fd, p, (unsigned)_chunk);
#if defined(_POSIX_VERSION)
         if (_put < 0 && errno == EINTR)
            continue;
#endif
#endif
         if (_put < 0)
         {
            if (total == 0)
               return -1;
            break;
         }
         total += (uint64_t)_put;
         if ((size_t)_put < _chunk)
            break;
         p     += _put;
         len   -= (uint64_t)_put;
      }
      ret = (ssize_t)total;
   }

#ifdef VFS_SIZE_LAZY
   /* No position asked before every write: the size is asked of the
    * file when someone wants it */
   if (ret > 0)
      stream->hints |= RFILE_HINT_SIZE_STALE;
#else
   if (ret != -1 && pos + ret > stream->size)
      stream->size = pos + ret;
#endif

   return ret;
}

/* Pieces handed to one writev(): within every POSIX IOV_MAX (16 at
 * the least), and the stack array stays small */
#define VFS_WRITEV_MAX 16

#ifdef VFS_HAVE_WRITEV
static VFS_NOINLINE int64_t vfs_writev_descriptor(
      libretro_vfs_implementation_file *stream,
      const struct retro_vfs_span *spans, size_t count)
{
   int64_t total = 0;
   const struct retro_vfs_span *end = spans + count;
#ifndef VFS_SIZE_LAZY
   int64_t pos = retro_vfs_file_tell_impl(stream);
#endif
   while (spans != end)
   {
      struct iovec iov[VFS_WRITEV_MAX];
      int used = 0;
      size_t want = 0;
      ssize_t put;

      /* Empty pieces consume neither vector slots nor syscalls.
       * Leave a piece beyond the byte limit for the next batch. */
      while (spans != end && used < VFS_WRITEV_MAX)
      {
         const struct retro_vfs_span *piece;
         size_t len;
         while (!(len = spans->len))
            if (++spans == end)
               goto batch_ready;
         if (len > VFS_STDIO_IO_CHUNK_MAX - want)
            break;
         piece = spans++;
         iov[used].iov_base = (void*)piece->data;
         iov[used].iov_len  = len;
         used++;
         want += len;
      }
batch_ready:
      if (!want)
      {
         int64_t one;
         if (spans == end)
            break;
         one = retro_vfs_file_write_impl(stream,
               spans->data, spans->len);
         if (one < 0)
            return total ? total : -1;
         total += one;
         if ((uint64_t)one < spans->len)
            return total;
         spans++;
         continue;
      }
      do
      {
         /* A sparse batch or the tail of a full batch can reduce
          * to one piece. Avoid importing a vector for that write. */
         if (used == 1)
            put = write(stream->fd, iov[0].iov_base, want);
         else
            put = writev(stream->fd, iov, used);
      } while (put < 0 && errno == EINTR);
      if (put < 0)
         return total ? total : -1;
      total += put;
#ifdef VFS_SIZE_LAZY
      if (put > 0)
         stream->hints |= RFILE_HINT_SIZE_STALE;
#else
      if (pos >= 0 && pos + total > stream->size)
         stream->size = pos + total;
#endif
      if ((size_t)put < want)
         return total;
   }
   return total;
}
#endif

int64_t retro_vfs_file_writev_impl(libretro_vfs_implementation_file *stream,
      const struct retro_vfs_span *spans, size_t count)
{
   int64_t total = 0;
   size_t  i     = 0;

   if (!stream || (count && !spans))
      return -1;

   if (!count)
      return 0;
   if (count == 1)
      return spans[0].len ? retro_vfs_file_write_impl(stream,
            spans[0].data, spans[0].len) : 0;

#ifdef VFS_HAVE_WRITEV
   if (     (stream->hints & RFILE_HINT_UNBUFFERED)
         && stream->scheme == VFS_SCHEME_NONE)
      return vfs_writev_descriptor(stream, spans, count);
#endif

   /* One write per piece, through whatever this stream writes with */
   for (; i < count; i++)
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

/* Positional I/O: at an offset given with the call, leaving the stream's
 * position alone, from any number of threads at once on one stream with
 * no lock - pread()/pwrite() where there is one, a handle of the stream's
 * own with OVERLAPPED offsets on Windows, the mapping where the stream is
 * mapped. -1 where the platform or the stream's scheme (cdrom://, smb://,
 * nfs://, SAF) has none: the caller seeks and reads under a lock of its
 * own, as before. They act on the file itself: bytes written with
 * retro_vfs_file_write_impl and not flushed yet are not seen. */
#ifdef VFS_POSITIONAL_WIN32
/* ntdll's NtCreateFile, as every NT exports it; the structures under
 * names of their own, since not every SDK declares them */
typedef struct
{
   USHORT  length;
   USHORT  max_length;
   wchar_t *buffer;
} vfs_nt_name_t;

typedef struct
{
   ULONG          length;
   HANDLE         root;
   vfs_nt_name_t *name;
   ULONG          attributes;
   void          *security;
   void          *qos;
} vfs_nt_attr_t;

typedef struct
{
   void     *status;
   ULONG_PTR information;
} vfs_nt_iosb_t;

typedef LONG (WINAPI *vfs_nt_create_file_t)(HANDLE*, DWORD, vfs_nt_attr_t*,
      vfs_nt_iosb_t*, void*, ULONG, ULONG, ULONG, ULONG, void*, ULONG);

/* True when @made is open on the same file as @base */
static bool vfs_positional_same_file(HANDLE base, HANDLE made)
{
   BY_HANDLE_FILE_INFORMATION a, b;
   return GetFileInformationByHandle(base, &a)
      && GetFileInformationByHandle(made, &b)
      && (a.nFileIndexHigh | a.nFileIndexLow)
      && a.dwVolumeSerialNumber == b.dwVolumeSerialNumber
      && a.nFileIndexHigh       == b.nFileIndexHigh
      && a.nFileIndexLow        == b.nFileIndexLow;
}

#ifndef VFS_WIN32_FORCE_PATH_REOPEN
/* The file @base is open on, opened again relative to @base itself with
 * an empty name: read-write where it may be, else read-only */
static HANDLE vfs_positional_reopen_handle(HANDLE base, bool overlapped)
{
   static wchar_t       empty[1];
   vfs_nt_create_file_t create;
   vfs_nt_name_t        name;
   vfs_nt_attr_t        attr;
   vfs_nt_iosb_t        iosb;
   HMODULE              nt = GetModuleHandleA("ntdll.dll");
   HANDLE               made;
   ULONG                options;
   if (!nt || !(create = (vfs_nt_create_file_t)(void (*)(void))
            GetProcAddress(nt, "NtCreateFile")))
      return INVALID_HANDLE_VALUE;
   name.length     = 0;
   name.max_length = sizeof(empty);
   name.buffer     = empty;
   attr.length     = sizeof(attr);
   attr.root       = base;
   attr.name       = &name;
   attr.attributes = 0x40;                       /* OBJ_CASE_INSENSITIVE */
   attr.security   = NULL;
   attr.qos        = NULL;
   /* FILE_OPEN, FILE_NON_DIRECTORY_FILE, and FILE_SYNCHRONOUS_IO_NONALERT
    * unless overlapped */
   options         = overlapped ? 0x40 : (0x40 | 0x20);
   if (create(&made, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE
            | FILE_READ_ATTRIBUTES, &attr, &iosb, NULL, 0,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            1, options, NULL, 0) >= 0)
      return made;
   if (create(&made, GENERIC_READ | SYNCHRONIZE | FILE_READ_ATTRIBUTES,
            &attr, &iosb, NULL, 0,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            1, options, NULL, 0) >= 0)
      return made;
   return INVALID_HANDLE_VALUE;
}
#endif

/* The file @base is open on, opened again by @path: refused unless the
 * volume and file index say it is the same file, so a rename or a
 * replacement since the stream opened is never read instead. */
static HANDLE vfs_positional_reopen_path(HANDLE base, const char *path,
      bool overlapped)
{
   DWORD    flags = FILE_ATTRIBUTE_NORMAL
      | (overlapped ? FILE_FLAG_OVERLAPPED : 0);
   HANDLE   made;
   wchar_t  wide_buf[VFS_WIDE_STACK];
   wchar_t *wide;
   if (!(wide = utf8_to_utf16_string_buf_or_alloc(path, wide_buf, VFS_WIDE_STACK)))
      return INVALID_HANDLE_VALUE;
   made = CreateFileW(wide, GENERIC_READ | GENERIC_WRITE,
         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
         flags, NULL);
   if (made == INVALID_HANDLE_VALUE)
      made = CreateFileW(wide, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
            flags, NULL);
   vfs_wide_free(wide, wide_buf);
   if (made != INVALID_HANDLE_VALUE && !vfs_positional_same_file(base, made))
   {
      CloseHandle(made);
      return INVALID_HANDLE_VALUE;
   }
   return made;
}

/* The stream's second handle, made by whichever thread gets there
 * first: opened relative to the stream's own handle on every NT, which
 * from Vista on is what ReOpenFile does, and before it is kept only
 * when it is the same file; else the stream's path, checked the same
 * way. None on 9x/ME, whose ReadFile takes no offset on a file. */
static HANDLE vfs_positional_handle(libretro_vfs_implementation_file *stream,
      bool overlapped)
{
   retro_atomic_ptr_t *slot = overlapped ? &stream->at_ovl
                                         : &stream->at_handle;
   HANDLE base, made = INVALID_HANDLE_VALUE;
   HANDLE at = (HANDLE)retro_atomic_load_acquire_ptr(slot);
   DWORD  version;
   int    fd;
   if (at)
      return at;
#ifdef VFS_NATIVE
   /* Opening a native stream already established NT support for
    * synchronous I/O at an offset on its own handle. */
   if (!overlapped && (stream->hints & RFILE_HINT_WIN32_NATIVE))
      return stream->fh;
#endif
   version = GetVersion();
   if (version & 0x80000000u)
      return NULL;
#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
      base = stream->fh;
   else
#endif
   {
      fd = (stream->hints & RFILE_HINT_UNBUFFERED) ? stream->fd
         : (stream->fp ? _fileno(stream->fp) : -1);
      if (fd < 0)
         return NULL;
      base = (HANDLE)_get_osfhandle(fd);
   }
   if (!base || base == INVALID_HANDLE_VALUE)
      return NULL;
#ifndef VFS_WIN32_FORCE_PATH_REOPEN
   made = vfs_positional_reopen_handle(base, overlapped);
   /* Vista's I/O manager is the one ReOpenFile was made for; an older
    * one's answer is taken only for the same file */
#ifndef VFS_WIN32_ALWAYS_VERIFY
   if ((LOBYTE(LOWORD(version)) < 6)
#else
   if (1
#endif
         && made != INVALID_HANDLE_VALUE
         && !vfs_positional_same_file(base, made))
   {
      CloseHandle(made);
      made = INVALID_HANDLE_VALUE;
   }
#endif
   if (made == INVALID_HANDLE_VALUE)
      made = vfs_positional_reopen_path(base, stream->orig_path,
            overlapped);
   if (made == INVALID_HANDLE_VALUE)
      return NULL;
   if (retro_atomic_cas_ptr(slot, NULL, made))
      return made;
   /* Another thread's is in: this one is not needed */
   CloseHandle(made);
   return (HANDLE)retro_atomic_load_acquire_ptr(slot);
}


/* An event for one call on @stream's at_handle: a slot's, claimed by
 * its bit, or a passing one when all eight are in use (*slot -1) */
static HANDLE vfs_at_event_take(libretro_vfs_implementation_file *stream,
      int *slot)
{
   int busy = retro_atomic_load_acquire_int(&stream->at_ev_busy);
   for (;;)
   {
      int i;
      for (i = 0; i < 8 && (busy & (1 << i)); i++) { }
      if (i == 8)
         break;
      if (retro_atomic_cas_int(&stream->at_ev_busy, busy, busy | (1 << i)))
      {
         if (!stream->at_ev[i])
            stream->at_ev[i] = CreateEventA(NULL, TRUE, FALSE, NULL);
         if (stream->at_ev[i])
         {
            *slot = i;
            return stream->at_ev[i];
         }
         retro_atomic_fetch_and_int(&stream->at_ev_busy, ~(1 << i));
         break;
      }
      busy = retro_atomic_load_acquire_int(&stream->at_ev_busy);
   }
   *slot = -1;
   return CreateEventA(NULL, TRUE, FALSE, NULL);
}

static void vfs_at_event_give(libretro_vfs_implementation_file *stream,
      HANDLE ev, int slot)
{
   if (slot >= 0)
      retro_atomic_fetch_and_int(&stream->at_ev_busy, ~(1 << slot));
   else if (ev)
      CloseHandle(ev);
}

/* @len bytes moved at @offset through the second handle: the
 * synchronous one where no other call holds it, else the overlapped
 * one, on an event of the call's own */
static int64_t vfs_positional_io(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len, uint64_t offset, bool write)
{
   HANDLE  h, ev;
   int     slot;
   int64_t did;
   if (retro_atomic_cas_int(&stream->at_sync_busy, 0, 1))
   {
      h = vfs_positional_handle(stream, false);
      if (h)
         did = vfs_win32_io(h, NULL, s, len, offset, write);
      retro_atomic_store_release_int(&stream->at_sync_busy, 0);
      if (h)
         return did;
   }
   if (     !(h  = vfs_positional_handle(stream, true))
         || !(ev = vfs_at_event_take(stream, &slot)))
      return -1;
   did = vfs_win32_io(h, ev, s, len, offset, write);
   vfs_at_event_give(stream, ev, slot);
   return did;
}
#endif

int64_t retro_vfs_file_read_at_impl(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len, int64_t offset)
{
   if (!stream || !s || offset < 0 || len > (uint64_t)INT64_MAX)
      return -1;
   if (stream->scheme != VFS_SCHEME_NONE)
      return -1;

#ifdef VFS_HAVE_FILE_MAPPING
   if (     (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)
         && stream->mapped)
   {
      if ((uint64_t)offset >= stream->mapsize)
         return 0;
      if (len > stream->mapsize - (uint64_t)offset)
         len = stream->mapsize - (uint64_t)offset;
      memcpy(s, &stream->mapped[offset], (size_t)len);
      if (vfs_map_lost(stream))
      {
         if (!vfs_mend(stream, EIO))
            return -1;
         memcpy(s, &stream->mapped[offset], (size_t)len);
         if (vfs_map_lost(stream))
            return -1;
      }
      return (int64_t)len;
   }
#endif

#if defined(VFS_POSITIONAL_POSIX)
   {
      uint8_t *p     = (uint8_t*)s;
      uint64_t total = 0;
#ifdef VFS_MEND_POSIX
      bool mended    = false;
#endif
      int fd         = (stream->hints & RFILE_HINT_UNBUFFERED) ? stream->fd
         : (stream->fp ? fileno(stream->fp) : -1);
      if (fd < 0 || !VFS_POSITIONAL_FITS(offset, len))
         return -1;
      while (len != 0)
      {
         size_t  _chunk = (len > VFS_STDIO_IO_CHUNK_MAX)
               ? (size_t)VFS_STDIO_IO_CHUNK_MAX : (size_t)len;
         ssize_t _got   = VFS_PREAD(fd, p, _chunk, offset + (int64_t)total);
         if (_got < 0)
         {
            if (errno == EINTR)
               continue;
#ifdef VFS_MEND_POSIX
            if (!mended && vfs_mend(stream, errno))
            {
               mended = true;
               continue;
            }
#endif
            return (total != 0) ? (int64_t)total : -1;
         }
         if (_got == 0)
            break;
         total += (uint64_t)_got;
         p     += _got;
         len   -= (uint64_t)_got;
      }
      return (int64_t)total;
   }
#elif defined(VFS_POSITIONAL_WIN32)
   return vfs_positional_io(stream, s, len, (uint64_t)offset, false);
#else
   return -1;
#endif
}

#if defined(VFS_POSITIONAL_POSIX) || defined(VFS_POSITIONAL_WIN32)
/* A positional write wrote: the size is asked of the file next time.
 * Looked at first, so writers on many threads don't all store to it. */
static void vfs_size_grown(libretro_vfs_implementation_file *stream)
{
#ifdef VFS_SIZE_LAZY
   if (!retro_atomic_load_relaxed_int(&stream->size_grown))
      retro_atomic_fetch_or_int(&stream->size_grown, 1);
#else
   (void)stream;
#endif
}
#endif

int64_t retro_vfs_file_write_at_impl(libretro_vfs_implementation_file *stream,
      const void *s, uint64_t len, int64_t offset)
{
   if (!stream || !s || len > (uint64_t)INT64_MAX)
      return -1;
   if (stream->scheme != VFS_SCHEME_NONE)
      return -1;
#ifdef VFS_HAVE_FILE_MAPPING
   /* A mapped stream is read-only */
   if (     (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)
         && stream->mapped)
      return -1;
#endif

#if defined(VFS_POSITIONAL_POSIX) || defined(VFS_POSITIONAL_WIN32)
   if (offset < 0)
   {
      /* An append: its place taken with one atomic add, so appends from
       * several threads land one after another, whole, in some order */
      if (len > (uint64_t)((size_t)-1))
         return -1;
      offset = (int64_t)retro_atomic_fetch_add_size(&stream->append_end,
            (size_t)len);
   }
#endif

#if defined(VFS_POSITIONAL_POSIX)
   {
      const uint8_t *p = (const uint8_t*)s;
      uint64_t total   = 0;
      int fd           = (stream->hints & RFILE_HINT_UNBUFFERED) ? stream->fd
         : (stream->fp ? fileno(stream->fp) : -1);
      if (fd < 0 || !VFS_POSITIONAL_FITS(offset, len))
         return -1;
      while (len != 0)
      {
         size_t  _chunk = (len > VFS_STDIO_IO_CHUNK_MAX)
               ? (size_t)VFS_STDIO_IO_CHUNK_MAX : (size_t)len;
         ssize_t _put   = VFS_PWRITE(fd, p, _chunk, offset + (int64_t)total);
         if (_put <= 0)
         {
            if (_put < 0 && errno == EINTR)
               continue;
            break;
         }
         total += (uint64_t)_put;
         p     += _put;
         len   -= (uint64_t)_put;
      }
      if (total == 0)
         return -1;
      vfs_size_grown(stream);
      return (int64_t)total;
   }
#elif defined(VFS_POSITIONAL_WIN32)
   {
      int64_t put = vfs_positional_io(stream, (void*)s, len,
            (uint64_t)offset, true);
      if (put > 0)
      {
#ifdef VFS_NATIVE
         if (stream->hints & RFILE_HINT_WIN32_NATIVE)
            retro_atomic_store_release_int(&stream->at_read_cache_stale, 1);
#endif
         vfs_size_grown(stream);
      }
      return put;
   }
#else
   (void)offset;
   return -1;
#endif
}

int retro_vfs_file_flush_impl(libretro_vfs_implementation_file *stream)
{
   if (!stream)
      return -1;
#ifdef HAVE_CDROM
   if (stream->scheme == VFS_SCHEME_CDROM)
      return 0;
#endif
#ifdef VFS_HAVE_MTP
   if (stream->scheme == VFS_SCHEME_MTP)
      return 0;
#endif
#ifdef HAVE_SMBCLIENT
   if (stream->scheme == VFS_SCHEME_SMB)
      return 0;
#endif
#ifdef HAVE_NFSCLIENT
   if (stream->scheme == VFS_SCHEME_NFS)
      return 0;
#endif
   /* A descriptor holds no bytes of its own to flush: what was
    * written is in the file already */
#ifdef VFS_NATIVE
   if (stream->hints & RFILE_HINT_WIN32_NATIVE)
      return vfs_native_flush(stream);
#endif
   if (stream->hints & RFILE_HINT_UNBUFFERED)
      return stream->fd >= 0 ? 0 : -1;
   if (!stream->fp)
      return -1;
   /* A stream that reads too keeps its position: msvcrt's fflush drops
    * what was read ahead without seeking back */
   if (stream->hints & RFILE_HINT_UPDATE)
   {
      int64_t pos = retro_vfs_fp_settle(stream->fp);
      if (pos < 0 || retro_vfs_fp_seek64(stream->fp, pos, SEEK_SET) != 0)
         return -1;
      return 0;
   }
   if (fflush(stream->fp) == 0)
      return 0;
   return -1;
}

int retro_vfs_file_remove_impl(const char *path)
{
#ifdef HAVE_SMBCLIENT
   if (path_is_smb(path))
      return retro_vfs_file_remove_smb(path);
#endif
#ifdef HAVE_NFSCLIENT
   if (path_is_nfs(path))
      return retro_vfs_file_remove_nfs(path);
#endif
   if (path && *path)
   {
      int ret          = -1;

#if defined(ANDROID) && defined(HAVE_SAF)
      if (path_is_saf(path))
      {
         struct retro_vfs_saf_path_buffer saf_buf;
         if (!retro_vfs_path_buffer_saf(&saf_buf, path))
            return -1;
         ret = retro_vfs_file_remove_saf(saf_buf.view.tree, saf_buf.view.path);
         retro_vfs_path_buffer_free_saf(&saf_buf);
         return ret;
      }
#endif

#if defined(_WIN32) && !defined(_XBOX)
      /* Win32 (no Xbox) */
#if defined(LEGACY_WIN32_RUNTIME)
      if (win32_needs_local_encoding())
      {
         char local_buf[MAX_PATH];
         char *path_local = NULL;
         if ((path_local = utf8_to_local_string_buf_or_alloc(path,
               local_buf, sizeof(local_buf))))
         {
            /* We need to check if path is a directory */
            if ((retro_vfs_stat_impl(path, NULL) & RETRO_VFS_STAT_IS_DIRECTORY) != 0)
               ret = _rmdir(path_local);
            else
               ret = remove(path_local);
            if (path_local != local_buf)
               free(path_local);
         }
      }
      else
      {
         wchar_t  path_buf[VFS_WIDE_STACK];
         wchar_t *path_wide = NULL;
         if ((path_wide = utf8_to_utf16_string_buf_or_alloc(path, path_buf, VFS_WIDE_STACK)))
         {
            /* We need to check if path is a directory */
            if ((retro_vfs_stat_impl(path, NULL) & RETRO_VFS_STAT_IS_DIRECTORY) != 0)
               ret = _wrmdir(path_wide);
            else
               ret = _wremove(path_wide);
            vfs_wide_free(path_wide, path_buf);
         }
      }
#elif defined(LEGACY_WIN32)
      char local_buf[MAX_PATH];
      char *path_local = NULL;
      if ((path_local = utf8_to_local_string_buf_or_alloc(path,
            local_buf, sizeof(local_buf))))
      {
         /* We need to check if path is a directory */
         if ((retro_vfs_stat_impl(path, NULL) & RETRO_VFS_STAT_IS_DIRECTORY) != 0)
            ret = _rmdir(path_local);
         else
            ret = remove(path_local);
         if (path_local != local_buf)
            free(path_local);
      }
#else
      wchar_t  path_buf[VFS_WIDE_STACK];
      wchar_t *path_wide = NULL;
      if ((path_wide = utf8_to_utf16_string_buf_or_alloc(path, path_buf, VFS_WIDE_STACK)))
      {
         /* We need to check if path is a directory */
         if ((retro_vfs_stat_impl(path, NULL) & RETRO_VFS_STAT_IS_DIRECTORY) != 0)
            ret = _wrmdir(path_wide);
         else
            ret = _wremove(path_wide);
         vfs_wide_free(path_wide, path_buf);
      }
#endif
#else
      ret = remove(path);
#endif
      if (ret == 0)
         return 0;
   }
   return -1;
}

bool retro_vfs_file_remove_if_exists_impl(const char *path)
{
   if (!path || !*path)
      return false;

#if defined(ANDROID) && defined(HAVE_SAF)
   /* SAF does not distinguish a missing document from a refused lookup. */
   if (path_is_saf(path))
   {
      int flags;
      bool ok;
      struct retro_vfs_saf_path_buffer saf_buf;
      if (!retro_vfs_path_buffer_saf(&saf_buf, path))
         return false;
      flags = retro_vfs_stat_saf(saf_buf.view.tree, saf_buf.view.path, NULL, NULL);
      ok = (flags & (RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY))
               == RETRO_VFS_STAT_IS_VALID
         && retro_vfs_file_remove_saf(saf_buf.view.tree, saf_buf.view.path) == 0;
      retro_vfs_path_buffer_free_saf(&saf_buf);
      return ok;
   }
#endif
#ifdef HAVE_SMBCLIENT
   if (path_is_smb(path))
      return false;
#endif
#ifdef HAVE_NFSCLIENT
   if (path_is_nfs(path))
      return false;
#endif
#ifdef VFS_HAVE_MTP
   if (path_is_mtp(path))
      return false;
#endif

#if defined(_WIN32) && !defined(_XBOX)
   {
      DWORD err;
#if defined(LEGACY_WIN32_RUNTIME)
      if (win32_needs_local_encoding())
#endif
#if defined(LEGACY_WIN32_RUNTIME) || defined(LEGACY_WIN32)
      {
         char buf[MAX_PATH];
         char *local = utf8_to_local_string_buf_or_alloc(path, buf, sizeof(buf));
         if (!local)
            return false;
         err = DeleteFileA(local) ? ERROR_SUCCESS : GetLastError();
         if (local != buf)
            free(local);
      }
#endif
#if defined(LEGACY_WIN32_RUNTIME)
      else
#endif
#if defined(LEGACY_WIN32_RUNTIME) || !defined(LEGACY_WIN32)
      {
         wchar_t buf[VFS_WIDE_STACK];
         wchar_t *wide = utf8_to_utf16_string_buf_or_alloc(path, buf, VFS_WIDE_STACK);
         if (!wide)
            return false;
         err = DeleteFileW(wide) ? ERROR_SUCCESS : GetLastError();
         vfs_wide_free(wide, buf);
      }
#endif
      return err == ERROR_SUCCESS || err == ERROR_FILE_NOT_FOUND
                                  || err == ERROR_PATH_NOT_FOUND;
   }
#elif defined(_XBOX)
   errno = 0;
   return _unlink(path) == 0 || errno == ENOENT;
#else
   errno = 0;
   return unlink(path) == 0 || errno == ENOENT;
#endif
}

/* The branches of retro_vfs_file_rename_impl that move the
 * destination aside; a desktop Windows build takes the Windows branch
 * whatever else is defined (a console define in a test build). */
#if defined(_WIN32) && !defined(_XBOX)
#if defined(LEGACY_WIN32_RUNTIME) || defined(LEGACY_WIN32)
#define VFS_RENAME_ASIDE
#endif
#elif defined(_XBOX) || defined(VITA) || defined(PSP) || defined(_3DS) || defined(PS2) \
 || defined(WIIU) || defined(GEKKO) || defined(__PSL1GHT__) || defined(__PS3__) || defined(SWITCH)
#define VFS_RENAME_ASIDE
#endif

bool retro_vfs_rename_leaves_aside_impl(void)
{
#if defined(LEGACY_WIN32_RUNTIME)
   return win32_needs_local_encoding() != 0;
#elif defined(VFS_RENAME_ASIDE) || (defined(ANDROID) && defined(HAVE_SAF))
   /* SAF does for a name with no room for ".prev" */
   return true;
#else
   return false;
#endif
}

#ifdef VFS_RENAME_ASIDE
/* Where to move @new_path while another file takes its place:
 * "<new>.old".  A file already there may be the only copy left by an
 * interrupted replace, or the user's own, so it is never deleted:
 * rename_aside_free() finds the next free name instead.  @len is set
 * to the length of @new_path. */
static char *rename_aside_path(const char *new_path, size_t *len)
{
   size_t _len = strlen(new_path);
   char *aside = (char*)malloc(_len + sizeof(".old99"));

   if (!aside)
      return NULL;
   memcpy(aside, new_path, _len);
   memcpy(aside + _len, ".old", sizeof(".old"));
   *len = _len;
   return aside;
}

static bool rename_aside_exists(const char *path)
{
#if defined(_XBOX)
   return GetFileAttributes(path) != INVALID_FILE_ATTRIBUTES;
#elif defined(_WIN32)
   return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#elif defined(VITA) || defined(PSP)
   SceIoStat st;
   return sceIoGetstat(path, &st) >= 0;
#else
   struct stat st;
   return stat(path, &st) == 0;
#endif
}

/* Writes the first free one of "<new>.old", "<new>.old2" ...
 * "<new>.old99" after the @len characters of @aside, and returns
 * which (1 to 99), or 0 when all are taken. */
static unsigned rename_aside_free(char *aside, size_t len)
{
   unsigned n;

   for (n = 1; n <= 99; n++)
   {
      char *s = aside + len + STRLEN_CONST(".old");
      if (n > 9)
         *s++ = (char)('0' + n / 10);
      if (n > 1)
         *s++ = (char)('0' + n % 10);
      *s = '\0';
      if (!rename_aside_exists(aside))
         return n;
   }
   return 0;
}
#endif

#if defined(_WIN32) && !defined(_XBOX) && (defined(LEGACY_WIN32_RUNTIME) || defined(LEGACY_WIN32))
/* Replace @new_local with @old_local where MoveFileEx() is not
 * available (Windows 9x): a destination in the way is moved aside,
 * the source renamed into place, and the moved-aside copy removed
 * only then - or put back if the second rename fails.  Both paths
 * are in the local code page. */
static int win32_rename_replace_local(const char *old_local,
      const char *new_local)
{
   size_t _len;
   char *aside;
   int ret;

   if (rename(old_local, new_local) == 0)
      return 0;

   if (!(aside = rename_aside_path(new_local, &_len)))
      return -1;

   ret = -1;
   if (     rename(new_local, aside) == 0
         || (     rename_aside_free(aside, _len) > 1
               && rename(new_local, aside) == 0))
   {
      if (rename(old_local, new_local) == 0)
      {
         remove(aside);
         ret = 0;
      }
      else
         rename(aside, new_local);
   }

   free(aside);
   return ret;
}
#endif

static int vfs_rename_local(const char *old_path, const char *new_path)
{
#if defined(ANDROID) && defined(HAVE_SAF)
      if (path_is_saf(old_path) && path_is_saf(new_path))
      {
         int ret = -1;
         const char *suffix;
         struct retro_vfs_saf_path_buffer old_saf, new_saf;
         if (!retro_vfs_path_buffer_saf(&old_saf, old_path))
            return -1;

         /* Different escapes can still denote the same decoded tree. */
         suffix = vfs_saf_shared_suffix(old_path, old_saf.view.path, new_path);
         if (suffix)
            ret = retro_vfs_file_rename_saf(old_saf.view.tree, old_saf.view.path,
                  old_saf.view.tree, suffix);
         else if (retro_vfs_path_buffer_saf(&new_saf, new_path))
         {
            ret = retro_vfs_file_rename_saf(old_saf.view.tree, old_saf.view.path,
                  new_saf.view.tree, new_saf.view.path);
            retro_vfs_path_buffer_free_saf(&new_saf);
         }
         retro_vfs_path_buffer_free_saf(&old_saf);
         return ret;
      }
#endif

#if defined(_WIN32) && !defined(_XBOX)
   /* Win32 (no Xbox) */
   int ret                 = -1;

   if (!old_path || !*old_path || !new_path || !*new_path)
      return -1;

   /* Neither rename() nor _wrename() can replace an existing
    * destination on Windows, which breaks writing to a temporary and
    * renaming it over the original.  MoveFileExW with
    * MOVEFILE_REPLACE_EXISTING gives the POSIX overwrite behaviour.
    * It is unsupported on 9x, so the local-encoding path moves the
    * destination aside and renames into its place. */
#if defined(LEGACY_WIN32_RUNTIME)
   if (win32_needs_local_encoding())
   {
      char old_buf[MAX_PATH];
      char *old_path_local = utf8_to_local_string_buf_or_alloc(old_path,
            old_buf, sizeof(old_buf));

      if (old_path_local)
      {
         char new_buf[MAX_PATH];
         char *new_path_local = utf8_to_local_string_buf_or_alloc(new_path,
               new_buf, sizeof(new_buf));

         if (new_path_local)
         {
            ret = win32_rename_replace_local(old_path_local, new_path_local);
            if (new_path_local != new_buf)
               free(new_path_local);
         }

         if (old_path_local != old_buf)
            free(old_path_local);
      }
   }
   else
   {
      wchar_t  old_buf[VFS_WIDE_STACK];
      wchar_t  new_buf[VFS_WIDE_STACK];
      wchar_t *old_path_wide = utf8_to_utf16_string_buf_or_alloc(old_path, old_buf, VFS_WIDE_STACK);

      if (old_path_wide)
      {
         wchar_t *new_path_wide = utf8_to_utf16_string_buf_or_alloc(new_path, new_buf,
               VFS_WIDE_STACK);

         if (new_path_wide)
         {
            if (MoveFileExW(old_path_wide, new_path_wide,
                  MOVEFILE_REPLACE_EXISTING))
               ret = 0;
            vfs_wide_free(new_path_wide, new_buf);
         }

         vfs_wide_free(old_path_wide, old_buf);
      }
   }
#elif defined(LEGACY_WIN32)
   {
      char old_buf[MAX_PATH];
      char *old_path_local = utf8_to_local_string_buf_or_alloc(old_path,
            old_buf, sizeof(old_buf));

      if (old_path_local)
      {
         char new_buf[MAX_PATH];
         char *new_path_local = utf8_to_local_string_buf_or_alloc(new_path,
               new_buf, sizeof(new_buf));

         if (new_path_local)
         {
            ret = win32_rename_replace_local(old_path_local, new_path_local);
            if (new_path_local != new_buf)
               free(new_path_local);
         }

         if (old_path_local != old_buf)
            free(old_path_local);
      }
   }
#else
   {
      wchar_t  old_buf[VFS_WIDE_STACK];
      wchar_t  new_buf[VFS_WIDE_STACK];
      wchar_t *old_path_wide = utf8_to_utf16_string_buf_or_alloc(old_path, old_buf, VFS_WIDE_STACK);

      if (old_path_wide)
      {
         wchar_t *new_path_wide = utf8_to_utf16_string_buf_or_alloc(new_path, new_buf,
               VFS_WIDE_STACK);

         if (new_path_wide)
         {
            if (MoveFileExW(old_path_wide, new_path_wide,
                  MOVEFILE_REPLACE_EXISTING))
               ret = 0;
            vfs_wide_free(new_path_wide, new_buf);
         }

         vfs_wide_free(old_path_wide, old_buf);
      }
   }
#endif
   return ret;

#elif defined(_XBOX)
   /* MoveFileEx() is not in the XDK and the CRT rename() refuses an
    * existing destination, so a destination in the way is moved
    * aside with MoveFile(), the source moved into place, and the
    * moved-aside copy deleted only then - or put back if the second
    * move fails. */
   {
      size_t _len;
      char *aside;
      int ret;

      if (!old_path || !*old_path || !new_path || !*new_path)
         return -1;

      if (GetFileAttributes(new_path) == INVALID_FILE_ATTRIBUTES)
         return MoveFile(old_path, new_path) ? 0 : -1;

      if (!(aside = rename_aside_path(new_path, &_len)))
         return -1;

      ret = -1;
      if (     MoveFile(new_path, aside)
            || (     rename_aside_free(aside, _len) > 1
                  && MoveFile(new_path, aside)))
      {
         if (MoveFile(old_path, new_path))
         {
            DeleteFile(aside);
            ret = 0;
         }
         else
            MoveFile(aside, new_path);
      }

      free(aside);
      return ret;
   }
#elif defined(VITA) || defined(PSP)
   /* rename() here means "replace": the Win32 branch above says so
    * with MOVEFILE_REPLACE_EXISTING and POSIX says so by definition,
    * and the write-to-temporary-then-rename pattern - playlists, the
    * config file, core info - is built on it.  The kernel's own
    * sceIoRename() refuses an existing destination on both PSP and
    * Vita.  pspsdk's rename() passes that refusal through; Vita's
    * newlib bridges the gap by sceIoRemove()ing the destination
    * first and renaming after.  Between those two calls nothing is
    * on disk, and if the rename then fails the caller's temporary
    * is discarded on top: the file that was being replaced is
    * simply gone.
    *
    * So call the kernel directly and, when the destination is in the
    * way, move it aside rather than delete it.  The old file is only
    * removed once its replacement is in place, and is put back if
    * the replacement cannot be. */
   {
      SceIoStat st;
      size_t _len;
      char *aside;
      int ret;

      if (!old_path || !*old_path || !new_path || !*new_path)
         return -1;

      if (sceIoRename(old_path, new_path) >= 0)
         return 0;

      /* Only worth trying when there is a destination to move aside. */
      if (sceIoGetstat(new_path, &st) < 0)
         return -1;

      if (!(aside = rename_aside_path(new_path, &_len)))
         return -1;

      ret = -1;
      /* A free name is looked for only when "<new>.old" is taken: a
       * lookup of a missing name scans the directory. */
      if (     sceIoRename(new_path, aside) >= 0
            || (     rename_aside_free(aside, _len) > 1
                  && sceIoRename(new_path, aside) >= 0))
      {
         if (sceIoRename(old_path, new_path) >= 0)
         {
            sceIoRemove(aside);
            ret = 0;
         }
         else
            sceIoRename(aside, new_path);
      }

      free(aside);
      return ret;
   }
#elif defined(_3DS) || defined(PS2) || defined(WIIU) || defined(GEKKO) || defined(__PSL1GHT__) || defined(__PS3__) || defined(SWITCH)
   /* The filesystems here refuse to rename onto an existing entry -
    * FS on 3DS and Switch, FatFs behind bdmfs_fatfs on PS2's USB
    * drives, libfat
    * on Wii and GameCube, LV2's sys_fs_rename on PS3 - and libnx,
    * ps2sdk, libfat and PSL1GHT pass that refusal through, while libctru
    * clears the way by deleting the destination first, leaving
    * nothing on disk until the rename lands.  Wii U's FSRename()
    * is taken to behave the same way, and PFS on a PS2 hard disk
    * replaces the destination too.  So when a destination is in
    * the way, move it aside before calling rename() at all: it is
    * removed only once its replacement is in place, and put back
    * if the replacement cannot be. */
   {
      struct stat st;
      size_t _len;
      char *aside;
      int ret;

      if (!old_path || !*old_path || !new_path || !*new_path)
         return -1;

      if (stat(new_path, &st) != 0)
         return rename(old_path, new_path) == 0 ? 0 : -1;

      if (!(aside = rename_aside_path(new_path, &_len)))
         return -1;

      ret = -1;
#if defined(_3DS) || defined(WIIU) || defined(PS2)
      /* libctru's rename() and PFS would delete a file at the aside
       * name, and Wii U's FSRename() is not known to refuse one */
      if (     rename_aside_free(aside, _len)
            && rename(new_path, aside) == 0)
#else
      /* A free name is looked for only when "<new>.old" is taken: a
       * lookup of a missing name scans the directory. */
      if (     rename(new_path, aside) == 0
            || (     rename_aside_free(aside, _len) > 1
                  && rename(new_path, aside) == 0))
#endif
      {
         if (rename(old_path, new_path) == 0)
         {
            remove(aside);
            ret = 0;
         }
         else
            rename(aside, new_path);
      }

      free(aside);
      return ret;
   }
#else
   /* Every other platform */
   if (!old_path || !*old_path || !new_path || !*new_path)
      return -1;
   return rename(old_path, new_path) == 0 ? 0 : -1;
#endif
}

int retro_vfs_file_rename_impl(const char *old_path, const char *new_path)
{
#ifdef HAVE_SMBCLIENT
   if (path_is_smb(old_path) || path_is_smb(new_path))
      return retro_vfs_file_rename_smb(old_path, new_path);
#endif
#ifdef HAVE_NFSCLIENT
   if (path_is_nfs(old_path) || path_is_nfs(new_path))
      return retro_vfs_file_rename_nfs(old_path, new_path);
#endif
   return vfs_rename_local(old_path, new_path);
}

const char *retro_vfs_file_get_path_impl(
      libretro_vfs_implementation_file *stream)
{
   if (!stream)
      return NULL;
   return stream->orig_path;
}

#if defined(_WIN32) && !defined(_XBOX) && !defined(HAVE_MMAP)
/* PrefetchVirtualMemory is Windows 8 and later; resolved by name so the
 * binary still loads where it is absent. */
typedef struct
{
   PVOID  VirtualAddress;
   SIZE_T NumberOfBytes;
} vfs_win32_memory_range_t;
typedef BOOL (WINAPI *vfs_prefetch_t)(HANDLE, ULONG_PTR,
      vfs_win32_memory_range_t*, ULONG);

#ifdef VFS_WIN32_PREFETCH_HOOK
/* A test build points the call at its own stand-in (see
 * samples/file/vfs/vfs_prefetch_offthread_test.c); nothing else
 * defines this. */
static BOOL WINAPI vfs_win32_prefetch_hooked(HANDLE process,
      ULONG_PTR count, vfs_win32_memory_range_t *ranges, ULONG flags)
{
   (void)process;
   (void)count;
   (void)flags;
   return VFS_WIN32_PREFETCH_HOOK(ranges->VirtualAddress,
         (size_t)ranges->NumberOfBytes);
}
#endif

static vfs_prefetch_t vfs_win32_p_prefetch;
/* 0 unresolved, 1 PrefetchVirtualMemory, 2 page toucher, 3 nothing.
 * Either of the first two runs on the stream's read-ahead thread, never
 * on the caller: PrefetchVirtualMemory is not documented to return
 * before its reads complete, and the caller is usually a frame. */
static int            vfs_win32_prefetch_mode;

/* RETRO_VFS_PREFETCH=touch|none overrides the choice, for tests */
static int vfs_win32_prefetch_resolve(void)
{
   if (!vfs_win32_prefetch_mode)
   {
      const char *force = getenv("RETRO_VFS_PREFETCH");
      int         mode  = 2;

      if (force && !*force)
         force = NULL;
      if (!force)
      {
#ifdef VFS_WIN32_PREFETCH_HOOK
         vfs_win32_p_prefetch = vfs_win32_prefetch_hooked;
#else
         HMODULE k32 = GetModuleHandleA("kernel32.dll");
         if (k32)
            vfs_win32_p_prefetch = (vfs_prefetch_t)GetProcAddress(k32,
                  "PrefetchVirtualMemory");
#endif
      }
      if (vfs_win32_p_prefetch)
         mode = 1;
      if (force && !strcmp(force, "none"))
         mode = 3;
#ifndef HAVE_THREADS
      /* no thread to run either on */
      mode = 3;
#endif
      vfs_win32_prefetch_mode = mode;
   }
   return vfs_win32_prefetch_mode;
}

/* Distance read ahead of a sequential reader, how far past the last
 * read's end the next read may start and still count as sequential,
 * and the unit ranges are published and touched in. */
#define VFS_RA_AHEAD (4u * 1024u * 1024u)
#define VFS_RA_GAP   (256u * 1024u)
#define VFS_WARM_UNIT (64u * 1024u)

#ifdef HAVE_THREADS
/* The stream's read-ahead thread. The caller publishes a range as unit
 * indices and a generation and returns; the thread brings in what of it
 * is not already done, with PrefetchVirtualMemory or, before Windows 8,
 * by touching a byte per page so the fault brings each page into the
 * process as a mapped read would. A torn pair only warms a stale range
 * once, and is clamped. */
typedef struct vfs_win32_warm
{
   uint64_t                size;
   const volatile uint8_t *base;
   sthread_t              *thread;
   size_t                  page;
   retro_eventcount_t      ec;
   retro_atomic_int_t      lo;
   retro_atomic_int_t      hi;
   retro_atomic_int_t      gen;
   retro_atomic_int_t      stop;
   int                     mode;     /* 1 or 2, as resolved */
   int                     req_lo;   /* reader side only */
   int                     req_hi;
} vfs_win32_warm_t;

static void vfs_win32_warm_thread(void *data)
{
   vfs_win32_warm_t *w    = (vfs_win32_warm_t*)data;
   int               seen = 0;
   int               cur  = 0;
   int               hi   = 0;
   unsigned          sink = 0;

   for (;;)
   {
      int g;

      if (retro_atomic_load_acquire_int(&w->stop))
         break;
      g = retro_atomic_load_acquire_int(&w->gen);
      if (g != seen)
      {
         int lo = retro_atomic_load_acquire_int(&w->lo);
         seen   = g;
         hi     = retro_atomic_load_acquire_int(&w->hi);
         /* a range that goes on from the last continues where that one
          * got to, so no byte is asked for twice */
         if (cur < lo || cur >= hi)
            cur = lo;
      }
      if (cur < hi)
      {
         uint64_t o   = (uint64_t)cur * VFS_WARM_UNIT;
         uint64_t end = (uint64_t)hi * VFS_WARM_UNIT;
         if (end > w->size)
            end = w->size;
         if (o >= end)
         {
            cur = hi;
            continue;
         }
         if (w->mode == 1)
         {
            vfs_win32_memory_range_t range;
            range.VirtualAddress = (PVOID)(w->base + o);
            range.NumberOfBytes  = (SIZE_T)(end - o);
            vfs_win32_p_prefetch(GetCurrentProcess(), 1, &range, 0);
            cur = hi;
         }
         else
         {
            /* a unit at a time, so a new range is seen between units */
            if (end > o + VFS_WARM_UNIT)
               end = o + VFS_WARM_UNIT;
            for (; o < end; o += w->page)
               sink += w->base[o];
            cur++;
         }
         continue;
      }
      {
         int key = retro_eventcount_prepare_wait(&w->ec);
         if (     retro_atomic_load_acquire_int(&w->stop)
               || retro_atomic_load_acquire_int(&w->gen) != seen)
            retro_eventcount_cancel_wait(&w->ec);
         else
            retro_eventcount_commit_wait(&w->ec, key);
      }
   }
   (void)sink;
}

static void vfs_win32_warm_free(void *data)
{
   vfs_win32_warm_t *w = (vfs_win32_warm_t*)data;
   if (w->thread)
   {
      retro_atomic_store_release_int(&w->stop, 1);
      retro_eventcount_notify(&w->ec);
      sthread_join(w->thread);
      retro_eventcount_free(&w->ec);
   }
   free(w);
}

static void vfs_win32_warm(libretro_vfs_implementation_file *stream,
      size_t lo_byte, size_t hi_byte, size_t page, int mode)
{
   vfs_win32_warm_t *w = (vfs_win32_warm_t*)stream->warm;
   int               lo, hi;

   if (!w)
   {
      if (!(w = (vfs_win32_warm_t*)calloc(1, sizeof(*w))))
         return;
      stream->warm = w;
      w->base      = stream->mapped;
      w->size      = stream->mapsize;
      w->page      = page;
      w->mode      = mode;
      retro_atomic_int_init(&w->lo, 0);
      retro_atomic_int_init(&w->hi, 0);
      retro_atomic_int_init(&w->gen, 0);
      retro_atomic_int_init(&w->stop, 0);
      if (retro_eventcount_init(&w->ec))
      {
         if (!(w->thread = sthread_create(vfs_win32_warm_thread, w)))
            retro_eventcount_free(&w->ec);
      }
   }
   /* a failed start stays failed: the hint is dropped from then on */
   if (!w->thread)
      return;
   lo = (int)(lo_byte / VFS_WARM_UNIT);
   hi = (int)((hi_byte + VFS_WARM_UNIT - 1) / VFS_WARM_UNIT);
   if (lo >= w->req_lo && hi <= w->req_hi)
      return;
   w->req_lo = lo;
   w->req_hi = hi;
   retro_atomic_store_release_int(&w->lo, lo);
   retro_atomic_store_release_int(&w->hi, hi);
   retro_atomic_fetch_add_int(&w->gen, 1);
   retro_eventcount_notify(&w->ec);
}
#endif

/* A mapped read that follows on from the last one hints the
 * VFS_RA_AHEAD bytes past its end each time half of the hinted span is
 * used up. The read's own bytes are not in the hint: the read is about
 * to fault them in itself. The view starts no read-ahead on Windows. */
static void vfs_win32_readahead(libretro_vfs_implementation_file *stream,
      uint64_t pos, uint64_t len)
{
   uint64_t end = pos + len;
   int      seq = pos >= stream->ra_last
         && pos - stream->ra_last <= VFS_RA_GAP;

   stream->ra_last = end;
   /* a jump starts over, so the next read in order hints at once */
   if (!seq)
      stream->ra_next = 0;
   /* nothing left ahead: a read to the end, a whole-file load */
   if (!seq || end <= stream->ra_next || end >= stream->mapsize)
      return;
   stream->ra_next = end + VFS_RA_AHEAD / 2;
   retro_vfs_file_prefetch_impl(stream, end, VFS_RA_AHEAD);
}
#endif

void retro_vfs_file_prefetch_impl(
      libretro_vfs_implementation_file *stream, uint64_t offset,
      uint64_t len)
{
#ifdef HAVE_ASSET_MOUNTS
   if (stream && stream->archive_lease)
      return;
#endif
   if (!stream || !len)
      return;
   if (stream->scheme != VFS_SCHEME_NONE)
      return;

#ifdef VFS_HAVE_FILE_MAPPING
   if (stream->mapped
         && (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS))
   {
      size_t page;
      size_t lo, hi;

      if (offset >= stream->mapsize)
         return;
      if (len > stream->mapsize - offset)
         len = stream->mapsize - offset;
#if defined(HAVE_MMAP)
      {
         long sz = sysconf(_SC_PAGESIZE);
         page    = sz > 0 ? (size_t)sz : 0;
      }
#else
      {
         SYSTEM_INFO si;
         GetSystemInfo(&si);
         page = si.dwPageSize;
      }
#endif
      if (!page)
         return;
      lo = (size_t)offset & ~(page - 1);
      hi = (size_t)(offset + len);
#if defined(HAVE_MMAP)
      /* Older libc feature profiles may expose only the POSIX advice API.
       * Prefetch is advisory: leave it a no-op if neither API is exposed. */
#if defined(MADV_WILLNEED)
      madvise(stream->mapped + lo, hi - lo, MADV_WILLNEED);
#elif defined(POSIX_MADV_WILLNEED)
      posix_madvise(stream->mapped + lo, hi - lo, POSIX_MADV_WILLNEED);
#endif
#else
      {
         const int mode = vfs_win32_prefetch_resolve();
#ifdef HAVE_THREADS
         if (mode == 1 || mode == 2)
            vfs_win32_warm(stream, lo, hi, page, mode);
#else
         (void)mode;
         (void)lo;
         (void)hi;
#endif
      }
#endif
      return;
   }
#endif

#if defined(POSIX_FADV_WILLNEED) && !defined(_WIN32) \
      && !defined(VFS_ANDROID_PRE_LOLLIPOP)
   if (stream->fd >= 0)
      posix_fadvise(stream->fd, (off_t)offset, (off_t)len,
            POSIX_FADV_WILLNEED);
#endif
}

const uint8_t *retro_vfs_file_get_mapped_ptr_impl(
      libretro_vfs_implementation_file *stream, int64_t *len)
{
   if (len)
      *len = 0;
#ifdef VFS_HAVE_FILE_MAPPING
   /* Gate on the hint as well as the pointer, matching the read and
    * seek paths: those consult 'mapped' only under the hint, so the
    * map is authoritative for the file contents only when the hint
    * put it there. */
   if (     stream
         && stream->mapped
         && (stream->hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS))
   {
      if (vfs_map_lost(stream))
         return NULL;
      if (len)
         *len = (int64_t)stream->mapsize;
      return stream->mapped;
   }
#else
   (void)stream;
#endif
   return NULL;
}

bool retro_vfs_file_identity_impl(libretro_vfs_implementation_file *stream,
      struct retro_vfs_file_identity *id)
{
#if defined(_WIN32) && !defined(_XBOX)
   HANDLE h;
#elif defined(VFS_OPEN_FSTAT)
   struct stat st;
#endif
   if (!id)
      return false;
   memset(id, 0, sizeof(*id));
   if (     !stream
         || stream->scheme != VFS_SCHEME_NONE
         || !(stream->hints & RFILE_HINT_UNBUFFERED)
         || stream->fd < 0)
      return false;
#if defined(_WIN32) && !defined(_XBOX)
   return (h = (HANDLE)_get_osfhandle(stream->fd)) != INVALID_HANDLE_VALUE
      && vfs_identity_handle(h, id);
#elif defined(VFS_OPEN_FSTAT)
   if (fstat(stream->fd, &st) != 0)
      return false;
   vfs_identity_stat(&st, id);
   return true;
#else
   return false;
#endif
}

int retro_vfs_stat_identity_impl(const char *path,
      struct retro_vfs_file_identity *id)
{
#if defined(_WIN32) && !defined(_XBOX)
   HANDLE h;
   DWORD err;
#if !defined(LEGACY_WIN32)
   wchar_t path_buf[VFS_WIDE_STACK];
   wchar_t *wpath;
#endif
#elif defined(VFS_OPEN_FSTAT)
   struct stat st;
#endif
   if (!id)
      return -1;
   memset(id, 0, sizeof(*id));
   if (!path || !*path)
      return -1;
#if defined(_WIN32) && !defined(_XBOX)
   /* Opened only to be asked: no data access, shared with everyone, and
    * a folder opens too */
#if defined(LEGACY_WIN32)
   h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#else
   if (!(wpath = utf8_to_utf16_string_buf_or_alloc(path, path_buf, VFS_WIDE_STACK)))
      return -1;
   h = CreateFileW(wpath, FILE_READ_ATTRIBUTES,
         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
   vfs_wide_free(wpath, path_buf);
#endif
   if (h == INVALID_HANDLE_VALUE)
   {
      err = GetLastError();
      return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
         ? 0 : -1;
   }
   if (GetFileType(h) != FILE_TYPE_DISK || !vfs_identity_handle(h, id))
   {
      CloseHandle(h);
      memset(id, 0, sizeof(*id));
      /* there, but not a file on a volume: a device or a pipe */
      id->type = RETRO_VFS_IDENTITY_OTHER;
      return 1;
   }
   CloseHandle(h);
   return 1;
#elif defined(VFS_OPEN_FSTAT)
   if (stat(path, &st) != 0)
      return errno == ENOENT ? 0 : -1;
   vfs_identity_stat(&st, id);
   return 1;
#else
   return -1;
#endif
}

#if defined(VFS_VOLUME_MAGIC)
/* ext2/3/4, xfs, btrfs, f2fs, tmpfs, zfs, bcachefs */
static bool vfs_volume_ctime_kept(unsigned long f_type)
{
   static const unsigned long kept[] = { 0xEF53UL, 0x58465342UL,
      0x9123683EUL, 0xF2F52010UL, 0x01021994UL, 0x2FC12FC1UL,
      0xCA451A4EUL };
   size_t i;
   for (i = 0; i < sizeof(kept) / sizeof(kept[0]); i++)
      if (f_type == kept[i])
         return true;
   return false;
}

/* statfs's f_flags holds the mount flags where ST_VALID says so
 * (Linux 2.6.36 on): read-only from the same call as the filesystem */
#ifndef ST_VALID
#define ST_VALID 0x0020
#endif
/* The word is f_flags in glibc 2.13 on, musl and bionic; glibc 2.12
 * has it as f_spare[0], where the kernel puts it. uClibc (which says
 * it is glibc 2.2) is left to statvfs: not every release names it. */
#if defined(__UCLIBC__)
#define VFS_STATFS_FLAGS(fs) 0UL
#elif defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 13)
#define VFS_STATFS_FLAGS(fs) ((unsigned long)(fs).f_flags)
#else
#define VFS_STATFS_FLAGS(fs) ((unsigned long)(fs).f_spare[0])
#endif
#else
#define VFS_STATFS_FLAGS(fs) ((unsigned long)(fs).f_flags)
#endif
static void vfs_volume_statfs(const struct statfs *fs, unsigned long flags,
      struct retro_vfs_volume *vol)
{
   if (vfs_volume_ctime_kept((unsigned long)fs->f_type))
      vol->flags |= RETRO_VFS_VOLUME_CTIME_KEPT;
   if (flags & ST_RDONLY)
      vol->flags |= RETRO_VFS_VOLUME_READ_ONLY;
}

/* The mount an open descriptor is on: statx's STATX_MNT_ID (Linux 5.8,
 * through syscall(), whose wrapper needs _GNU_SOURCE), else /proc's
 * fdinfo. The layout is the kernel's, fixed. */
struct vfs_statx_time { int64_t sec; uint32_t nsec; int32_t pad; };
struct vfs_statx
{
   uint32_t mask, blksize;
   uint64_t attributes;
   uint32_t nlink, uid, gid;
   uint16_t mode, pad0;
   uint64_t ino, size, blocks, attributes_mask;
   struct vfs_statx_time atime, btime, ctime, mtime;
   uint32_t rdev_major, rdev_minor, dev_major, dev_minor;
   uint64_t mnt_id;
   uint64_t spare[13];
};
#define VFS_STATX_MNT_ID     0x1000U
#define VFS_AT_EMPTY_PATH    0x1000

static bool vfs_fdinfo_mount(int fd, uint64_t *mnt)
{
   static const char key[] = "mnt_id:";
   char name[64];
   char text[512];
   const char *s = text;
   ssize_t got;
   int pfd;
   snprintf(name, sizeof(name), "/proc/self/fdinfo/%d", fd);
   if ((pfd = open(name, O_RDONLY | O_CLOEXEC)) < 0)
      return false;
   got = read(pfd, text, sizeof(text) - 1);
   close(pfd);
   if (got <= 0)
      return false;
   text[got] = '\0';
   while (s && *s)
   {
      if (!strncmp(s, key, sizeof(key) - 1))
      {
         char *end;
         unsigned long v;
         s += sizeof(key) - 1;
         while (*s == ' ' || *s == '\t')
            s++;
         if (*s < '0' || *s > '9')
            return false;
         v = strtoul(s, &end, 10);
         if (*end != '\n' && *end != '\0')
            return false;
         *mnt = (uint64_t)v;
         return true;
      }
      if ((s = strchr(s, '\n')))
         s++;
   }
   return false;
}

static bool vfs_volume_mount(int dirfd, const char *path, int fd,
      uint64_t *mnt)
{
#if defined(SYS_statx)
   struct vfs_statx stx;
   if (     syscall(SYS_statx, dirfd, path,
               path[0] ? 0 : VFS_AT_EMPTY_PATH, VFS_STATX_MNT_ID, &stx) == 0
         && (stx.mask & VFS_STATX_MNT_ID))
   {
      *mnt = stx.mnt_id;
      return true;
   }
#else
   (void)dirfd;
   (void)path;
#endif
   return fd >= 0 && vfs_fdinfo_mount(fd, mnt);
}
#elif defined(VFS_VOLUME_NAME)
static bool vfs_volume_ctime_kept(const char *name)
{
   static const char *const kept[] = { "apfs", "hfs", "ufs", "ffs", "zfs",
      "tmpfs" };
   size_t i;
   for (i = 0; i < sizeof(kept) / sizeof(kept[0]); i++)
      if (!strcmp(name, kept[i]))
         return true;
   return false;
}

static void vfs_volume_statfs(const struct statfs *fs,
      struct retro_vfs_volume *vol)
{
   if (vfs_volume_ctime_kept(fs->f_fstypename))
      vol->flags |= RETRO_VFS_VOLUME_CTIME_KEPT;
   if (fs->f_flags & MNT_RDONLY)
      vol->flags |= RETRO_VFS_VOLUME_READ_ONLY;
}
#endif

#if defined(_WIN32) && !defined(_XBOX)
/* GetVolumeInformationByHandleW, Vista and later, by name; looked up
 * once, lock-free: a caller that finds nothing published looks it up
 * itself, and the first to claim the slot publishes */
typedef BOOL (WINAPI *vfs_vol_info_t)(HANDLE, LPWSTR, DWORD, LPDWORD,
      LPDWORD, LPDWORD, LPWSTR, DWORD);
#define VFS_PROC_CLAIMED (1 << 0)
#define VFS_PROC_READY   (1 << 1)
static retro_atomic_int_t vfs_vol_info_state;
static vfs_vol_info_t vfs_vol_info_cached;

static vfs_vol_info_t vfs_vol_info(void)
{
   vfs_vol_info_t p;
   if (retro_atomic_load_acquire_int(&vfs_vol_info_state) & VFS_PROC_READY)
      return vfs_vol_info_cached;
   p = (vfs_vol_info_t)GetProcAddress(GetModuleHandleA("kernel32.dll"),
         "GetVolumeInformationByHandleW");
   if (!(retro_atomic_fetch_or_int(&vfs_vol_info_state, VFS_PROC_CLAIMED)
            & VFS_PROC_CLAIMED))
   {
      vfs_vol_info_cached = p;
      retro_atomic_store_release_int(&vfs_vol_info_state,
            VFS_PROC_CLAIMED | VFS_PROC_READY);
   }
   return p;
}

static bool vfs_volume_handle(HANDLE h, struct retro_vfs_volume *vol)
{
   DWORD fs_flags = 0;
   vfs_vol_info_t info = vfs_vol_info();
   if (!info || !info(h, NULL, 0, NULL, NULL, &fs_flags, NULL, 0))
      return false;
   /* ChangeTime is any writer's to set: never CTIME_KEPT */
   if (fs_flags & FILE_READ_ONLY_VOLUME)
      vol->flags |= RETRO_VFS_VOLUME_READ_ONLY;
   return true;
}
#endif

bool retro_vfs_file_volume_impl(libretro_vfs_implementation_file *stream,
      unsigned want, struct retro_vfs_volume *vol)
{
#if defined(VFS_VOLUME_MAGIC) || defined(VFS_VOLUME_NAME)
   struct statfs fs;
#elif defined(VFS_VOLUME_STATVFS)
   struct statvfs fs;
#endif
   if (!vol)
      return false;
   memset(vol, 0, sizeof(*vol));
   if (     !stream
         || stream->scheme != VFS_SCHEME_NONE
         || !(stream->hints & RFILE_HINT_UNBUFFERED)
         || stream->fd < 0)
      return false;
#if defined(_WIN32) && !defined(_XBOX)
   if (want & RETRO_VFS_VOLUME_WANT_KIND)
      vol->kind = vfs_volume_kind(stream->orig_path);
   if (want & RETRO_VFS_VOLUME_WANT_MOUNT)
      goto fail;
   if (     (want & RETRO_VFS_VOLUME_WANT_FLAGS)
         && !vfs_volume_handle((HANDLE)_get_osfhandle(stream->fd), vol))
      goto fail;
   return true;
#else
   if (want & RETRO_VFS_VOLUME_WANT_FLAGS)
   {
#if defined(VFS_VOLUME_MAGIC) || defined(VFS_VOLUME_NAME)
      if (fstatfs(stream->fd, &fs) != 0)
         goto fail;
#if defined(VFS_VOLUME_MAGIC)
      {
         unsigned long flags = VFS_STATFS_FLAGS(fs);
         if (!(flags & ST_VALID))
         {
            /* A kernel before 2.6.36, or a libc that does not name
             * the word: the flags from statvfs */
            struct statvfs svfs;
            if (fstatvfs(stream->fd, &svfs) != 0)
               goto fail;
            flags = (svfs.f_flag & ST_RDONLY) ? ST_RDONLY : 0;
         }
         vfs_volume_statfs(&fs, flags, vol);
      }
#else
      vfs_volume_statfs(&fs, vol);
#endif
#elif defined(VFS_VOLUME_STATVFS)
      if (fstatvfs(stream->fd, &fs) != 0)
         goto fail;
      if (fs.f_flag & ST_RDONLY)
         vol->flags |= RETRO_VFS_VOLUME_READ_ONLY;
#else
      goto fail;
#endif
   }
   if (want & RETRO_VFS_VOLUME_WANT_MOUNT)
   {
#if defined(VFS_VOLUME_MAGIC)
      if (!vfs_volume_mount(stream->fd, "", stream->fd, &vol->mount))
         goto fail;
      vol->flags |= RETRO_VFS_VOLUME_MOUNT;
#else
      goto fail;
#endif
   }
   return true;
#endif
fail:
   memset(vol, 0, sizeof(*vol));
   return false;
}

int retro_vfs_stat_volume_impl(const char *path, unsigned want,
      struct retro_vfs_volume *vol)
{
#if defined(_WIN32) && !defined(_XBOX)
   HANDLE h;
   DWORD err;
#if !defined(LEGACY_WIN32)
   wchar_t path_buf[VFS_WIDE_STACK];
   wchar_t *wpath;
#endif
#elif defined(VFS_VOLUME_MAGIC) || defined(VFS_VOLUME_NAME)
   struct statfs fs;
#elif defined(VFS_VOLUME_STATVFS)
   struct statvfs fs;
#endif
   if (!vol)
      return -1;
   memset(vol, 0, sizeof(*vol));
   if (!path || !*path)
      return -1;
#if defined(_WIN32) && !defined(_XBOX)
   if (want & RETRO_VFS_VOLUME_WANT_MOUNT)
      return -1;
#if defined(LEGACY_WIN32)
   h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
#else
   if (!(wpath = utf8_to_utf16_string_buf_or_alloc(path, path_buf, VFS_WIDE_STACK)))
      return -1;
   h = CreateFileW(wpath, FILE_READ_ATTRIBUTES,
         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
   vfs_wide_free(wpath, path_buf);
#endif
   if (h == INVALID_HANDLE_VALUE)
   {
      err = GetLastError();
      return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
         ? 0 : -1;
   }
   if ((want & RETRO_VFS_VOLUME_WANT_FLAGS) && !vfs_volume_handle(h, vol))
   {
      CloseHandle(h);
      memset(vol, 0, sizeof(*vol));
      return -1;
   }
   CloseHandle(h);
   if (want & RETRO_VFS_VOLUME_WANT_KIND)
      vol->kind = vfs_volume_kind(path);
   return 1;
#elif defined(VFS_VOLUME_MAGIC) || defined(VFS_VOLUME_NAME) \
   || defined(VFS_VOLUME_STATVFS)
   if (want & RETRO_VFS_VOLUME_WANT_FLAGS)
   {
#if defined(VFS_VOLUME_STATVFS)
      if (statvfs(path, &fs) != 0)
         return errno == ENOENT ? 0 : -1;
      if (fs.f_flag & ST_RDONLY)
         vol->flags |= RETRO_VFS_VOLUME_READ_ONLY;
#else
      if (statfs(path, &fs) != 0)
         return errno == ENOENT ? 0 : -1;
#if defined(VFS_VOLUME_MAGIC)
      {
         unsigned long flags = VFS_STATFS_FLAGS(fs);
         if (!(flags & ST_VALID))
         {
            struct statvfs svfs;
            if (statvfs(path, &svfs) != 0)
               return errno == ENOENT ? 0 : -1;
            flags = (svfs.f_flag & ST_RDONLY) ? ST_RDONLY : 0;
         }
         vfs_volume_statfs(&fs, flags, vol);
      }
#else
      vfs_volume_statfs(&fs, vol);
#endif
#endif
   }
   if (want & RETRO_VFS_VOLUME_WANT_MOUNT)
   {
#if defined(VFS_VOLUME_MAGIC)
      int fd = -1;
      bool ok;
#if defined(SYS_statx)
      struct vfs_statx stx;
      if (     syscall(SYS_statx, AT_FDCWD, path, 0, VFS_STATX_MNT_ID,
                  &stx) == 0
            && (stx.mask & VFS_STATX_MNT_ID))
      {
         vol->mount  = stx.mnt_id;
         vol->flags |= RETRO_VFS_VOLUME_MOUNT;
         return 1;
      }
#endif
      /* Opened only to name it: O_PATH reaches a file we may only run */
#ifdef O_PATH
      fd = open(path, O_PATH | O_CLOEXEC);
#else
      fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
#endif
      if (fd < 0)
      {
         int e = errno;
         memset(vol, 0, sizeof(*vol));
         return e == ENOENT ? 0 : -1;
      }
      ok = vfs_fdinfo_mount(fd, &vol->mount);
      close(fd);
      if (!ok)
      {
         memset(vol, 0, sizeof(*vol));
         return -1;
      }
      vol->flags |= RETRO_VFS_VOLUME_MOUNT;
#else
      memset(vol, 0, sizeof(*vol));
      return -1;
#endif
   }
   return 1;
#else
   (void)want;
   return -1;
#endif
}

#if defined(VFS_VOLUME_MAGIC)
/* <linux/fsverity.h>'s, which older NDKs lack; the ioctl numbers carry
 * their sizes */
struct vfs_verity_enable
{
   uint32_t version;
   uint32_t hash_algorithm;
   uint32_t block_size;
   uint32_t salt_size;
   uint64_t salt_ptr;
   uint32_t sig_size;
   uint32_t reserved1;
   uint64_t sig_ptr;
   uint64_t reserved2[11];
};
struct vfs_verity_head   { uint16_t algorithm; uint16_t size; };
struct vfs_verity_digest
{
   struct vfs_verity_head head;
   uint8_t digest[RETRO_VFS_VERITY_MAX];
};
typedef char vfs_verity_enable_size[
      sizeof(struct vfs_verity_enable) == 128 ? 1 : -1];
typedef char vfs_verity_head_size[
      sizeof(struct vfs_verity_head) == 4 ? 1 : -1];
#define VFS_VERITY_SHA256         1
#define VFS_FS_IOC_ENABLE_VERITY  _IOW('f', 133, struct vfs_verity_enable)
#define VFS_FS_IOC_MEASURE_VERITY _IOWR('f', 134, struct vfs_verity_head)
#endif

size_t retro_vfs_file_verity_measure_impl(
      libretro_vfs_implementation_file *stream, uint8_t *digest, size_t cap)
{
#if defined(VFS_VOLUME_MAGIC)
   struct vfs_verity_digest d;
   if (     !stream || !digest
         || stream->scheme != VFS_SCHEME_NONE
         || !(stream->hints & RFILE_HINT_UNBUFFERED)
         || stream->fd < 0)
      return 0;
   memset(&d, 0, sizeof(d));
   d.head.size = RETRO_VFS_VERITY_MAX;
   if (     ioctl(stream->fd, VFS_FS_IOC_MEASURE_VERITY, &d) != 0
         || !d.head.size
         || d.head.size > RETRO_VFS_VERITY_MAX
         || d.head.size > cap)
      return 0;
   memcpy(digest, d.digest, d.head.size);
   return d.head.size;
#else
   (void)stream;
   (void)digest;
   (void)cap;
   return 0;
#endif
}

int retro_vfs_file_verity_enable_impl(
      libretro_vfs_implementation_file *stream)
{
#if defined(VFS_VOLUME_MAGIC)
   struct vfs_verity_enable arg;
   if (     !stream
         || stream->scheme != VFS_SCHEME_NONE
         || !(stream->hints & RFILE_HINT_UNBUFFERED)
         || stream->fd < 0)
      return -1;
   memset(&arg, 0, sizeof(arg));
   arg.version        = 1;
   arg.hash_algorithm = VFS_VERITY_SHA256;
   arg.block_size     = 4096;
   if (ioctl(stream->fd, VFS_FS_IOC_ENABLE_VERITY, &arg) == 0
         || errno == EEXIST)
      return 1;
   switch (errno)
   {
      /* Not this filesystem, mount or kernel, not ours (Play's
       * nativeLibraryDir), or open for writing somewhere */
      case EOPNOTSUPP:
      case ENOTTY:
      case EROFS:
      case EACCES:
      case EPERM:
      case ETXTBSY:
         return 0;
      default:
         break;
   }
   return -1;
#else
   return stream ? 0 : -1;
#endif
}

const uint8_t *retro_vfs_file_map_impl(libretro_vfs_implementation_file *stream,
      int64_t *len)
{
#ifdef VFS_HAVE_FILE_MAPPING
   uint64_t size;
#endif
   if (len)
      *len = 0;
#ifdef VFS_HAVE_FILE_MAPPING
   if (     !stream
         || stream->scheme != VFS_SCHEME_NONE
         || !(stream->hints & RFILE_HINT_UNBUFFERED)
         || stream->fd < 0)
      return NULL;
   /* Mapped already, by the hint or by an earlier call */
   if (stream->mapped && (stream->hints
            & (RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS | RFILE_HINT_LENT_MAP)))
   {
      if (vfs_map_lost(stream))
         return NULL;
      if (len)
         *len = (int64_t)stream->mapsize;
      return stream->mapped;
   }
   if (stream->mapped || retro_vfs_file_size_impl(stream) <= 0)
      return NULL;
   /* Its size now: a stable open's is as opened */
   size = (uint64_t)stream->size;
   if (size > (uint64_t)(size_t)-1)
      return NULL;
#if defined(HAVE_MMAP)
   {
      void *p = mmap(NULL, (size_t)size, PROT_READ, MAP_SHARED,
            stream->fd, 0);
      if (p == MAP_FAILED)
         return NULL;
      stream->mapped    = (uint8_t*)p;
      stream->map_guard = vfs_map_guard_add(p, size);
   }
#else
   {
      HANDLE fh = (HANDLE)_get_osfhandle(stream->fd);
      HANDLE mh;
      if (fh == INVALID_HANDLE_VALUE
            || !(mh = CreateFileMapping(fh, NULL, PAGE_READONLY, 0, 0, NULL)))
         return NULL;
      if (!(stream->mapped = (uint8_t*)MapViewOfFile(mh, FILE_MAP_READ,
                  0, 0, (SIZE_T)size)))
      {
         CloseHandle(mh);
         return NULL;
      }
      stream->map_handle = mh;
   }
#endif
   stream->mapsize = size;
   stream->hints  |= RFILE_HINT_LENT_MAP;
   if (len)
      *len = (int64_t)size;
   return stream->mapped;
#else
   (void)stream;
   return NULL;
#endif
}

#if defined(_WIN32) && !defined(VITA) && !defined(__PSL1GHT__) && !defined(__PS3__)
#if defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
/* Use _stat64 explicitly to match the struct _stat64 buffer the caller
 * declares.  The bare _stat is a macro that expands to _stat64i32 on
 * VS2005+ (or _stat32 with _USE_32BIT_TIME_T), neither of which match
 * struct _stat64 -- passing the wrong struct silently truncates
 * st_size.  _stat64 has been in MSVC since VS2003 (_MSC_VER >= 1300)
 * and is provided by mingw-w64.  VC6 has no 64-bit time_t at all;
 * _stati64 is the only match. */
/* GetFileAttributesEx rather than GetFileAttributes: same availability
 * (Win98/NT4+), and it also hands back the last-write FILETIME, which
 * unlike the CRT's st_mtime can represent dates before 1970. */
static int vfs_stat_win32_ansi(const char *path, size_t trim,
      struct _stat64 *stat_buf, DWORD *file_info, FILETIME *mtime_ft)
{
   WIN32_FILE_ATTRIBUTE_DATA ad;
   char local_buf[MAX_PATH];
   char *path_local = utf8_to_local_string_buf_or_alloc(path,
         local_buf, sizeof(local_buf));

   if (!path_local)
      return 0;

   if (trim)
   {
      size_t length = strlen(path_local);
      if (length < trim)
      {
         if (path_local != local_buf)
            free(path_local);
         return 0;
      }
      path_local[length - trim] = 0;
   }

   if (!GetFileAttributesExA(path_local, GetFileExInfoStandard, &ad))
   {
      if (path_local != local_buf)
         free(path_local);
      return 0;
   }
   *file_info = ad.dwFileAttributes;
   *mtime_ft  = ad.ftLastWriteTime;

#if defined(_MSC_VER) && _MSC_VER < 1300
   if (_stati64(path_local, (struct _stati64*)stat_buf) != 0)
#else
   if (_stat64(path_local, stat_buf) != 0)
#endif
   {
      if (path_local != local_buf)
         free(path_local);
      return 0;
   }

   if (path_local != local_buf)
      free(path_local);
   return 1;
}
#endif

#if !defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
static int vfs_stat_win32_wide(const char *path, size_t trim,
      struct _stat64 *stat_buf, DWORD *file_info, FILETIME *mtime_ft)
{
   WIN32_FILE_ATTRIBUTE_DATA ad;
   /* The wide path on the stack where it fits - every path but a long
    * one - instead of an allocation for each stat */
   wchar_t  path_buf[VFS_WIDE_STACK];
   wchar_t *path_wide = utf8_to_utf16_string_buf_or_alloc(path, path_buf, VFS_WIDE_STACK);
   int      ok        = 1;

   if (!path_wide)
      return 0;

   if (trim)
   {
      size_t length = wcslen(path_wide);
      if (length < trim)
      {
         vfs_wide_free(path_wide, path_buf);
         return 0;
      }
      path_wide[length - trim] = 0;
   }

   if (!GetFileAttributesExW(path_wide, GetFileExInfoStandard, &ad))
      ok = 0;
   else
   {
      *file_info = ad.dwFileAttributes;
      *mtime_ft  = ad.ftLastWriteTime;
      /* The size from the same query: a second one (_wstat64) for it
       * opened the path again. Only a link's own size is not its
       * target's, so a reparse point still asks for the target. */
      if (ad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
         ok = _wstat64(path_wide, stat_buf) == 0;
      else
         stat_buf->st_size = (__int64)(((uint64_t)ad.nFileSizeHigh << 32)
               | ad.nFileSizeLow);
   }

   vfs_wide_free(path_wide, path_buf);
   return ok;
}
#endif
#endif

/* One platform ladder serves stat, stat_64, get_mtime and the POSIX
 * fallback of dirent_stat.  @mtime is filled (seconds since the Unix
 * epoch) where the backend reports one, and left untouched otherwise.
 * MTP never does, so a timestamp-only request there fails without
 * contacting the device. */
static int vfs_stat_full_internal(const char *path, int64_t *size,
      int64_t *mtime, bool mtime_only)
{
   int ret = RETRO_VFS_STAT_IS_VALID;
   (void)mtime_only;

   if (!path || !*path)
      return 0;

#ifdef VFS_HAVE_MTP
   if (path_is_mtp(path))
      return mtime_only ? 0 : vfs_mtp_stat(path, size);
#endif
#ifdef HAVE_SMBCLIENT
   if (path_is_smb(path))
      return retro_vfs_stat_smb(path, size, mtime);
#endif
#ifdef HAVE_NFSCLIENT
   if (path_is_nfs(path))
      return retro_vfs_stat_nfs(path, size, mtime);
#endif

#if defined(ANDROID) && defined(HAVE_SAF)
   if (path_is_saf(path))
   {
      struct retro_vfs_saf_path_buffer saf_buf;
      if (!retro_vfs_path_buffer_saf(&saf_buf, path))
         return 0;
      ret = retro_vfs_stat_saf(saf_buf.view.tree, saf_buf.view.path, size, mtime);
      retro_vfs_path_buffer_free_saf(&saf_buf);
      return ret;
   }
#endif

   {
#if defined(VITA)
      /* Vita / PSP */
      SceIoStat stat_buf;
      int dir_ret;
      char path_buf[PATH_MAX_LENGTH];
      size_t _len               = strlcpy(path_buf, path, sizeof(path_buf));
      if (_len > 0 && path_buf[_len-1] == '/')
          path_buf[_len-1]      = '\0';

      dir_ret                   = sceIoGetstat(path_buf, &stat_buf);
      if (dir_ret < 0)
         return 0;

      if (size)
         *size                  = (int64_t)stat_buf.st_size;
      if (mtime)
      {
         time_t t = 0;
         sceRtcGetTime_t(&stat_buf.st_mtime, &t);
         *mtime                 = (int64_t)t;
      }

      if (FIO_S_ISDIR(stat_buf.st_mode))
         ret              |= RETRO_VFS_STAT_IS_DIRECTORY;
      if (!(stat_buf.st_mode & SCE_S_IWUSR))
         ret              |= RETRO_VFS_STAT_IS_READONLY;
#elif defined(__PSL1GHT__) || defined(__PS3__)
      /* Lowlevel Lv2 */
      sysFSStat stat_buf;

      if (sysFsStat(path, &stat_buf) < 0)
         return 0;

      if (size)
         *size = (int64_t)stat_buf.st_size;
      if (mtime)
         *mtime = (int64_t)stat_buf.st_mtime;

      if ((stat_buf.st_mode & S_IFMT) == S_IFDIR)
         ret  |= RETRO_VFS_STAT_IS_DIRECTORY;
      if (!(stat_buf.st_mode & S_IWUSR))
         ret  |= RETRO_VFS_STAT_IS_READONLY;
#elif defined(_WIN32)
      /* Windows
       * Older MSVC _stat may fail on directory paths 
       * with a trailing backslash */
      struct _stat64 stat_buf;
      FILETIME       mtime_ft;
      DWORD file_info;
      size_t length = strlen(path);
      size_t end = length;

      if (length < PATH_MAX_LENGTH)
      {
         while (end > 0 && (path[end - 1] == '\\' || path[end - 1] == '/'))
         {
            /* Keep drive roots intact. */
            if (end == 3 &&
                  ((((path[0] >= 'A') && (path[0] <= 'Z')) ||
                    ((path[0] >= 'a') && (path[0] <= 'z'))) &&
                   path[1] == ':' && path[2] == '\\'))
               break;
            end--;
         }
      }
      if (!end)
         return 0;
      /* Trim the owned converted path, not a second UTF-8 staging copy.
       * Count separators before conversion: a DBCS trail byte may be 0x5c. */
#if defined(LEGACY_WIN32_RUNTIME)
      if (win32_needs_local_encoding())
      {
         if (!vfs_stat_win32_ansi(path, length - end, &stat_buf, &file_info, &mtime_ft))
            return 0;
      }
      else if (!vfs_stat_win32_wide(path, length - end, &stat_buf, &file_info, &mtime_ft))
         return 0;
#elif defined(LEGACY_WIN32)
      if (!vfs_stat_win32_ansi(path, length - end, &stat_buf, &file_info, &mtime_ft))
         return 0;
#else
      if (!vfs_stat_win32_wide(path, length - end, &stat_buf, &file_info, &mtime_ft))
         return 0;
#endif

      if (size)
         *size = (int64_t)stat_buf.st_size;
      if (mtime)
         *mtime = vfs_filetime_to_unix(&mtime_ft);

      if (file_info & FILE_ATTRIBUTE_DIRECTORY)
         ret  |= RETRO_VFS_STAT_IS_DIRECTORY;
      if (file_info & FILE_ATTRIBUTE_READONLY)
         ret  |= RETRO_VFS_STAT_IS_READONLY;
#elif defined(GEKKO)
      /* On GEKKO platforms, paths cannot have
       * trailing slashes - we must therefore
       * remove them */
      size_t _len;
      char path_buf[PATH_MAX_LENGTH];
      struct stat stat_buf;

      _len = strlcpy(path_buf, path, sizeof(path_buf));
      if (_len > 0 && path_buf[_len - 1] == '/')
          path_buf[_len - 1] = '\0';

      if (stat(path_buf, &stat_buf) < 0)
         return 0;

      if (size)
         *size = (int64_t)stat_buf.st_size;
      if (mtime)
         *mtime = (int64_t)stat_buf.st_mtime;

      if (S_ISDIR(stat_buf.st_mode))
         ret |= RETRO_VFS_STAT_IS_DIRECTORY;
      if (S_ISCHR(stat_buf.st_mode))
         ret |= RETRO_VFS_STAT_IS_CHARACTER_SPECIAL;
      if (!(stat_buf.st_mode & S_IWUSR))
         ret |= RETRO_VFS_STAT_IS_READONLY;
#else
      /* Every other platform */
/* _LARGEFILE64_SOURCE is a request for the LFS64 API, not evidence
 * that it exists: Darwin, the 3DS and PSP toolchains, DJGPP and musl
 * from 1.2.4 have no stat64 to offer whoever asks.  Paired with a libc
 * known to carry it, so that a build defining the macro for its own
 * reasons cannot turn this into a compile error. */
#if defined(_LARGEFILE64_SOURCE) \
      && (defined(__GLIBC__) || defined(__ANDROID__) || defined(__UCLIBC__))
      struct stat64 stat_buf;
      if (stat64(path, &stat_buf) < 0)
         return 0;
#else
      struct stat stat_buf;

      if (stat(path, &stat_buf) < 0)
         return 0;
#endif

      if (size)
         *size = (int64_t)stat_buf.st_size;
      if (mtime)
         *mtime = (int64_t)stat_buf.st_mtime;

      if (S_ISDIR(stat_buf.st_mode))
         ret |= RETRO_VFS_STAT_IS_DIRECTORY;
      if (S_ISCHR(stat_buf.st_mode))
         ret |= RETRO_VFS_STAT_IS_CHARACTER_SPECIAL;
      if (!(stat_buf.st_mode & S_IWUSR))
         ret |= RETRO_VFS_STAT_IS_READONLY;
#endif
   }
   return ret;
}

static INLINE int retro_vfs_stat_full(const char *path, int64_t *size,
      int64_t *mtime)
{
   return vfs_stat_full_internal(path, size, mtime, false);
}

#ifdef HAVE_ZIP_ASSETS
/* Do not infer absence from access errors or failed path conversions. */
bool retro_vfs_native_path_missing(const char *path)
{
#if defined(VFS_NATIVE) && !defined(LEGACY_WIN32_RUNTIME) && !defined(LEGACY_WIN32)
   wchar_t buf[MAX_PATH];
   DWORD err;
   if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
            buf, MAX_PATH) || GetFileAttributesW(buf) != INVALID_FILE_ATTRIBUTES)
      return false;
   err = GetLastError();
   return err == ERROR_PATH_NOT_FOUND || err == ERROR_FILE_NOT_FOUND;
#elif defined(HAVE_MMAP) && !defined(_WIN32) && !defined(ANDROID)
   struct stat st;
   return stat(path, &st) < 0 && errno == ENOENT;
#else
   (void)path;
   return false;
#endif
}

bool retro_vfs_is_native_directory(const char *path)
{
   return (retro_vfs_stat_full(path, NULL, NULL) & RETRO_VFS_STAT_IS_DIRECTORY) != 0;
}
#endif

int retro_vfs_stat_64_impl(const char *path, int64_t *size)
{
   int flags = retro_vfs_stat_full(path, size, NULL);
#ifdef HAVE_ASSET_MOUNTS
   if (!flags)
      flags = file_archive_stat(path, size);
#endif
   return flags;
}

bool retro_vfs_quiet_impl(const char *path, int waits)
{
#ifdef HAVE_SMBCLIENT
   if (path_is_smb(path))
      return retro_vfs_quiet_smb(waits);
#endif
#ifdef HAVE_NFSCLIENT
   if (path_is_nfs(path))
      return retro_vfs_quiet_nfs(path, waits);
#endif
   return false;
}

int retro_vfs_presence_impl(const char *path)
{
#ifdef HAVE_SMBCLIENT
   if (path_is_smb(path))
      return retro_vfs_presence_smb(path);
#endif
#ifdef HAVE_NFSCLIENT
   if (path_is_nfs(path))
      return retro_vfs_presence_nfs(path);
#endif
   return (retro_vfs_stat_64_impl(path, NULL) & RETRO_VFS_STAT_IS_VALID) ? 1 : 0;
}

int retro_vfs_get_mtime_impl(const char *path, int64_t *mtime)
{
   /* A backend with no time for the file leaves @t untouched */
   int64_t t = INT64_MIN;
   if (!mtime || !vfs_stat_full_internal(path, NULL, &t, true)
         || t == INT64_MIN)
      return -1;
   *mtime = t;
   return 0;
}

int retro_vfs_stat_impl(const char *path, int32_t *size)
{
   int64_t size64 = 0;
   int ret = retro_vfs_stat_64_impl(path, size ? &size64 : NULL);

   /* If a file is larger than 2 GiB, size64 holds the correct value
    * but a naked (int32_t) cast would truncate -- worse, on files in
    * (INT32_MAX, UINT32_MAX] the high bit wraps and callers see a
    * negative size that they may interpret as an error.  Saturate to
    * INT_MAX so a caller using the legacy API gets a clamped-large
    * value rather than a corrupted one, and migrate to
    * retro_vfs_stat_64_impl for files that need the real size.
    * INT_MAX is used instead of INT32_MAX for C89 / VC6 portability
    * (stdint.h's INT32_MAX is a C99 addition; INT_MAX is C89).  int
    * is 32-bit on all MSVC targets including VC6, so INT_MAX ==
    * INT32_MAX everywhere this code runs. */
   if (size)
      *size = (size64 > (int64_t)INT_MAX) ? INT_MAX : (int32_t)size64;

   return ret;
}

#if defined(VITA)
#define path_mkdir_err(ret) (((ret) == SCE_ERROR_ERRNO_EEXIST))
#elif defined(PSP) || defined(PS2) || defined(_3DS) || defined(WIIU) || defined(SWITCH)
#define path_mkdir_err(ret) ((ret) == -1)
#else
#define path_mkdir_err(ret) ((ret) < 0 && errno == EEXIST)
#endif

int retro_vfs_mkdir_impl(const char *dir)
{
#ifdef HAVE_SMBCLIENT
   if (path_is_smb(dir))
      return retro_vfs_mkdir_smb(dir);
#endif
#ifdef HAVE_NFSCLIENT
   if (path_is_nfs(dir))
      return retro_vfs_mkdir_nfs(dir);
#endif
#if defined(ANDROID) && defined(HAVE_SAF)
   if (path_is_saf(dir))
   {
      int ret;
      struct retro_vfs_saf_path_buffer saf_buf;
      if (!retro_vfs_path_buffer_saf(&saf_buf, dir))
         return -1;
      ret = retro_vfs_mkdir_saf(saf_buf.view.tree, saf_buf.view.path);
      retro_vfs_path_buffer_free_saf(&saf_buf);
      return ret;
   }
   else
#endif
   {
#if defined(_WIN32)
      int ret = -1;
#if defined(LEGACY_WIN32_RUNTIME)
      if (win32_needs_local_encoding())
         ret = _mkdir(dir);
      else
#endif
#if defined(LEGACY_WIN32) && !defined(LEGACY_WIN32_RUNTIME)
      ret = _mkdir(dir);
#else
      {
         wchar_t buf[MAX_PATH];
         wchar_t *wide = utf8_to_utf16_string_buf_or_alloc(dir, buf, MAX_PATH);
         if (wide)
         {
            ret = _wmkdir(wide);
            if (wide != buf)
               free(wide);
         }
      }
#endif
#elif TARGET_OS_IPHONE
      int ret = mkdir(dir, 0755);
#elif defined(VITA)
      int ret = sceIoMkdir(dir, 0777);
#elif defined(__QNX__)
      int ret = mkdir(dir, 0777);
#elif defined(GEKKO) || defined(WIIU)
      /* On GEKKO platforms, mkdir() fails if
       * the path has a trailing slash. We must
       * therefore remove it. */
      size_t len = strlen(dir);
      int ret;
      if (len && dir[len - 1] == '/')
      {
         char local[256];
         char *path = len <= sizeof(local) ? local : (char*)malloc(len);
         if (!path)
            return -1;
         memcpy(path, dir, len - 1);
         path[len - 1] = '\0';
         ret = mkdir(path, 0750);
         if (path != local)
            free(path);
      }
      else
         ret = mkdir(dir, 0750);
#else
      int ret = mkdir(dir, 0750);
#endif

      if (path_mkdir_err(ret))
         return -2;
      return ret < 0 ? -1 : 0;
   }
}

/* Removes the empty directory @dir.  0 on success, -1 otherwise -
 * including a directory that is not empty, and platforms with no
 * directory removal here, where an empty directory is simply left. */
int retro_vfs_rmdir_impl(const char *dir)
{
#ifdef HAVE_SMBCLIENT
   if (path_is_smb(dir))
      return retro_vfs_rmdir_smb(dir);
#endif
#ifdef HAVE_NFSCLIENT
   if (path_is_nfs(dir))
      return retro_vfs_rmdir_nfs(dir);
#endif
   if (!dir || !*dir)
      return -1;
#if defined(ANDROID) && defined(HAVE_SAF)
   if (path_is_saf(dir))
   {
      int ret;
      struct retro_vfs_saf_path_buffer saf_buf;
      if (!retro_vfs_path_buffer_saf(&saf_buf, dir))
         return -1;
      ret = retro_vfs_file_remove_saf(saf_buf.view.tree,
            saf_buf.view.path);
      retro_vfs_path_buffer_free_saf(&saf_buf);
      return ret == 0 ? 0 : -1;
   }
#endif
   {
#if defined(_WIN32) && !defined(_XBOX)
#if defined(LEGACY_WIN32_RUNTIME)
      int ret = -1;

      if (win32_needs_local_encoding())
         ret  = _rmdir(dir);
      else
      {
         wchar_t path_buf[VFS_WIDE_STACK];
         wchar_t *dir_w = utf8_to_utf16_string_buf_or_alloc(dir, path_buf, VFS_WIDE_STACK);
         if (dir_w)
         {
            ret = _wrmdir(dir_w);
            vfs_wide_free(dir_w, path_buf);
         }
      }
#elif defined(LEGACY_WIN32)
      int ret = _rmdir(dir);
#else
      int ret        = -1;
      wchar_t path_buf[VFS_WIDE_STACK];
      wchar_t *dir_w = utf8_to_utf16_string_buf_or_alloc(dir, path_buf, VFS_WIDE_STACK);

      if (dir_w)
      {
         ret = _wrmdir(dir_w);
         vfs_wide_free(dir_w, path_buf);
      }
#endif
#elif defined(VITA)
      int ret = sceIoRmdir(dir);
#elif defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) \
   || defined(__OpenBSD__) || defined(__NetBSD__) || defined(__DragonFly__) \
   || defined(__HAIKU__) || defined(__QNX__) || defined(__EMSCRIPTEN__)
      int ret = rmdir(dir);
#else
      /* No directory removal wired up for this platform yet */
      int ret = -1;
#endif
      return ret < 0 ? -1 : 0;
   }
}

#if defined(_WIN32)
/* Worst-case UTF-8 for a find-data name, terminator included.
 *
 * W: cFileName is WCHAR[MAX_PATH].  A BMP unit is at most 3 UTF-8 bytes;
 * a surrogate pair is 2 units for 4 bytes, so 3 per unit bounds both.
 *
 * A: cFileName is CHAR[MAX_PATH] in the local codepage.  One SBCS byte
 * is one BMP character, so it is bounded by the same 3; DBCS spends two
 * bytes per character and is cheaper still.
 *
 * The old code decoded back over cFileName itself, which is 520 bytes on
 * the W path and 260 on the A path - short of this bound whenever the
 * name is not ASCII, so a 174-character CJK name (255 is legal on NTFS)
 * was silently strlcpy()-truncated.  It also destroyed the source
 * encoding in place, making the function return garbage if ever called
 * twice on one entry. */
#define VFS_WIN32_NAME_UTF8_MAX (MAX_PATH * 3 + 1)
#endif

#if (defined(ANDROID) && defined(HAVE_SAF)) \
      || !(defined(_WIN32) || defined(VITA) \
            || defined(VFS_HAVE_FSTATAT))
#define VFS_NEED_DIRENT_PATH
#endif

#ifdef VFS_FRONTEND
struct retro_vfs_dir_handle
#else
struct libretro_vfs_implementation_dir
#endif
{
   char *orig_path; /* Owned tail storage following the handle. */
#ifdef VFS_NEED_DIRENT_PATH
   char *entry_path;
   size_t entry_path_capacity;
#endif
#ifdef HAVE_ASSET_MOUNTS
   char *children;
   const char *child;
   uint64_t native_names;
   bool virtual_only;
#endif
   bool read_error;
#if defined(_WIN32)
#if defined(LEGACY_WIN32_RUNTIME)
   /* Unlike every other site, the difference here is a type, not a
    * call: the handle carries the find-data across retro_readdir()
    * calls.  A union costs the larger of the two (the W form, by the
    * width of cFileName) and lets both live in one handle. */
   union
   {
      WIN32_FIND_DATA  a;
      WIN32_FIND_DATAW w;
   } entry;
#elif defined(LEGACY_WIN32)
   WIN32_FIND_DATA entry;
#else
   WIN32_FIND_DATAW entry;
#endif
   HANDLE directory;
   bool next;
   /* The search pattern is consumed before the first filename. */
   union
   {
      wchar_t pattern[VFS_WIN32_NAME_UTF8_MAX / 2];
      char name_utf8[VFS_WIN32_NAME_UTF8_MAX];
   } scratch;
#elif defined(VITA)
   SceUID directory;
   SceIoDirent entry;
#elif defined(__PSL1GHT__) || defined(__PS3__)
   int error;
   int directory;
   sysFSDirent entry;
#else
   DIR *directory;
   const struct dirent *entry;
#endif
#if defined(ANDROID) && defined(HAVE_SAF)
   libretro_vfs_implementation_saf_dir *saf_directory;
#endif
#ifdef VFS_HAVE_MTP
   struct vfs_mtp_dir *mtp;
#endif
#ifdef HAVE_SMBCLIENT
   smb_dir_handle* smb_handle;
   bool smb_is_dir;
#endif
#ifdef HAVE_NFSCLIENT
   nfs_dir_handle* nfs_handle;
   const char *nfs_name;
   bool nfs_is_dir;
#endif
};

static bool dirent_check_err(libretro_vfs_implementation_dir *rdir)
{
#if defined(_WIN32)
   return (rdir->directory == INVALID_HANDLE_VALUE);
#elif defined(VITA) || defined(ORBIS)
   return (rdir->directory < 0);
#elif defined(__PSL1GHT__) || defined(__PS3__)
   return (rdir->error != FS_SUCCEEDED);
#else
   return !(rdir->directory);
#endif
}

int retro_vfs_restrict_permissions_impl(const char *path)
{
#if defined(_WIN32) || defined(VITA) || defined(PSP) || defined(PS2) \
      || defined(__PS3__) || defined(GEKKO) || defined(WIIU) \
      || defined(_3DS) || defined(HAVE_LIBNX) || defined(__CELLOS_LV2__) \
      || defined(ORBIS) || defined(DJGPP) || defined(EMSCRIPTEN) \
      || defined(ANDROID) || TARGET_OS_IPHONE || TARGET_OS_TV
   /* No per-user permission model the frontend controls: Windows
    * profile directories and mobile app sandboxes are already
    * private, consoles are single-user. */
   (void)path;
   return 0;
#else
   return chmod(path, S_IRUSR | S_IWUSR) == 0 ? 0 : -1;
#endif
}

int retro_vfs_set_readonly_impl(const char *path, int readonly)
{
   if (!path || !*path)
      return -1;

#if defined(_WIN32) && !defined(_XBOX)
   {
      DWORD attrs;
      int   ret = -1;
#if defined(LEGACY_WIN32_RUNTIME)
      if (win32_needs_local_encoding())
      {
#endif
#if defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
      {
         char local_buf[MAX_PATH];
         char *path_local = utf8_to_local_string_buf_or_alloc(path,
               local_buf, sizeof(local_buf));
         if (!path_local)
            return -1;
         attrs = GetFileAttributes(path_local);
         if (attrs != INVALID_FILE_ATTRIBUTES)
         {
            if (readonly)
               attrs |=  FILE_ATTRIBUTE_READONLY;
            else
               attrs &= ~FILE_ATTRIBUTE_READONLY;
            ret = SetFileAttributes(path_local, attrs) ? 0 : -1;
         }
         if (path_local != local_buf)
            free(path_local);
      }
#endif
#if defined(LEGACY_WIN32_RUNTIME)
      }
      else
#endif
#if !defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
      {
         wchar_t path_buf[VFS_WIDE_STACK];
         wchar_t *path_wide = utf8_to_utf16_string_buf_or_alloc(path, path_buf, VFS_WIDE_STACK);
         if (!path_wide)
            return -1;
         attrs = GetFileAttributesW(path_wide);
         if (attrs != INVALID_FILE_ATTRIBUTES)
         {
            if (readonly)
               attrs |=  FILE_ATTRIBUTE_READONLY;
            else
               attrs &= ~FILE_ATTRIBUTE_READONLY;
            ret = SetFileAttributesW(path_wide, attrs) ? 0 : -1;
         }
         vfs_wide_free(path_wide, path_buf);
      }
#endif
      return ret;
   }
#elif defined(VITA)
   {
      SceIoStat st;
      if (sceIoGetstat(path, &st) < 0)
         return -1;
      /* Owner write bit only: SCE_S_IWOTH is deprecated in the SDK and
       * the contract is "the current user cannot write". */
      if (readonly)
         st.st_mode &= ~SCE_S_IWUSR;
      else
         st.st_mode |=  SCE_S_IWUSR;
      return sceIoChstat(path, &st, SCE_CST_MODE) < 0 ? -1 : 0;
   }
#elif defined(VFS_HAVE_POSIX_METADATA)
   {
      struct stat st;
      mode_t mode;
      if (stat(path, &st) < 0)
         return -1;
      mode = st.st_mode & 07777;
      if (readonly)
         mode &= ~(S_IWUSR | S_IWGRP | S_IWOTH);
      else
         mode |=   S_IWUSR;
      return chmod(path, mode) == 0 ? 0 : -1;
   }
#else
   /* No permission model reachable from here. */
   (void)readonly;
   return -1;
#endif
}

int retro_vfs_set_mtime_impl(const char *path, int64_t mtime)
{
   if (!path || !*path)
      return -1;

#if defined(_WIN32) && !defined(_XBOX)
   {
      HANDLE   h = INVALID_HANDLE_VALUE;
      FILETIME ft;
      BOOL     ok;

      vfs_unix_to_filetime(mtime, &ft);
#if defined(LEGACY_WIN32_RUNTIME)
      if (win32_needs_local_encoding())
      {
#endif
#if defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
      {
         char local_buf[MAX_PATH];
         char *path_local = utf8_to_local_string_buf_or_alloc(path,
               local_buf, sizeof(local_buf));
         if (!path_local)
            return -1;
         h = CreateFile(path_local, FILE_WRITE_ATTRIBUTES,
               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
               FILE_FLAG_BACKUP_SEMANTICS, NULL);
         if (path_local != local_buf)
            free(path_local);
      }
#endif
#if defined(LEGACY_WIN32_RUNTIME)
      }
      else
#endif
#if !defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
      {
         wchar_t path_buf[VFS_WIDE_STACK];
         wchar_t *path_wide = utf8_to_utf16_string_buf_or_alloc(path, path_buf, VFS_WIDE_STACK);
         if (!path_wide)
            return -1;
         h = CreateFileW(path_wide, FILE_WRITE_ATTRIBUTES,
               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
               FILE_FLAG_BACKUP_SEMANTICS, NULL);
         vfs_wide_free(path_wide, path_buf);
      }
#endif
      if (h == INVALID_HANDLE_VALUE)
         return -1;
      /* Creation and access times are left alone. */
      ok = SetFileTime(h, NULL, NULL, &ft);
      CloseHandle(h);
      return ok ? 0 : -1;
   }
#elif defined(VITA)
   {
      SceIoStat st;
      time_t t = (time_t)mtime;
      if (sceIoGetstat(path, &st) < 0)
         return -1;
      sceRtcSetTime_t(&st.st_mtime, t);
      return sceIoChstat(path, &st, SCE_CST_MT) < 0 ? -1 : 0;
   }
#elif defined(VFS_HAVE_POSIX_METADATA)
   {
      struct stat st;
      struct timeval tv[2];
      if (stat(path, &st) < 0)
         return -1;
      /* Keep the access time; only the modification time changes. */
      tv[0].tv_sec  = st.st_atime;
      tv[0].tv_usec = 0;
      tv[1].tv_sec  = (time_t)mtime;
      tv[1].tv_usec = 0;
      return utimes(path, tv) == 0 ? 0 : -1;
   }
#else
   (void)mtime;
   return -1;
#endif
}

/* Create @dir and every missing directory above it.  Same shape as
 * path_mkdir(), kept local so this file does not grow a link-time
 * dependency on file_path_io.c for standalone consumers.  Works from
 * the bottom up: try @dir, on failure make its parent and retry, so a
 * drive root ("C:"), a UNC share prefix or a doubled separator is just
 * a rung that fails harmlessly instead of a component we try to
 * create.  @dir is modified in place and restored before returning.
 * Preserve the final mkdir result: 0 created, -2 exists, -1 failed. */
static int vfs_copy_mkdir_parents(char *dir)
{
   char *sep;
   int   ret = retro_vfs_mkdir_impl(dir);
   if (ret != -1)
      return ret;
   /* Strip the last component (ignoring a trailing separator) and
    * recurse; stop at the top of the string. */
   sep = dir + strlen(dir);
   while (sep > dir && (sep[-1] == '/' || sep[-1] == '\\'))
      sep--;
   while (sep > dir && sep[-1] != '/' && sep[-1] != '\\')
      sep--;
   while (sep > dir && (sep[-1] == '/' || sep[-1] == '\\'))
      sep--;
   if (sep == dir)
      return -1;
   {
      char c = *sep;
      *sep   = '\0';
      vfs_copy_mkdir_parents(dir);
      *sep   = c;
   }
   return retro_vfs_mkdir_impl(dir);
}

/* ---- copy: begin / step / close --------------------------------------
 *
 * A copy is a resumable state machine that the caller advances.  There
 * is no thread in here and no lock: begin() does the up-front checks
 * and opens both ends, step() moves at most the bytes it was asked to
 * and returns, close() releases everything and removes a partial dst.
 * Whoever wants the transfer off their own thread (RetroArch's task
 * queue, a core's worker) makes that decision, not the VFS.
 *
 * Memory: the handle, its two path strings, the two open files, and on
 * the portable path one transfer buffer (1 MiB, 64 KiB if that
 * allocation fails).  The Linux path moves bytes with copy_file_range
 * at explicit offsets, so it needs no buffer at all and resumes exactly
 * where the last step stopped.  On APFS a same-volume copy is a
 * clonefile() in begin(): O(1), no bytes move, step() reports DONE.
 *
 * Speed: with a large budget a step is the same kernel primitive a
 * blocking copy would issue, so throughput is that of the primitive;
 * with a small budget it is bounded latency.  The caller picks. */

/* The samples build with VFS_COPY_DEBUG so a CI lane shows which path
 * each step took and what the platform answered; never set in a
 * frontend build. */
#if defined(VFS_COPY_DEBUG)
#include <stdio.h>
#include <errno.h>
#define VFS_COPY_DBG(...) fprintf(stderr, "[vfs-copy] " __VA_ARGS__)
#else
#define VFS_COPY_DBG(...) do { } while (0)
#endif

/* Transfer buffer for the portable path, which is the one consoles,
 * SAF, SMB and CDROM take -- the places with the least memory to
 * spare.  Measured on a 512 MiB copy: 16 KiB and 64 KiB are clearly
 * slower, and everything from 128 KiB to 1 MiB is the same within
 * run-to-run noise, so 128 KiB is the ceiling and small files get
 * only what they need.  The kernel fast paths allocate nothing. */
#define VFS_COPY_BUF_MAX       (128 * 1024)
#define VFS_COPY_BUF_MIN       (16 * 1024)
/* Largest single kernel request per step; the loop inside a step
 * issues as many as the budget allows. */
#define VFS_COPY_KERNEL_REQ    ((size_t)16 * 1024 * 1024)
/* Default step when the caller passes 0: bounded enough for a frame
 * loop on fast media, large enough that a poll-per-frame caller still
 * moves hundreds of MB/s. */
#define VFS_COPY_DEFAULT_STEP  ((int64_t)4 * 1024 * 1024)

struct retro_vfs_copy_handle
{
   char    *src;
   char    *dst;
   int64_t  total;
   int64_t  done;
   int      status;    /* RETRO_VFS_COPY_RUNNING / DONE / FAILED */
#if defined(VFS_HAVE_COPY_FILE_RANGE)
   int      in_fd;     /* -1 when the kernel path is not in use */
   int      out_fd;
   bool     resumed;   /* destination may still have a reserved tail */
#endif
   /* Portable path: both ends through the VFS so either may be any
    * backend (SAF, SMB, CDROM, native). */
   libretro_vfs_implementation_file *in;
   libretro_vfs_implementation_file *out;
   char   *buf;
   size_t  buf_len;
};

static void vfs_copy_handle_free(struct retro_vfs_copy_handle *h)
{
   if (!h)
      return;
#if defined(VFS_HAVE_COPY_FILE_RANGE)
   if (h->in_fd  >= 0) close(h->in_fd);
   if (h->out_fd >= 0) close(h->out_fd);
#endif
   if (h->in)  retro_vfs_file_close_impl(h->in);
   if (h->out) retro_vfs_file_close_impl(h->out);
   free(h->buf);
   free(h);
}

#if defined(VFS_HAVE_COPY_FILE_RANGE)
/* copy_file_range uses explicit offsets, leaving both native file
 * positions at zero. Transfer ownership together before positioning
 * the streams so cleanup always has exactly one owner per descriptor. */
static int vfs_copy_adopt_files(struct retro_vfs_copy_handle *h)
{
   libretro_vfs_implementation_file *in =
      (libretro_vfs_implementation_file*)calloc(1, sizeof(*in));
   libretro_vfs_implementation_file *out =
      (libretro_vfs_implementation_file*)calloc(1, sizeof(*out));
   if (!in || !out)
   {
      free(in);
      free(out);
      return -1;
   }

   in->scheme = out->scheme = VFS_SCHEME_NONE;
   in->hints = out->hints = RFILE_HINT_UNBUFFERED
      | RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK;
   in->fd = h->in_fd;
   out->fd = h->out_fd;
   h->in_fd = h->out_fd = -1;
   h->in = in;
   h->out = out;
   h->resumed = true;
   return 0;
}
#endif

/* A partial kernel copy must resume at the completed byte count
 * without truncating the destination, regardless of why it stopped. */
static int vfs_copy_open_portable(struct retro_vfs_copy_handle *h)
{
   bool resume = h->done > 0;

   /* No point in a buffer larger than what is left to copy. */
   {
      int64_t left = h->total - h->done;
      h->buf_len   = VFS_COPY_BUF_MAX;
      if (left > 0 && left < (int64_t)h->buf_len)
         h->buf_len = (size_t)left;
      if (h->buf_len < VFS_COPY_BUF_MIN)
         h->buf_len = VFS_COPY_BUF_MIN;
   }
#if defined(VFS_HAVE_COPY_FILE_RANGE)
   if (h->in_fd >= 0)
   {
#if defined(ANDROID) && defined(HAVE_SAF)
      if (path_is_saf(h->src) || path_is_saf(h->dst))
      {
         int out_fd = h->out_fd;
         close(h->in_fd);
         h->in_fd = h->out_fd = -1;
         if (close(out_fd) != 0)
            return -1;
      }
      else
#endif
      if (vfs_copy_adopt_files(h) != 0)
         return -1;
   }
#endif
   if (!h->in)
   {
      h->in = retro_vfs_file_open_impl(h->src, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
      if (!h->in)
         return -1;
      h->out = retro_vfs_file_open_impl(h->dst,
            resume ? (RETRO_VFS_FILE_ACCESS_READ_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING)
                   : RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
      if (!h->out)
         return -1;
   }
   if (resume)
   {
#if defined(VFS_HAVE_COPY_FILE_RANGE)
      h->resumed = true;
#endif
      if (     retro_vfs_file_seek_impl(h->in,  h->done, RETRO_VFS_SEEK_POSITION_START) < 0
            || retro_vfs_file_seek_impl(h->out, h->done, RETRO_VFS_SEEK_POSITION_START) < 0)
         return -1;
   }
   return 0;
}

/* Fully lent copies never need transfer storage. Once a read needs
 * it, retain the buffer until the copy handle is closed. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static bool vfs_copy_alloc_buffer(struct retro_vfs_copy_handle *h)
{
   if (!(h->buf = (char*)malloc(h->buf_len)))
   {
      if (h->buf_len <= VFS_COPY_BUF_MIN
            || !(h->buf = (char*)malloc(VFS_COPY_BUF_MIN)))
         return false;
      h->buf_len = VFS_COPY_BUF_MIN;
   }
   return true;
}

/* One portable step: up to @budget bytes, borrowed when available.
 * Returns the new status. */
static int vfs_copy_step_portable(struct retro_vfs_copy_handle *h, int64_t budget)
{
   /* A read may populate native read-ahead for the next step.
    * Within a step, stop probing once the source declines. */
   bool lend = true;
   char local[512];
   while (budget > 0)
   {
      size_t  want = h->buf_len;
      int64_t n, written;
      const uint8_t *cursor;
      const uint8_t *span = NULL;
      if ((int64_t)want > budget)
         want = (size_t)budget;
      n = lend ? retro_vfs_file_view_impl(h->in, want, &span) : -1;
      if (n < 0)
      {
         char *buf = h->buf;
         lend = false;
         if (!buf)
         {
            /* For a small step or final read, borrow this frame until
             * the destination consumes it. Always read to confirm EOF. */
            if (want <= sizeof(local) || (h->total >= h->done
                     && h->total - h->done <= (int64_t)sizeof(local)))
            {
               buf = local;
               if (want > sizeof(local))
                  want = sizeof(local);
            }
            else
            {
               if (!vfs_copy_alloc_buffer(h))
                  return RETRO_VFS_COPY_FAILED;
               buf = h->buf;
               if (want > h->buf_len)
                  want = h->buf_len;
            }
         }
         n = retro_vfs_file_read_impl(h->in, buf, want);
         span = (const uint8_t*)buf;
      }
      VFS_COPY_DBG("portable: want %lu -> read %lld (done %lld budget %lld)\n",
            (unsigned long)want, (long long)n, (long long)h->done, (long long)budget);
      if (n < 0 || (uint64_t)n > want || (n && !span))
         return RETRO_VFS_COPY_FAILED;
      if (n == 0)
      {
         /* EOF: close dst so a DONE report means "complete and closed". */
         libretro_vfs_implementation_file *out = h->out;
#if defined(VFS_HAVE_COPY_FILE_RANGE)
         /* A destination inherited from the kernel path may still
          * be preallocated at the original source size. */
         if (h->resumed && h->done < h->total
               && retro_vfs_file_truncate_impl(out, h->done) != 0)
            return RETRO_VFS_COPY_FAILED;
#endif
         h->out = NULL;
         if (retro_vfs_file_close_impl(out) != 0)
            return RETRO_VFS_COPY_FAILED;
         return RETRO_VFS_COPY_DONE;
      }
      /* Finish the loan before touching the source again. */
      cursor = span;
      while ((written = retro_vfs_file_write_impl(h->out,
                  cursor, (uint64_t)n)) != n)
      {
         if (written <= 0 || written > n)
            return RETRO_VFS_COPY_FAILED;
         h->done += written;
         budget  -= written;
         cursor  += (size_t)written;
         n       -= written;
      }
      h->done += n;
      budget  -= n;
   }
   return RETRO_VFS_COPY_RUNNING;
}

#if defined(VFS_HAVE_COPY_FILE_RANGE)
/* A kernel that hands back more bytes than it was asked for cannot be
 * held to a step budget.  Real Linux never does; sandboxed kernels
 * (gVisor was observed copying to EOF regardless of len) do.  Once
 * seen, this process stops offering it work: every later copy takes
 * the portable path, which is bounded by construction. */
static bool vfs_cfr_untrusted = false;

/* SAF providers hand back descriptors the kernel can copy between.
 * Open the source before creating or truncating the destination. */
static void vfs_copy_open_fds(struct retro_vfs_copy_handle *h)
{
#if defined(ANDROID) && defined(HAVE_SAF)
   struct retro_vfs_saf_path_buffer split;
   if (path_is_saf(h->src))
   {
      const char *suffix;
      if (!retro_vfs_path_buffer_saf(&split, h->src))
         return;
      suffix = vfs_saf_shared_suffix(h->src, split.view.path, h->dst);
      if (suffix)
         h->in_fd = retro_vfs_copy_open_saf(split.view.tree, split.view.path,
               suffix, &h->out_fd);
      else
         h->in_fd = retro_vfs_file_open_saf(split.view.tree, split.view.path,
               RETRO_VFS_FILE_ACCESS_READ);
      retro_vfs_path_buffer_free_saf(&split);
      if (suffix)
         return;
   }
   else
#endif
      h->in_fd = open(h->src, O_RDONLY | O_CLOEXEC);
   if (h->in_fd < 0)
      return;
#if defined(ANDROID) && defined(HAVE_SAF)
   if (path_is_saf(h->dst))
   {
      if (!retro_vfs_path_buffer_saf(&split, h->dst))
         return;
      h->out_fd = retro_vfs_file_open_saf(split.view.tree, split.view.path,
            RETRO_VFS_FILE_ACCESS_WRITE);
      retro_vfs_path_buffer_free_saf(&split);
   }
   else
#endif
      h->out_fd = open(h->dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
}

/* Kernel path: copy_file_range at explicit offsets, resumable from
 * h->done with no state in the kernel between steps.  Returns 1 if it
 * is in use after this call, 0 if the kernel declined before any byte
 * moved (caller falls back to the portable path), -1 on error. */
static int vfs_copy_open_linux(struct retro_vfs_copy_handle *h)
{
   if (vfs_cfr_untrusted)
   {
      VFS_COPY_DBG("open: kernel path retired, portable\n");
      return 0;
   }
   vfs_copy_open_fds(h);
   if (h->in_fd < 0)
      return 0;
   if (h->out_fd < 0)
   {
      close(h->in_fd);
      h->in_fd = -1;
      return 0;
   }
#ifndef VFS_ANDROID_PRE_LOLLIPOP
   posix_fadvise(h->in_fd, 0, 0, POSIX_FADV_SEQUENTIAL);
   /* Reserve the extent so the copy lands contiguously; harmless if
    * the file system cannot (FAT, tmpfs). */
   if (h->total > 0)
      posix_fallocate(h->out_fd, 0, (off_t)h->total);
#endif
   return 1;
}

/* A refusal can arrive after earlier requests in the same step.
 * Only the unused budget is available to the portable loop. */
static int vfs_copy_fallback_linux(struct retro_vfs_copy_handle *h,
      int64_t budget, int err)
{
   if (err != EXDEV && err != ENOSYS && err != EINVAL
         && err != EOPNOTSUPP && err != EPERM)
      return RETRO_VFS_COPY_FAILED;
   if (vfs_copy_open_portable(h) != 0)
      return RETRO_VFS_COPY_FAILED;
   return vfs_copy_step_portable(h, budget);
}

static int vfs_copy_step_linux(struct retro_vfs_copy_handle *h, int64_t budget)
{
   while (budget > 0 && h->done < h->total)
   {
      int64_t left = h->total - h->done;
      size_t  want = (size_t)(left < (int64_t)VFS_COPY_KERNEL_REQ ? left : (int64_t)VFS_COPY_KERNEL_REQ);
      long long off_in  = (long long)h->done;
      long long off_out = (long long)h->done;
      ssize_t n;
      int err;
      if ((int64_t)want > budget)
         want = (size_t)budget;
      /* Every argument widened to long: syscall() reads its varargs
       * as longs, and an int or unsigned in a register may carry
       * whatever was in its upper half. */
#if defined(VFS_COPY_TEST_FAKE_CFR) && VFS_COPY_TEST_FAKE_CFR == 0
      (void)off_in;
      (void)off_out;
      errno = EXDEV;
      n = -1;
#elif defined(VFS_COPY_TEST_FAKE_CFR) && VFS_COPY_TEST_FAKE_CFR == 3
      /* A successful short request followed by a refusal within
       * the same step. Keep the explicit-offset descriptor semantics. */
      if (!h->done)
      {
         char tmp[1024];
         n = pread(h->in_fd, tmp, want < sizeof(tmp) ? want : sizeof(tmp),
               (off_t)off_in);
         if (n > 0)
            n = pwrite(h->out_fd, tmp, (size_t)n, (off_t)off_out);
      }
      else
      {
         errno = EOPNOTSUPP;
         n = -1;
      }
#elif defined(VFS_COPY_TEST_FAKE_CFR)
      /* Test-only stand-in for a kernel that ignores len and copies to
       * EOF (what gVisor was seen doing): the samples build with this
       * to exercise the distrust-and-resume path on a real kernel. */
      {
         char    tmp[65536];
         ssize_t got, total_fake = 0;
         /* 1: copy to EOF.  2: copy three times what was asked, so the
          * resume-in-place path (kernel left the copy part-way) runs. */
         while ((VFS_COPY_TEST_FAKE_CFR == 1 || (size_t)total_fake < 3 * want)
               && (got = pread(h->in_fd, tmp, sizeof(tmp), (off_t)(off_in + total_fake))) > 0)
         {
            if (pwrite(h->out_fd, tmp, (size_t)got, (off_t)(off_out + total_fake)) != got)
               { got = -1; break; }
            total_fake += got;
         }
         n = got < 0 ? -1 : total_fake;
      }
#else
      n = (ssize_t)syscall(SYS_copy_file_range, (long)h->in_fd, (long)&off_in,
            (long)h->out_fd, (long)&off_out, (long)want, 0L);
#endif
      err = n < 0 ? errno : 0;
      VFS_COPY_DBG("copy_file_range: want %lu at %lld -> %ld errno %d (budget %lld total %lld)\n",
            (unsigned long)want, (long long)h->done, (long)n, err,
            (long long)budget, (long long)h->total);
      if (n < 0)
      {
         if (err == EINTR)
            continue;
         return vfs_copy_fallback_linux(h, budget, err);
      }
      if (n == 0)
         break; /* src shrank under us; what we have is the file */
      if ((size_t)n > want)
      {
         /* Bytes are on disk, so account for them, but this kernel
          * does not honour len: no further kernel steps, here or in
          * any later copy. */
         vfs_cfr_untrusted = true;
         h->done += n;
         if (h->done > h->total)
            h->done = h->total;
         break;
      }
      h->done += n;
      budget  -= n;
   }
   if (vfs_cfr_untrusted && h->done < h->total)
   {
      /* Continue this copy on the portable path from where the
       * kernel left it. */
      if (vfs_copy_open_portable(h) != 0)
         return RETRO_VFS_COPY_FAILED;
      return RETRO_VFS_COPY_RUNNING;
   }
   if (h->done >= h->total || budget > 0)
   {
      int out_fd = h->out_fd;
      /* Native destinations start empty and preallocation extends
       * only to total. Trim early EOF or a kernel overshoot. SAF
       * providers need not truncate on open. Keep ownership on a
       * trim error so the failed-step cleanup closes the descriptor. */
      if ((h->done != h->total || vfs_cfr_untrusted
#if defined(ANDROID) && defined(HAVE_SAF)
               || path_is_saf(h->dst)
#endif
          ) && ftruncate(out_fd, (off_t)h->done) != 0)
         return RETRO_VFS_COPY_FAILED;
      h->out_fd = -1;
      if (close(out_fd) != 0)
         return RETRO_VFS_COPY_FAILED;
      return RETRO_VFS_COPY_DONE;
   }
   return RETRO_VFS_COPY_RUNNING;
}
#endif

struct retro_vfs_copy_handle *retro_vfs_copy_begin_impl(
      const char *src, const char *dst, unsigned flags)
{
   struct retro_vfs_copy_handle *h = NULL;
   size_t src_len, dst_len;
   int64_t src_size = 0;
   int     sflags, dflags = -1; /* Destination not queried yet. */
   bool    native   = true; /* both ends are plain paths */
   bool    kernel   = true; /* both ends have descriptors */

   if (!src || !*src || !dst || !*dst)
      return NULL;
#if defined(_WIN32)
   if (string_is_equal_case_insensitive(src, dst))
      return NULL;
#else
   if (string_is_equal(src, dst))
      return NULL;
#endif

#if defined(ANDROID) && defined(HAVE_SAF)
   if (path_is_saf(src) && path_is_saf(dst))
   {
      struct retro_vfs_saf_path_buffer split;
      if (!retro_vfs_path_buffer_saf(&split, src))
         return NULL;
      sflags = retro_vfs_copy_stat_saf(split.view.tree, split.view.path, &src_size,
            vfs_saf_shared_suffix(src, split.view.path, dst), &dflags);
      retro_vfs_path_buffer_free_saf(&split);
   }
   else
#endif
      sflags = retro_vfs_stat_full(src, &src_size, NULL);
   if (     !(sflags & RETRO_VFS_STAT_IS_VALID)
         ||  (sflags & RETRO_VFS_STAT_IS_DIRECTORY)
         ||  (sflags & RETRO_VFS_STAT_IS_CHARACTER_SPECIAL))
      return NULL;

   if (dflags == -1)
      dflags = retro_vfs_stat_full(dst, NULL, NULL);
   if (dflags & RETRO_VFS_STAT_IS_VALID)
   {
      if (dflags & RETRO_VFS_STAT_IS_DIRECTORY)
         return NULL;
      if (!(flags & RETRO_VFS_COPY_OVERWRITE))
         return NULL;
   }

   /* Own both paths for the lifetime of the copy. Reserve storage before
    * removing an existing destination or creating its parents. */
   src_len = strlen(src);
   dst_len = strlen(dst);
   if (src_len > SIZE_MAX - sizeof(*h) - 2
         || dst_len > SIZE_MAX - sizeof(*h) - 2 - src_len)
      return NULL;
   h = (struct retro_vfs_copy_handle*)malloc(
         sizeof(*h) + src_len + dst_len + 2);
   if (!h)
      return NULL;
   memset(h, 0, sizeof(*h));
#if defined(VFS_HAVE_COPY_FILE_RANGE)
   h->in_fd = h->out_fd = -1;
#endif
   h->src    = (char*)(h + 1);
   h->dst    = h->src + src_len + 1;
   memcpy(h->src, src, src_len + 1);
   memcpy(h->dst, dst, dst_len + 1);
   h->total  = src_size;
   h->status = RETRO_VFS_COPY_RUNNING;

   if (dflags & RETRO_VFS_STAT_IS_VALID)
   {
      /* cp -f semantics: a stale read-only dst must not defeat an
       * explicit overwrite, and a fresh inode is what the kernel
       * paths want anyway.  Windows refuses to delete a read-only
       * file, so clear the attribute and try once more. */
      if (retro_vfs_file_remove_impl(dst) != 0)
      {
         if (     !(dflags & RETRO_VFS_STAT_IS_READONLY)
               || retro_vfs_set_readonly_impl(dst, 0) != 0
               || retro_vfs_file_remove_impl(dst) != 0)
            goto fail_before_open;
      }
   }
   else
   {
      /* Parent directory of dst, if dst has one. */
      char *dst_dir = h->dst;
      size_t n = dst_len;
      while (n && dst_dir[n - 1] != '/' && dst_dir[n - 1] != '\\')
         n--;
      if (n > 1)
      {
         int mkdir_ret;
         bool parent_ok;
         n--;
         if (n >= PATH_MAX_LENGTH)
            goto fail_before_open;
         dst_dir[n] = '\0';
         mkdir_ret = vfs_copy_mkdir_parents(dst_dir);
#if defined(ANDROID) && defined(HAVE_SAF)
         /* SAF returns -2 only after confirming the directory MIME type. */
         if (mkdir_ret == -2 && path_is_saf(dst_dir))
            parent_ok = true;
         else
#endif
            /* Other backends can report "exists" for a regular file. */
            parent_ok = mkdir_ret != -1
                  && (retro_vfs_stat_full(dst_dir, NULL, NULL) & RETRO_VFS_STAT_IS_DIRECTORY);
         dst_dir[n] = dst[n];
         if (!parent_ok)
            goto fail_before_open;
      }
   }

#ifdef VFS_HAVE_MTP
   if (path_is_mtp(src))
      native = kernel = false;
#endif
   /* Fast paths only when both ends are native. */
#if defined(HAVE_SMBCLIENT)
   if (path_is_smb(src) || path_is_smb(dst))
      native = kernel = false;
#endif
#if defined(HAVE_NFSCLIENT)
   if (path_is_nfs(src) || path_is_nfs(dst))
      native = kernel = false;
#endif
#if defined(ANDROID) && defined(HAVE_SAF)
   /* SAF ends still reach the kernel path, through their provider's
    * descriptors; only the path-based fast paths are out */
   if (path_is_saf(src) || path_is_saf(dst))
      native = false;
#endif

#if defined(VFS_HAVE_CLONEFILE)
   /* APFS same-volume: a clone.  Constant time, no bytes move, and
    * the result is a complete independent file, so the copy is DONE
    * before the first step.  Any failure (other volume, HFS+, network)
    * just means we copy bytes like everyone else. */
   if (native && clonefile(src, dst, 0) == 0)
   {
      h->done   = h->total;
      h->status = RETRO_VFS_COPY_DONE;
      return h;
   }
#endif
#if defined(VFS_HAVE_COPY_FILE_RANGE)
   if (kernel)
   {
      int r = vfs_copy_open_linux(h);
      if (r < 0)
         goto fail;
      if (r == 1)
         return h;
      /* r == 0: could not even open natively; portable path. */
   }
#endif
   (void)native;
   (void)kernel;
   if (vfs_copy_open_portable(h) != 0)
      goto fail;
   return h;

fail_before_open:
   free(h);
   return NULL;

fail:
   vfs_copy_handle_free(h);
   retro_vfs_file_remove_impl(dst);
   return NULL;
}

int retro_vfs_copy_step_impl(struct retro_vfs_copy_handle *h,
      int64_t max_bytes, int64_t *bytes_done, int64_t *bytes_total)
{
   if (!h)
      return RETRO_VFS_COPY_FAILED;
   if (h->status == RETRO_VFS_COPY_RUNNING)
   {
      int64_t budget = max_bytes > 0 ? max_bytes : VFS_COPY_DEFAULT_STEP;
#if defined(VFS_HAVE_COPY_FILE_RANGE)
      if (h->in_fd >= 0)
         h->status = vfs_copy_step_linux(h, budget);
      else
#endif
         h->status = vfs_copy_step_portable(h, budget);
      if (h->status == RETRO_VFS_COPY_FAILED)
      {
         /* Release the ends now so the partial dst can go; the
          * handle itself lives until close(). */
#if defined(VFS_HAVE_COPY_FILE_RANGE)
         if (h->in_fd  >= 0) { close(h->in_fd);  h->in_fd  = -1; }
         if (h->out_fd >= 0) { close(h->out_fd); h->out_fd = -1; }
#endif
         if (h->in)  { retro_vfs_file_close_impl(h->in);  h->in  = NULL; }
         if (h->out) { retro_vfs_file_close_impl(h->out); h->out = NULL; }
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
      /* Cancelled: drop both ends first (a Win32 dst cannot be removed
       * while open), then the partial file. */
#if defined(VFS_HAVE_COPY_FILE_RANGE)
      if (h->in_fd  >= 0) { close(h->in_fd);  h->in_fd  = -1; }
      if (h->out_fd >= 0) { close(h->out_fd); h->out_fd = -1; }
#endif
      if (h->in)  { retro_vfs_file_close_impl(h->in);  h->in  = NULL; }
      if (h->out) { retro_vfs_file_close_impl(h->out); h->out = NULL; }
      retro_vfs_file_remove_impl(h->dst);
   }
   vfs_copy_handle_free(h);
   return status == RETRO_VFS_COPY_DONE ? 0 : -1;
}

#if defined(_WIN32) && (!defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME))
static HANDLE vfs_find_first_wide(libretro_vfs_implementation_dir *rdir,
      const char *path, WIN32_FIND_DATAW *entry)
{
   wchar_t *pattern = utf8_to_utf16_string_buf_or_alloc(path,
         rdir->scratch.pattern, sizeof(rdir->scratch.pattern) / sizeof(*pattern));
   HANDLE result;
   if (!pattern)
      return INVALID_HANDLE_VALUE;
   result = FindFirstFileW(pattern, entry);
   if (pattern != rdir->scratch.pattern)
      free(pattern);
   return result;
}
#endif

static libretro_vfs_implementation_dir *vfs_native_opendir(
      const char *name, bool include_hidden)
{
#if defined(_WIN32)
   char *path_buf;
   size_t _len;
#if defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
   char local_buf[MAX_PATH];
   char *path_local   = NULL;
#endif
#endif
   libretro_vfs_implementation_dir *rdir;
   size_t name_len;

   /* Reject NULL or empty string paths*/
   if (!name || (*name == 0))
      return NULL;

   /* Metadata fallbacks may need the directory long after the caller
    * reuses its buffer. Keep it with the handle, leaving room for the
    * Windows search suffix and terminator. */
   name_len = strlen(name);
   if (name_len > (size_t)-1 - sizeof(*rdir) - 3)
      return NULL;
   if (!(rdir = (libretro_vfs_implementation_dir*)
            calloc(1, sizeof(*rdir) + name_len + 3)))
      return NULL;
   rdir->orig_path = (char*)(rdir + 1);
   memcpy(rdir->orig_path, name, name_len + 1);

#ifdef VFS_HAVE_MTP
   if (path_is_mtp(name))
   {
      if ((rdir->mtp = vfs_mtp_opendir(name, include_hidden)))
         return rdir;
      free(rdir);
      return NULL;
   }
#endif
#ifdef HAVE_SMBCLIENT
   if (path_is_smb(name))
   {
      smb_dir_handle *dh = retro_vfs_opendir_smb(name, include_hidden);
      if (!dh)
      {
         free(rdir);
         return NULL;
      }
      rdir->smb_handle  = dh;
      rdir->smb_is_dir  = false;
      return rdir;
   }
#endif
#ifdef HAVE_NFSCLIENT
   rdir->nfs_handle = NULL;
   if (path_is_nfs(name))
   {
      nfs_dir_handle *dh = retro_vfs_opendir_nfs(name, include_hidden);
      if (!dh)
      {
         free(rdir);
         return NULL;
      }
      rdir->nfs_handle = dh;
      rdir->nfs_name   = "";
      rdir->nfs_is_dir = false;
      return rdir;
   }
#endif

#if defined(ANDROID) && defined(HAVE_SAF)
   rdir->saf_directory = NULL;

   if (path_is_saf(name))
   {
      struct retro_vfs_saf_path_buffer saf_buf;
      if (!retro_vfs_path_buffer_saf(&saf_buf, name))
      {
         free(rdir);
         return NULL;
      }
      rdir->saf_directory = retro_vfs_opendir_saf(saf_buf.view.tree,
            saf_buf.view.path, include_hidden);
      retro_vfs_path_buffer_free_saf(&saf_buf);
      if (rdir->saf_directory == NULL)
      {
         free(rdir);
         return NULL;
      }
      return rdir;
   }
#endif

#if defined(_WIN32)
   path_buf = rdir->orig_path;
   _len     = name_len;
   /* Non-NT platforms don't like extra slashes in the path */
   if (path_buf[_len - 1] != '\\')
      path_buf [_len++]    = '\\';

   path_buf[_len    ]      = '*';
   path_buf[_len + 1]      = '\0';
#if defined(LEGACY_WIN32_RUNTIME)
   if (win32_needs_local_encoding())
   {
      path_local           = utf8_to_local_string_buf_or_alloc(path_buf,
            local_buf, sizeof(local_buf));
      rdir->directory      = path_local ? FindFirstFileA(path_local, &rdir->entry.a) : INVALID_HANDLE_VALUE;
      if (path_local != local_buf)
         free(path_local);
   }
   else
   {
      rdir->directory = vfs_find_first_wide(rdir, path_buf, &rdir->entry.w);
   }
#elif defined(LEGACY_WIN32)
   path_local              = utf8_to_local_string_buf_or_alloc(path_buf,
         local_buf, sizeof(local_buf));
   rdir->directory         = path_local ? FindFirstFile(path_local, &rdir->entry) : INVALID_HANDLE_VALUE;
   if (path_local != local_buf)
      free(path_local);
#else
   rdir->directory = vfs_find_first_wide(rdir, path_buf, &rdir->entry);
#endif
   path_buf[name_len] = '\0';

#elif defined(VITA)
   rdir->directory       = sceIoDopen(name);
#elif defined(_3DS)
   rdir->directory       = opendir(name);
   rdir->entry           = NULL;
#elif defined(__PSL1GHT__) || defined(__PS3__)
   rdir->error           = sysFsOpendir(name, &rdir->directory);
#else
   rdir->directory       = opendir(name);
   rdir->entry           = NULL;
#endif

#ifdef _WIN32
#if defined(LEGACY_WIN32_RUNTIME)
   /* Same field, same offset in both arms of the union - but C wants
    * one of them named, so follow whichever the handle is using. */
   if (win32_needs_local_encoding())
   {
      if (include_hidden)
         rdir->entry.a.dwFileAttributes |= FILE_ATTRIBUTE_HIDDEN;
      else
         rdir->entry.a.dwFileAttributes &= ~FILE_ATTRIBUTE_HIDDEN;
   }
   else
   {
      if (include_hidden)
         rdir->entry.w.dwFileAttributes |= FILE_ATTRIBUTE_HIDDEN;
      else
         rdir->entry.w.dwFileAttributes &= ~FILE_ATTRIBUTE_HIDDEN;
   }
#else
   if (include_hidden)
      rdir->entry.dwFileAttributes |= FILE_ATTRIBUTE_HIDDEN;
   else
      rdir->entry.dwFileAttributes &= ~FILE_ATTRIBUTE_HIDDEN;
#endif
#else
   (void)include_hidden;
#endif

   if (rdir->directory && !dirent_check_err(rdir))
      return rdir;

   retro_vfs_closedir_impl(rdir);
   return NULL;
}

libretro_vfs_implementation_dir *retro_vfs_opendir_impl(
      const char *name, bool include_hidden)
{
   libretro_vfs_implementation_dir *d = vfs_native_opendir(name, include_hidden);
#ifdef HAVE_ASSET_MOUNTS
   char *children = file_archive_child_names(name, include_hidden);
   if (children && !d)
   {
      d = (libretro_vfs_implementation_dir*)calloc(1, sizeof(*d));
      if (!d)
      {
         free(children);
         return NULL;
      }
      d->virtual_only = true;
   }
   if (d)
      d->children = children;
#endif
   return d;
}

static bool vfs_native_readdir(libretro_vfs_implementation_dir *rdir)
{
#ifdef VFS_HAVE_MTP
   if (rdir->mtp)
   {
      if (vfs_mtp_next(rdir->mtp))
         return true;
      rdir->read_error = vfs_mtp_dir_error(rdir->mtp);
      return false;
   }
#endif
#ifdef HAVE_SMBCLIENT
   if (rdir->smb_handle)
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
   /* If we opened an SMB path but failed, do not fall through to native readdir */
   if (path_is_smb(rdir->orig_path))
      return false;
#endif
#ifdef HAVE_NFSCLIENT
   if (rdir->nfs_handle)
   {
      struct nfs_dirent *de = retro_vfs_readdir_nfs(rdir->nfs_handle);
      if (!de)
      {
         rdir->read_error = rdir->nfs_handle->error;
         return false;
      }
      rdir->nfs_name   = de->name;
      rdir->nfs_is_dir = (de->type == RETRO_NFS_DIRENT_DIR);
      return true;
   }
   if (path_is_nfs(rdir->orig_path))
      return false;
#endif
#if defined(ANDROID) && defined(HAVE_SAF)
   if (rdir->saf_directory != NULL)
   {
      if (retro_vfs_readdir_saf(rdir->saf_directory))
         return true;
      rdir->read_error = rdir->saf_directory->error;
      return false;
   }
#endif

#if defined(_WIN32)
   if (rdir->next)
   {
      BOOL found;
#if defined(LEGACY_WIN32_RUNTIME)
      if (win32_needs_local_encoding())
         found = FindNextFileA(rdir->directory, &rdir->entry.a);
      else
         found = FindNextFileW(rdir->directory, &rdir->entry.w);
#elif defined(LEGACY_WIN32)
      found = FindNextFile(rdir->directory, &rdir->entry);
#else
      found = FindNextFileW(rdir->directory, &rdir->entry);
#endif
      if (!found && GetLastError() != ERROR_NO_MORE_FILES)
         rdir->read_error = true;
      return (found != 0);
   }

   rdir->next = true;
   return (rdir->directory != INVALID_HANDLE_VALUE);
#elif defined(VITA)
   {
      int ret = sceIoDread(rdir->directory, &rdir->entry);
      if (ret < 0)
         rdir->read_error = true;
      return (ret > 0);
   }
#elif defined(__PSL1GHT__) || defined(__PS3__)
   uint64_t nread;
   rdir->error = sysFsReaddir(rdir->directory, &rdir->entry, &nread);
   if (rdir->error)
   {
      rdir->read_error = true;
      return false;
   }
   return (nread != 0);
#elif defined(PS2) || defined(PSP) || defined(ORBIS) || defined(DJGPP)
   /* not known to leave errno alone at the end of a folder */
   return ((rdir->entry = readdir(rdir->directory)) != NULL);
#else
   errno = 0;
   if ((rdir->entry = readdir(rdir->directory)))
      return true;
#if defined(_3DS) || defined(SWITCH) || defined(GEKKO) || defined(WIIU)
   /* some libsysbase builds leave dirnext's ENOENT at the end */
   if (errno == ENOENT)
      return false;
#endif
   if (errno)
      rdir->read_error = true;
   return false;
#endif
}

bool retro_vfs_dirent_error_impl(libretro_vfs_implementation_dir *rdir)
{
   return rdir && rdir->read_error;
}

#if defined(_WIN32)
#if defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
/* Which codepages actually need converting is a question for
 * encodings/, so ask it there rather than restate it here; on targets
 * where the answer is "none" this allocates nothing. */
static const char *vfs_win32_name_local(
      libretro_vfs_implementation_dir *rdir, const char *src)
{
   if (!local_to_utf8_string(src, rdir->scratch.name_utf8,
            sizeof(rdir->scratch.name_utf8)))
      return NULL;
   return rdir->scratch.name_utf8;
}
#endif

#if !defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
/* The scratch buffer fits three UTF-8 bytes per filename code unit and a NUL. */
static const char *vfs_win32_name_utf16(
      libretro_vfs_implementation_dir *rdir, const wchar_t *src)
{
   size_t out_len = 0;
   size_t in_len  = 0;

   while (src[in_len])
      in_len++;

   if (utf16_conv_utf8((uint8_t*)rdir->scratch.name_utf8, &out_len,
            (const uint16_t*)src, in_len))
   {
      rdir->scratch.name_utf8[out_len] = '\0';
      return rdir->scratch.name_utf8;
   }

   /* Let Windows substitute for unpaired surrogates in NTFS names.
    * Retain the local code page fallback for older Windows versions. */
   if (!WideCharToMultiByte(CP_UTF8, 0, src, -1, rdir->scratch.name_utf8,
            sizeof(rdir->scratch.name_utf8), NULL, NULL)
         && !WideCharToMultiByte(CP_ACP, 0, src, -1, rdir->scratch.name_utf8,
            sizeof(rdir->scratch.name_utf8), NULL, NULL))
      return NULL;
   return rdir->scratch.name_utf8;
}
#endif
#endif

#ifdef HAVE_ASSET_MOUNTS
/* Native entries are returned first. Remember possible overrides without
 * allocating a second directory listing. Collisions and ambiguous names
 * still go through the filesystem, which decides case and alias matches. */
static uint64_t vfs_native_name_bit(const char *name)
{
   const unsigned char *p = (const unsigned char*)name;
   unsigned hash = 0;
   if (!p || !*p)
      return UINT64_MAX;
   while (*p)
   {
      unsigned c = *p++;
      if (c >= 128)
         return UINT64_MAX;
      hash = hash * 33 + (c | 32);
   }
   if (p[-1] == '.' || p[-1] == ' ')
      return UINT64_MAX;
   return (uint64_t)1 << (hash & 63);
}
#endif

bool retro_vfs_readdir_impl(libretro_vfs_implementation_dir *rdir)
{
#ifdef HAVE_ASSET_MOUNTS
   if (rdir->children)
   {
      if (!rdir->virtual_only && !rdir->child && vfs_native_readdir(rdir))
      {
         if (rdir->native_names != UINT64_MAX)
         {
            const char *name;
#if defined(_WIN32)
#if defined(LEGACY_WIN32_RUNTIME) || defined(LEGACY_WIN32)
            /* Keep the native check for codepage-dependent aliases. */
            rdir->native_names = UINT64_MAX;
#else
            /* The short name can also resolve to this loose entry. */
            if (*rdir->entry.cAlternateFileName)
               rdir->native_names |= vfs_native_name_bit(vfs_win32_name_utf16(
                        rdir, rdir->entry.cAlternateFileName));
#endif
#endif
            name = retro_vfs_dirent_get_name_impl(rdir);
            if (!name || (strcmp(name, ".") && strcmp(name, "..")))
               rdir->native_names |= vfs_native_name_bit(name);
         }
         return true;
      }
      while (true)
      {
         char path[PATH_MAX_LENGTH];
         const char *entry = rdir->child
               ? rdir->child + strlen(rdir->child) + 1 : rdir->children;
         const char *name;
         if (!*entry)
            break;
         name = rdir->child = entry + 1;
         if (rdir->virtual_only || !rdir->native_names
               || (rdir->native_names != UINT64_MAX
                  && !(rdir->native_names & vfs_native_name_bit(name))))
            return true;
         fill_pathname_join_special(path, rdir->orig_path, name, sizeof(path));
         if (!retro_vfs_stat_full(path, NULL, NULL))
            return true;
      }
      return false;
   }
#endif
   return vfs_native_readdir(rdir);
}

const char *retro_vfs_dirent_get_name_impl(libretro_vfs_implementation_dir *rdir)
{
#ifdef HAVE_ASSET_MOUNTS
   if (rdir && rdir->child)
      return rdir->child;
#endif
#ifdef VFS_HAVE_MTP
   if (rdir->mtp)
      return vfs_mtp_name(rdir->mtp);
#endif
#ifdef HAVE_SMBCLIENT
   if (rdir->smb_handle)
      /* Borrowed from the directory handle until its next readdir/close. */
      return rdir->smb_handle->entry_valid ? rdir->smb_handle->ent.name : NULL;
#endif
#ifdef HAVE_NFSCLIENT
   if (rdir->nfs_handle)
      return rdir->nfs_name;
#endif
#if defined(ANDROID) && defined(HAVE_SAF)
   if (rdir->saf_directory != NULL)
      return retro_vfs_dirent_get_name_saf(rdir->saf_directory);
   else
#endif
   {
#if defined(_WIN32)
#if defined(LEGACY_WIN32_RUNTIME)
      if (win32_needs_local_encoding())
         return vfs_win32_name_local(rdir, rdir->entry.a.cFileName);
      return vfs_win32_name_utf16(rdir, rdir->entry.w.cFileName);
#elif defined(LEGACY_WIN32)
      return vfs_win32_name_local(rdir, rdir->entry.cFileName);
#else
      return vfs_win32_name_utf16(rdir, rdir->entry.cFileName);
#endif
#elif defined(VITA) || defined(__PSL1GHT__) || defined(__PS3__)
      return rdir->entry.d_name;
#else
      if (!rdir || !rdir->entry)
         return NULL;
      return rdir->entry->d_name;
#endif
   }
}

#ifdef VFS_NEED_DIRENT_PATH
/* Borrowed until the next path lookup on this directory or closedir.
 * Rebuild the name each time, since readdir may reuse its entry. */
static char *vfs_dirent_path(libretro_vfs_implementation_dir *rdir,
      const char *name)
{
   size_t dir_len, name_len, need;
   if (!name || !rdir->orig_path)
      return NULL;
   dir_len = strlen(rdir->orig_path);
   name_len = strlen(name);
   if (dir_len >= PATH_MAX_LENGTH || name_len >= PATH_MAX_LENGTH)
      return NULL;
   need = dir_len + name_len + 2;
   if (need > PATH_MAX_LENGTH)
      need = PATH_MAX_LENGTH;
   if (need > rdir->entry_path_capacity)
   {
      size_t capacity = rdir->entry_path_capacity ? rdir->entry_path_capacity : 64;
      char *path;
      while (capacity < need && capacity < PATH_MAX_LENGTH)
         capacity = capacity > PATH_MAX_LENGTH / 2 ? PATH_MAX_LENGTH : capacity * 2;
      path = (char*)realloc(rdir->entry_path, capacity);
      if (!path)
         return NULL;
      rdir->entry_path = path;
      rdir->entry_path_capacity = capacity;
   }
   if (fill_pathname_join_special(rdir->entry_path, rdir->orig_path,
            name, rdir->entry_path_capacity) >= rdir->entry_path_capacity)
      return NULL;
   return rdir->entry_path;
}
#endif

#if !defined(_WIN32) && !defined(VITA) && !defined(__PSL1GHT__) && !defined(__PS3__)
/* Split out of retro_vfs_dirent_is_dir_impl() so that the d_type test
 * there does not carry this one's frame. Filesystems that populate
 * d_type - ext4, APFS, NTFS - answer from the dirent alone and never
 * reach this. Follow links relative to the open directory when possible,
 * even if its original path has since been renamed. */
static VFS_NOINLINE bool retro_vfs_dirent_is_dir_stat(
      libretro_vfs_implementation_dir *rdir)
{
   struct stat buf;
#ifdef VFS_HAVE_FSTATAT
   const struct dirent *entry = (const struct dirent*)rdir->entry;
   return entry && fstatat(dirfd(rdir->directory), entry->d_name, &buf, 0) == 0
         && S_ISDIR(buf.st_mode);
#else
   const char *path = vfs_dirent_path(rdir, retro_vfs_dirent_get_name_impl(rdir));
   return path && stat(path, &buf) == 0 && S_ISDIR(buf.st_mode);
#endif
}
#endif

bool retro_vfs_dirent_is_dir_impl(libretro_vfs_implementation_dir *rdir)
{
#ifdef HAVE_ASSET_MOUNTS
   if (rdir && rdir->child)
      return rdir->child[-1] == 2;
#endif
#ifdef VFS_HAVE_MTP
   if (rdir->mtp)
      return vfs_mtp_is_dir(rdir->mtp);
#endif
#ifdef HAVE_SMBCLIENT
   if (rdir->smb_handle)
      return rdir->smb_is_dir;
#endif
#ifdef HAVE_NFSCLIENT
   if (rdir->nfs_handle)
      return rdir->nfs_is_dir;
#endif
#if defined(ANDROID) && defined(HAVE_SAF)
   if (rdir->saf_directory != NULL)
      return retro_vfs_dirent_is_dir_saf(rdir->saf_directory);
   else
#endif
   {
#if defined(_WIN32)
      const WIN32_FIND_DATA *entry = (const WIN32_FIND_DATA*)&rdir->entry;
      return entry->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
#elif defined(VITA)
      const SceIoDirent *entry     = (const SceIoDirent*)&rdir->entry;
      return SCE_S_ISDIR(entry->d_stat.st_mode);
#elif defined(__PSL1GHT__) || defined(__PS3__)
      sysFSDirent *entry          = (sysFSDirent*)&rdir->entry;
      return (entry->d_type == FS_TYPE_DIR);
#else
#if defined(DT_DIR)
      const struct dirent *entry = (const struct dirent*)rdir->entry;
      if (entry->d_type == DT_DIR)
         return true;
      /* This can happen on certain file systems. */
      if (!(entry->d_type == DT_UNKNOWN || entry->d_type == DT_LNK))
         return false;
#endif
      /* dirent struct doesn't have d_type, do it the slow way ... */
      return retro_vfs_dirent_is_dir_stat(rdir);
#endif
   }
}

#if defined(_WIN32) && !defined(_XBOX)
#ifndef FILE_ATTRIBUTE_REPARSE_POINT
#define FILE_ATTRIBUTE_REPARSE_POINT 0x00000400
#endif
/* A symbolic link's and a junction's reparse tags. Other reparse
 * points (a cloud file's placeholder, a deduplicated file) are the
 * file or folder itself. */
#define VFS_REPARSE_TAG_SYMLINK     0xA000000CUL
#define VFS_REPARSE_TAG_MOUNT_POINT 0xA0000003UL
#define VFS_FIND_DATA_IS_LINK(fd) \
   (   ((fd)->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) \
    && (   (unsigned long)(fd)->dwReserved0 == VFS_REPARSE_TAG_SYMLINK \
        || (unsigned long)(fd)->dwReserved0 == VFS_REPARSE_TAG_MOUNT_POINT))
#endif

#if !defined(_WIN32) && !defined(VITA) && !defined(__PSL1GHT__) \
      && !defined(__PS3__) && !defined(VFS_HAVE_FSTATAT) \
      && defined(VFS_HAVE_POSIX_METADATA)
/* lstat on the joined path, where there is no fstatat; the path is on
 * the heap to keep within the 2 KiB thread-stack budget. One that
 * cannot be asked is not a folder to walk into. */
static VFS_NOINLINE bool retro_vfs_dirent_is_link_slow(
      libretro_vfs_implementation_dir *rdir)
{
   struct stat st;
   const struct dirent *entry = (const struct dirent*)rdir->entry;
   const char *path = vfs_dirent_path(rdir, entry->d_name);
   return !path || lstat(path, &st) != 0 || S_ISLNK(st.st_mode);
}
#endif

/* Whether the current entry is a link of its own (a symbolic link, or
 * on Windows a symbolic link or junction), which a walk that must stay
 * in its tree does not descend into. dirent_is_dir follows links. */
bool retro_vfs_dirent_is_link_impl(libretro_vfs_implementation_dir *rdir)
{
   if (!rdir)
      return false;
#ifdef VFS_HAVE_MTP
   if (rdir->mtp)
      return false;
#endif
#ifdef HAVE_SMBCLIENT
   if (rdir->smb_handle)
      return false;
#endif
#ifdef HAVE_NFSCLIENT
   if (rdir->nfs_handle)
      return false;
#endif
#if defined(ANDROID) && defined(HAVE_SAF)
   if (rdir->saf_directory != NULL)
      return false;
#endif
#if defined(_WIN32) && !defined(_XBOX)
#if defined(LEGACY_WIN32_RUNTIME)
   if (win32_needs_local_encoding())
      return VFS_FIND_DATA_IS_LINK(&rdir->entry.a);
   return VFS_FIND_DATA_IS_LINK(&rdir->entry.w);
#else
   return VFS_FIND_DATA_IS_LINK(&rdir->entry);
#endif
#elif defined(_WIN32) || defined(VITA) || defined(__PSL1GHT__) || defined(__PS3__)
   return false;
#else
   {
      const struct dirent *entry = (const struct dirent*)rdir->entry;
      if (!entry)
         return false;
#if defined(DT_DIR) && defined(DT_LNK)
      if (entry->d_type == DT_LNK)
         return true;
      if (entry->d_type != DT_UNKNOWN)
         return false;
#endif
#if defined(VFS_HAVE_FSTATAT)
      {
         struct stat st;
         /* one that cannot be asked is not a folder to walk into */
         if (fstatat(dirfd(rdir->directory), entry->d_name, &st,
                  AT_SYMLINK_NOFOLLOW) < 0)
            return true;
         return S_ISLNK(st.st_mode) != 0;
      }
#elif defined(VFS_HAVE_POSIX_METADATA)
      return retro_vfs_dirent_is_link_slow(rdir);
#else
      return false;
#endif
   }
#endif
}

/* Whether @path names a link of its own, as dirent_is_link says of an
 * entry. */
#if defined(_WIN32) && !defined(_XBOX)
static int vfs_win32_path_link_status(HANDLE h, bool link)
{
   DWORD err;
   if (h != INVALID_HANDLE_VALUE)
   {
      FindClose(h);
      return link ? 1 : 0;
   }
   err = GetLastError();
   return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
      ? 0 : -1;
}
#endif

int retro_vfs_path_link_status_impl(const char *path)
{
   if (!path || !*path)
      return -1;
#if defined(ANDROID) && defined(HAVE_SAF)
   if (path_is_saf(path))
      return 0;
#endif
#if defined(_WIN32) && !defined(_XBOX)
   {
      int status = -1;
#if defined(LEGACY_WIN32_RUNTIME)
      if (win32_needs_local_encoding())
      {
         WIN32_FIND_DATAA fd;
         char local_buf[MAX_PATH];
         char *path_local = utf8_to_local_string_buf_or_alloc(path,
               local_buf, sizeof(local_buf));
         if (path_local)
         {
            HANDLE h = FindFirstFileA(path_local, &fd);
            status = vfs_win32_path_link_status(h,
                  h != INVALID_HANDLE_VALUE && VFS_FIND_DATA_IS_LINK(&fd));
            if (path_local != local_buf)
               free(path_local);
         }
      }
      else
      {
         WIN32_FIND_DATAW fd;
         wchar_t path_buf[VFS_WIDE_STACK];
         wchar_t *path_wide = utf8_to_utf16_string_buf_or_alloc(path, path_buf, VFS_WIDE_STACK);
         if (path_wide)
         {
            HANDLE h = FindFirstFileW(path_wide, &fd);
            status = vfs_win32_path_link_status(h,
                  h != INVALID_HANDLE_VALUE && VFS_FIND_DATA_IS_LINK(&fd));
            vfs_wide_free(path_wide, path_buf);
         }
      }
#elif defined(LEGACY_WIN32)
      {
         WIN32_FIND_DATA fd;
         char local_buf[MAX_PATH];
         char *path_local = utf8_to_local_string_buf_or_alloc(path,
               local_buf, sizeof(local_buf));
         if (path_local)
         {
            HANDLE h = FindFirstFile(path_local, &fd);
            status = vfs_win32_path_link_status(h,
                  h != INVALID_HANDLE_VALUE && VFS_FIND_DATA_IS_LINK(&fd));
            if (path_local != local_buf)
               free(path_local);
         }
      }
#else
      {
         WIN32_FIND_DATAW fd;
         wchar_t path_buf[VFS_WIDE_STACK];
         wchar_t *path_wide = utf8_to_utf16_string_buf_or_alloc(path, path_buf, VFS_WIDE_STACK);
         if (path_wide)
         {
            HANDLE h = FindFirstFileW(path_wide, &fd);
            status = vfs_win32_path_link_status(h,
                  h != INVALID_HANDLE_VALUE && VFS_FIND_DATA_IS_LINK(&fd));
            vfs_wide_free(path_wide, path_buf);
         }
      }
#endif
      return status;
   }
#elif defined(VFS_HAVE_POSIX_METADATA)
   {
      struct stat st;
      if (lstat(path, &st) == 0)
         return S_ISLNK(st.st_mode) ? 1 : 0;
      return errno == ENOENT ? 0 : -1;
   }
#else
   return 0;
#endif
}

bool retro_vfs_path_is_link_impl(const char *path)
{
   return retro_vfs_path_link_status_impl(path) == 1;
}

/* The join-and-stat fallback: one full-path stat per entry, which is
 * exactly what a caller without dirent_stat would do itself.  Split out
 * so the fast paths do not carry its frame, and the joined path is on
 * the heap to keep this one within the 2 KiB thread-stack budget.  Only
 * compiled where some branch of dirent_stat reaches it. */
#ifdef VFS_NEED_DIRENT_PATH
static VFS_NOINLINE int retro_vfs_dirent_stat_slow(
      libretro_vfs_implementation_dir *rdir, int64_t *size, int64_t *mtime)
{
   const char *path = vfs_dirent_path(rdir, retro_vfs_dirent_get_name_impl(rdir));
   return path ? retro_vfs_stat_full(path, size, mtime) : 0;
}
#endif

int retro_vfs_dirent_stat_impl(libretro_vfs_implementation_dir *rdir,
      int64_t *size, int64_t *mtime)
{
#ifdef HAVE_ASSET_MOUNTS
   if (rdir && rdir->child)
      return 0;
#endif
   if (!rdir)
      return 0;
#ifdef VFS_HAVE_MTP
   if (rdir->mtp)
      return 0;
#endif
#ifdef HAVE_SMBCLIENT
   if (rdir->smb_handle)
      return retro_vfs_dirent_stat_smb(rdir->smb_handle, size, mtime);
#endif
#ifdef HAVE_NFSCLIENT
   if (rdir->nfs_handle)
      return retro_vfs_dirent_stat_nfs(rdir->nfs_handle, rdir->orig_path,
            size, mtime);
#endif
#if defined(ANDROID) && defined(HAVE_SAF)
   if (rdir->saf_directory != NULL)
      return retro_vfs_dirent_stat_slow(rdir, size, mtime);
   else
#endif
   {
#if defined(_WIN32)
      /* Everything is already in the find data; no I/O at all. */
      const WIN32_FIND_DATA *entry = (const WIN32_FIND_DATA*)&rdir->entry;
      int ret = RETRO_VFS_STAT_IS_VALID;
      if (size)
         *size = (int64_t)(((uint64_t)entry->nFileSizeHigh << 32)
               | (uint64_t)entry->nFileSizeLow);
      if (mtime)
         *mtime = vfs_filetime_to_unix(&entry->ftLastWriteTime);
      if (entry->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
         ret |= RETRO_VFS_STAT_IS_DIRECTORY;
      if (entry->dwFileAttributes & FILE_ATTRIBUTE_READONLY)
         ret |= RETRO_VFS_STAT_IS_READONLY;
      return ret;
#elif defined(VITA)
      const SceIoDirent *entry     = (const SceIoDirent*)&rdir->entry;
      int ret = RETRO_VFS_STAT_IS_VALID;
      if (size)
         *size = (int64_t)entry->d_stat.st_size;
      if (mtime)
      {
         time_t t = 0;
         sceRtcGetTime_t(&entry->d_stat.st_mtime, &t);
         *mtime = (int64_t)t;
      }
      if (SCE_S_ISDIR(entry->d_stat.st_mode))
         ret |= RETRO_VFS_STAT_IS_DIRECTORY;
      if (!(entry->d_stat.st_mode & SCE_S_IWUSR))
         ret |= RETRO_VFS_STAT_IS_READONLY;
      return ret;
#elif defined(VFS_HAVE_FSTATAT)
      /* fstatat on the open directory: no path join, no lookup from
       * the root, one inode read. */
      const struct dirent *entry = (const struct dirent*)rdir->entry;
      struct stat st;
      int ret = RETRO_VFS_STAT_IS_VALID;
      if (!entry || fstatat(dirfd(rdir->directory), entry->d_name, &st, 0) < 0)
         return 0;
      if (size)
         *size = (int64_t)st.st_size;
      if (mtime)
         *mtime = (int64_t)st.st_mtime;
      if (S_ISDIR(st.st_mode))
         ret |= RETRO_VFS_STAT_IS_DIRECTORY;
      if (S_ISCHR(st.st_mode))
         ret |= RETRO_VFS_STAT_IS_CHARACTER_SPECIAL;
      if (!(st.st_mode & S_IWUSR))
         ret |= RETRO_VFS_STAT_IS_READONLY;
      return ret;
#else
      return retro_vfs_dirent_stat_slow(rdir, size, mtime);
#endif
   }
}

int retro_vfs_closedir_impl(libretro_vfs_implementation_dir *rdir)
{
   int ret = 0;
#ifdef HAVE_ASSET_MOUNTS
   if (rdir && rdir->children)
   {
      free(rdir->children);
      if (rdir->virtual_only)
      {
         free(rdir);
         return 0;
      }
   }
#endif

   if (!rdir)
      return -1;

#ifdef VFS_HAVE_MTP
   if (rdir->mtp)
   {
      vfs_mtp_closedir(rdir->mtp);
      free(rdir);
      return 0;
   }
#endif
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

#if defined(ANDROID) && defined(HAVE_SAF)
   if (rdir->saf_directory != NULL)
      ret = retro_vfs_closedir_saf(rdir->saf_directory);
   else
#endif
   {
#if defined(_WIN32)
      if (rdir->directory != INVALID_HANDLE_VALUE)
         FindClose(rdir->directory);
#elif defined(VITA)
      sceIoDclose(rdir->directory);
#elif defined(__PSL1GHT__) || defined(__PS3__)
      rdir->error = sysFsClosedir(rdir->directory);
#else
      if (rdir->directory)
         closedir(rdir->directory);
#endif
   }

#ifdef VFS_NEED_DIRENT_PATH
   free(rdir->entry_path);
#endif
   free(rdir);
   return ret;
}
