/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (file_stream.c).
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
#include <stdarg.h>
#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <encodings/utf.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#ifdef _MSC_VER
#include <compat/msvc.h>
#endif
#include <compat/strl.h>
#include <string/stdstring.h>

#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#define VFS_FRONTEND
#include <vfs/vfs_implementation.h>
#include <string/rstrtod.h>
#ifdef HAVE_ZIP_ASSETS
#include <file/archive_mount.h>
#endif

#if defined(VFS_DESCRIPTOR_READ_ALIGN)
#include <malloc.h>
#endif

#define VFS_ERROR_RETURN_VALUE -1

/* Size of the per-handle sequential lookahead buffer filled by
 * gets/getc/getline.  Large enough that the
 * per-call cost of crossing the VFS interface (which for a core
 * running under a frontend-supplied VFS is an indirect call across
 * the libretro ABI) amortizes to nothing, small enough to be an
 * acceptable lazy per-handle heap cost on memory-constrained
 * platforms.  Handles that never touch gets/getc never allocate it.
 * Overridable for platforms that want a different trade-off. */
#ifndef FILESTREAM_RBUF_LEN
#define FILESTREAM_RBUF_LEN 16384
#endif

/* Allocation seam for that buffer: a refused allocation is one of the
 * two ways filestream_rbuf_fill() gives up and nothing else can reach
 * it, so samples/file/vfs/filestream_rbuf_fault_test overrides this
 * from its Makefile.  Undefined everywhere else, RetroArch included,
 * it is malloc() and no symbol or branch is added.  #undef'd after its
 * only use below so it cannot leak through a unity build. */
#ifndef FILESTREAM_RBUF_MALLOC
#define FILESTREAM_RBUF_MALLOC(len) malloc(len)
#endif

/* Largest single read filestream_read_file() will ask for.  Every
 * backend it can reach expresses a count in something at least this
 * wide - the narrowest is Windows' _read(), an unsigned int returning
 * int - so a request of this size can be satisfied in full and a
 * short return means what it says rather than "too big to ask for".
 * Whole-file reads above it just take another turn of the loop. */
#ifndef FILESTREAM_BULK_READ_MAX
#define FILESTREAM_BULK_READ_MAX ((int64_t)64 * 1024 * 1024)
#endif

/* Largest whole-file read filestream_read_file() will attempt.
 *
 * Relying on malloc() to refuse an absurd request is not enough: a
 * directory opens like a file on Linux through both fopen() and
 * open(), and seeking to its end reports INT64_MAX, so a caller that
 * hands this function a path that turns out to be a directory asks
 * the allocator for 8 EiB.  Ordinarily that just fails and the call
 * returns an error, but under AddressSanitizer an allocation past its
 * ceiling is fatal - the process aborts rather than returning NULL,
 * so every sanitizer build inherits a crash from a path that merely
 * needed to fail.
 *
 * A ceiling refuses it without a syscall, and refuses any other
 * backend that reports a size which cannot be one.  The value is far
 * above anything read whole - the largest are ROMs and disc images,
 * and a machine able to hold one of these in a single heap buffer is
 * not what this function is sized for - and far below the sanitizer
 * threshold, so the failure is a clean one.  On 32-bit hosts the
 * address space binds first and this never applies. */
#ifndef FILESTREAM_READ_FILE_MAX
#define FILESTREAM_READ_FILE_MAX ((uint64_t)64 * 1024 * 1024 * 1024)
#endif

struct RFILE
{
   struct retro_vfs_file_handle *hfile;
   bool err_flag;
   /* Opened for reading with RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS:
    * the open asked for the file mapped, so a v7 frontend's mapping of
    * it is what filestream_get_mapped_ptr() hands over */
   bool map_hint;
   /* Set once filestream_rbuf_fill() has seen this handle's tell()
    * fail, so it stops asking: unlatched, the fallback pays a failed
    * tell() per byte on top of the one-byte read, which is more work
    * than the unbuffered code the lookahead replaced.
    *
    * Not set for the other way fill() gives up, a failed allocation.
    * That one is usually a moment rather than a property, and it is
    * likeliest on the memory-constrained targets the lookahead exists
    * for; fill() steps the request down instead.
    *
    * Cleared by a successful seek because tell() fails for two
    * unrelated reasons.  A backend with no tell callback - pipe,
    * FIFO, socket - cannot be seeked either, so its latch never
    * clears.  But retro_vfs_fp_tell64() falls through to ftell()
    * where none of RETRO_VFS_HAVE_FSEEKI64 / RETRO_VFS_HAVE_FPOS64 /
    * HAVE_64BIT_OFFSETS is set, and that fails past LONG_MAX; there
    * the failure is a property of where the handle is, and seeking
    * back fixes it.  Clearing wrongly costs one failed tell() per
    * seek, since the latch re-arms on the first failure and not per
    * byte; never clearing costs per-byte reads without bound. */
   bool rbuf_no_tell;
   /* A zero read ended the current span. Reset on every new fill. */
   bool rbuf_at_end;
   bool scan_growth_failed;
   /* Sequential read lookahead. Only gets/getc/getline/scanf
    * trigger a fill; every other operation on the handle either
    * serves from it (read, tell) or discards it (seek, write,
    * truncate, flush) so the logical stream position stays exact.
    *
    * Invariants while rbuf_len != 0:
    *   - rbuf_pos <= rbuf_len
    *   - the underlying handle sits at rbuf_file_off + rbuf_len
    *   - the logical position is   rbuf_file_off + rbuf_pos
    * rbuf_len == 0 means inactive: the underlying position is the
    * logical position, as before this buffer existed.
    *
    * Note that code holding the raw handle from
    * filestream_get_vfs_handle() bypasses this layer; the in-tree
    * callers of that function (cdrom, disc tasks) never mix it with
    * gets/getc on the same RFILE, and out-of-tree code that does
    * was already bypassing RFILE state (err_flag) anyway. */
   uint8_t *rbuf;
   size_t rbuf_cap;
   size_t rbuf_len;
   size_t rbuf_pos;
   int64_t rbuf_file_off;
   /* Scratch shared by formatted reads and writes */
   char *pbuf;
   size_t pbuf_cap;
   /* C89 7.9.5.3: on an update stream, output followed by input (or
    * input followed by output, short of EOF) requires an intervening
    * file positioning or flush call.  Backends over stdio really do
    * misbehave without it - reads after writes return stale bytes.
    * Track the last data direction and interpose a no-op seek on
    * transitions, at this layer so every VFS backend is covered. */
   signed char last_io;
};

#define FILESTREAM_LAST_IO_NONE  0
#define FILESTREAM_LAST_IO_READ  1
#define FILESTREAM_LAST_IO_WRITE 2

static int64_t filestream_raw_read(RFILE *stream, void *s, int64_t len);
static int64_t filestream_raw_seek(RFILE *stream,
      int64_t offset, int seek_position);
static int64_t filestream_raw_tell(RFILE *stream);
static INLINE bool filestream_rbuf_discard(RFILE *stream, bool writing);

static retro_vfs_get_path_t filestream_get_path_cb = NULL;
static retro_vfs_open_t filestream_open_cb         = NULL;
static retro_vfs_close_t filestream_close_cb       = NULL;
static retro_vfs_size_t filestream_size_cb         = NULL;
static retro_vfs_truncate_t filestream_truncate_cb = NULL;
static retro_vfs_tell_t filestream_tell_cb         = NULL;
static retro_vfs_seek_t filestream_seek_cb         = NULL;
static retro_vfs_read_t filestream_read_cb         = NULL;
static retro_vfs_write_t filestream_write_cb       = NULL;
static retro_vfs_flush_t filestream_flush_cb       = NULL;
static retro_vfs_remove_t filestream_remove_cb     = NULL;
static retro_vfs_rename_t filestream_rename_cb     = NULL;
/* VFS API v5.  NULL when a frontend older than v5 (or one that left
 * the members unset) owns the files: the local _impl must not run
 * behind its back, so the begin/poll/close wrappers report failure. */
static retro_vfs_copy_begin_t filestream_copy_begin_cb = NULL;
static retro_vfs_copy_step_t  filestream_copy_step_cb  = NULL;
static retro_vfs_copy_close_t filestream_copy_close_cb = NULL;
static retro_vfs_read_at_t  filestream_read_at_cb  = NULL;
static retro_vfs_write_at_t filestream_write_at_cb = NULL;
/* VFS API v7. NULL where a frontend before it owns the files: each
 * wrapper then answers "can't be told" rather than run the local _impl
 * behind the frontend's back. */
static filestream_mapped_ptr_cb_t filestream_mapped_ptr_cb;
static retro_vfs_view_t           filestream_view_cb           = NULL;
static retro_vfs_map_t            filestream_map_cb            = NULL;
static retro_vfs_identity_t       filestream_identity_cb       = NULL;
static retro_vfs_stat_identity_t  filestream_stat_identity_cb  = NULL;
static retro_vfs_volume_t         filestream_volume_cb         = NULL;
static retro_vfs_stat_volume_t    filestream_stat_volume_cb    = NULL;
static retro_vfs_verity_measure_t filestream_verity_measure_cb = NULL;
static retro_vfs_verity_enable_t  filestream_verity_enable_cb  = NULL;
static bool filestream_copy_unavailable                = false;

/* VFS Initialization */

void filestream_vfs_init(const struct retro_vfs_interface_info* vfs_info)
{
   const struct retro_vfs_interface *
      vfs_iface           = vfs_info->iface;

   filestream_get_path_cb = NULL;
   filestream_open_cb     = NULL;
   filestream_close_cb    = NULL;
   filestream_tell_cb     = NULL;
   filestream_size_cb     = NULL;
   filestream_truncate_cb = NULL;
   filestream_seek_cb     = NULL;
   filestream_read_cb     = NULL;
   filestream_write_cb    = NULL;
   filestream_flush_cb    = NULL;
   filestream_remove_cb   = NULL;
   filestream_rename_cb   = NULL;
   filestream_copy_begin_cb = NULL;
   filestream_copy_step_cb  = NULL;
   filestream_copy_close_cb = NULL;
   filestream_read_at_cb    = NULL;
   filestream_write_at_cb   = NULL;
   filestream_view_cb           = NULL;
   filestream_map_cb            = NULL;
   filestream_identity_cb       = NULL;
   filestream_stat_identity_cb  = NULL;
   filestream_volume_cb         = NULL;
   filestream_stat_volume_cb    = NULL;
   filestream_verity_measure_cb = NULL;
   filestream_verity_enable_cb  = NULL;
   filestream_copy_unavailable = false;

   if (
             (vfs_info->required_interface_version <
             FILESTREAM_REQUIRED_VFS_VERSION)
         || !vfs_iface)
      return;

   filestream_get_path_cb = vfs_iface->get_path;
   filestream_open_cb     = vfs_iface->open;
   filestream_close_cb    = vfs_iface->close;
   filestream_size_cb     = vfs_iface->size;
   filestream_truncate_cb = vfs_iface->truncate;
   filestream_tell_cb     = vfs_iface->tell;
   filestream_seek_cb     = vfs_iface->seek;
   filestream_read_cb     = vfs_iface->read;
   filestream_write_cb    = vfs_iface->write;
   filestream_flush_cb    = vfs_iface->flush;
   filestream_remove_cb   = vfs_iface->remove;
   filestream_rename_cb   = vfs_iface->rename;

   if (vfs_info->required_interface_version >= FILESTREAM_COPY_REQUIRED_VFS_VERSION
         && vfs_iface->copy_begin && vfs_iface->copy_step && vfs_iface->copy_close)
   {
      filestream_copy_begin_cb = vfs_iface->copy_begin;
      filestream_copy_step_cb  = vfs_iface->copy_step;
      filestream_copy_close_cb = vfs_iface->copy_close;
   }
   else
      filestream_copy_unavailable = true;

   /* v6: positional I/O; a frontend before it has none to offer */
   if (vfs_info->required_interface_version >= 6)
   {
      filestream_read_at_cb  = vfs_iface->read_at;
      filestream_write_at_cb = vfs_iface->write_at;
   }

   /* v7: lent reads, mappings, identity, volume, fs-verity */
   if (vfs_info->required_interface_version >= 7)
   {
      filestream_view_cb           = vfs_iface->view;
      filestream_map_cb            = vfs_iface->map;
      filestream_identity_cb       = vfs_iface->identity;
      filestream_stat_identity_cb  = vfs_iface->stat_identity;
      filestream_volume_cb         = vfs_iface->volume;
      filestream_stat_volume_cb    = vfs_iface->stat_volume;
      filestream_verity_measure_cb = vfs_iface->verity_measure;
      filestream_verity_enable_cb  = vfs_iface->verity_enable;
   }
}

static INLINE int64_t filestream_backend_size(struct retro_vfs_file_handle *handle)
{
   if (filestream_size_cb)
      return filestream_size_cb(handle);
   return retro_vfs_file_size_impl((libretro_vfs_implementation_file*)handle);
}

int64_t filestream_get_size(RFILE *stream)
{
   int64_t output = filestream_backend_size(stream->hfile);

   if (output == VFS_ERROR_RETURN_VALUE)
      stream->err_flag = true;

   return output;
}

#ifdef HAVE_ZIP_ASSETS
bool filestream_archive_only_dir(const char *dir)
{
#ifdef HAVE_ASSET_MOUNTS
   return !filestream_open_cb && dir && *dir && !strstr(dir, "://")
         && file_archive_only_dir(dir);
#else
   (void)dir;
   return false;
#endif
}
#endif

int64_t filestream_get_sparse_granularity(RFILE *stream)
{
   if (!stream)
      return 0;

   /* Same reasoning as filestream_punch_hole: only the built-in
    * implementation has a descriptor to ask about. */
   if (filestream_open_cb != NULL)
      return 0;

   return retro_vfs_file_get_sparse_granularity_impl(
         (libretro_vfs_implementation_file*)stream->hfile);
}

int filestream_punch_hole(RFILE *stream, int64_t offset, int64_t len)
{
   if (!stream)
      return -1;

   /* Only the built-in implementation can do this: a frontend-supplied
    * VFS handle need not be a file, and the interface exposes no
    * descriptor to punch through. Reporting -1 lets the caller fall back
    * to writing zeroes. */
   if (filestream_open_cb != NULL)
      return -1;

   return retro_vfs_file_punch_hole_impl(
         (libretro_vfs_implementation_file*)stream->hfile, offset, len);
}

int64_t filestream_truncate(RFILE *stream, int64_t length)
{
   int64_t output;

   /* The lookahead may hold bytes past the new length; drop it and
    * restore the underlying position first. */
   if (!stream || !filestream_rbuf_discard(stream, false))
      return -1;

   if (filestream_truncate_cb)
      output = filestream_truncate_cb(stream->hfile, length);
   else if (filestream_open_cb)
      /* A frontend handle need not be a native file. */
      output = VFS_ERROR_RETURN_VALUE;
   else
      output = retro_vfs_file_truncate_impl(
            (libretro_vfs_implementation_file*)stream->hfile, length);

   if (output == VFS_ERROR_RETURN_VALUE)
      stream->err_flag = true;

   return output;
}

/* Drop the lookahead, rewinding the underlying handle over any bytes
 * read ahead but not yet consumed, so the underlying position becomes
 * the logical position again.  Must run before anything that hands the
 * underlying position to the VFS directly (write, truncate, flush).
 *
 * Keep the unread bytes on failure so a retry still targets the
 * logical position. The raw seek sets err_flag. */
static INLINE bool filestream_rbuf_discard(RFILE *stream, bool writing)
{
   bool transition = writing && stream->last_io == FILESTREAM_LAST_IO_READ;
   if (stream->rbuf_len || transition)
   {
      size_t unread = stream->rbuf_len - stream->rbuf_pos;
      if ((unread || transition) && filestream_raw_seek(stream,
               -(int64_t)unread, RETRO_VFS_SEEK_POSITION_CURRENT)
            == VFS_ERROR_RETURN_VALUE)
         return false;
      stream->rbuf_pos = stream->rbuf_len = 0;
   }
   return true;
}

/* Refill the lookahead from the current underlying position.
 * Returns 1 with at least one byte read, 0 at end of file or on a
 * read error (the raw read has set err_flag for the latter, matching
 * what the old one-byte filestream_read() did), or -1 when no buffer
 * could be allocated or the handle cannot report a position - in both
 * of those cases the caller falls back to the unbuffered byte path,
 * which behaves exactly as this function did before the lookahead
 * existed.
 *
 * The two -1 arms are not interchangeable; see rbuf_no_tell in struct
 * RFILE for why one of them is remembered and the other is not. */
#if defined(__GNUC__) && (__GNUC__ >= 4)
__attribute__((noinline))
#endif
static int filestream_rbuf_refill(RFILE *stream, bool consume_first)
{
   int64_t off;
   int64_t got;

   if (!stream->rbuf)
   {
      size_t cap;

      /* Step down rather than give up: 16 KiB, then 4, then 1.  A
       * handle that gets the smallest is still a buffered handle.
       * Runs only after the allocator has refused the nominal size,
       * which is unchanged. Only scanf may later need to grow a
       * smaller buffer to fit its conversion window.
       * The cap != 0 term keeps the loop off
       * malloc(0) for an override small enough that the floor divides
       * to zero. */
      for (cap = FILESTREAM_RBUF_LEN;
            cap != 0 && cap >= FILESTREAM_RBUF_LEN / 16; cap >>= 2)
      {
         if ((stream->rbuf = (uint8_t*)FILESTREAM_RBUF_MALLOC(cap)))
         {
            stream->rbuf_cap = cap;
            break;
         }
      }

      if (!stream->rbuf)
         return -1;
   }

   if ((off = filestream_raw_tell(stream)) < 0)
   {
      /* Nothing will pass through the buffer until a seek clears the
       * latch, so hand it back rather than hold 16 KiB per pipe or
       * socket for the life of the handle.  rbuf_len is necessarily 0
       * here - a span only exists after a fill that succeeded - so
       * there is nothing to discard. */
      free(stream->rbuf);
      stream->rbuf         = NULL;
      stream->rbuf_cap     = 0;
      stream->rbuf_no_tell = true;
      return -1;
   }

   if ((got = filestream_raw_read(stream, stream->rbuf,
               (int64_t)stream->rbuf_cap)) <= 0)
      return 0;

   stream->rbuf_at_end = false;
   /* getc takes byte zero directly. A one-byte read leaves the
    * already empty lookahead empty, with no cursor to publish. */
   if (got > (int64_t)consume_first)
   {
      stream->rbuf_file_off = off;
      stream->rbuf_pos      = consume_first;
      stream->rbuf_len      = (size_t)got;
   }
   return 1;
}

#undef FILESTREAM_RBUF_MALLOC

static INLINE int filestream_rbuf_fill(RFILE *stream)
{
   /* A failed tell disables lookahead until a successful seek. */
   return stream->rbuf_no_tell ? -1 : filestream_rbuf_refill(stream, false);
}

static INLINE void filestream_attach(RFILE *output,
      struct retro_vfs_file_handle *fp, unsigned mode, unsigned hints)
{
   output->err_flag      = false;
   output->map_hint      = (hints & RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)
      && mode == RETRO_VFS_FILE_ACCESS_READ;
   output->rbuf_no_tell  = false;
   output->rbuf_at_end   = false;
   output->scan_growth_failed = false;
   output->hfile         = fp;
   output->rbuf          = NULL;
   output->rbuf_cap      = 0;
   output->rbuf_len      = 0;
   output->rbuf_pos      = 0;
   output->rbuf_file_off = 0;
   output->pbuf          = NULL;
   output->pbuf_cap      = 0;
   output->last_io       = FILESTREAM_LAST_IO_NONE;
}

static INLINE struct retro_vfs_file_handle *filestream_backend_open(
      const char *path, unsigned mode, unsigned hints)
{
   if (filestream_open_cb)
      return filestream_open_cb(path, mode, hints);
   return (struct retro_vfs_file_handle*)
      retro_vfs_file_open_impl(path, mode, hints);
}

static INLINE int filestream_backend_close(struct retro_vfs_file_handle *handle)
{
   if (filestream_close_cb)
      return filestream_close_cb(handle);
   return retro_vfs_file_close_impl((libretro_vfs_implementation_file*)handle);
}

bool filestream_uses_builtin_open(void)
{
   return filestream_open_cb == NULL;
}

bool filestream_exists(const char *path)
{
   struct retro_vfs_file_handle *handle;
   if (!path || !*path)
      return false;
   handle = filestream_backend_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!handle)
      return false;
   /* The successful open established existence even if close fails. */
   filestream_backend_close(handle);
   return true;
}

static INLINE bool filestream_init(RFILE *output, const char *path,
      unsigned mode, unsigned hints)
{
   struct retro_vfs_file_handle *fp = filestream_backend_open(path, mode, hints);
   if (!fp)
      return false;

   filestream_attach(output, fp, mode, hints);
   return true;
}

static INLINE int filestream_deinit(RFILE *stream);

RFILE* filestream_open(const char *path, unsigned mode, unsigned hints)
{
   RFILE *output = (RFILE*)malloc(sizeof(*output));
   if (output && !filestream_init(output, path, mode, hints))
   {
      free(output);
      return NULL;
   }
   return output;
}

RFILE *filestream_open_read_or_consume(const char *path,
      bool (*consume)(RFILE *file, void *ud), void *ud)
{
   RFILE file;
   RFILE *owner;
   if (!path || !consume || !filestream_init(&file, path,
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE))
      return NULL;
   if (!consume(&file, ud) && (owner = (RFILE*)malloc(sizeof(*owner))))
   {
      /* Move the entire cursor, including any pending lookahead. */
      *owner = file;
      return owner;
   }
   filestream_deinit(&file);
   return NULL;
}

/* Only seek with empty lookahead here. A failed tell disables
 * lookahead until positioning succeeds again. */
static INLINE int64_t filestream_seek_empty(RFILE *stream,
      int64_t offset, int seek_position)
{
   int64_t result = filestream_raw_seek(stream, offset, seek_position);
   if (result != VFS_ERROR_RETURN_VALUE)
      stream->rbuf_no_tell = false;
   return result;
}

/* Both callers supply a nonempty span bounded by the output room. */
static INLINE size_t filestream_gets_copy(const uint8_t *span, char *s,
      size_t take, bool *newline)
{
   const uint8_t *nl;
   *newline = *span == '\n';
   if (*newline || take == 1)
   {
      s[0] = (char)*span;
      take = 1;
   }
   else if (span[1] == '\n')
   {
      *newline = true;
      memcpy(s, span, 2);
      take = 2;
   }
   else
   {
      if ((nl = (const uint8_t*)memchr(span, '\n', take)))
         take = (size_t)(nl - span) + 1;
      *newline = nl != NULL;
      memcpy(s, span, take);
   }
   return take;
}

/* Consume at most one buffered span. A short result without a newline
 * exhausts the span, so the caller can refill without another scan. */
static INLINE size_t filestream_gets_span(RFILE *stream, char *s, size_t want,
      bool *newline)
{
   const uint8_t *span = stream->rbuf + stream->rbuf_pos;
   size_t take = stream->rbuf_len - stream->rbuf_pos;
   if (take > want)
      take = want;
   take = filestream_gets_copy(span, s, take, newline);
   stream->rbuf_pos += take;
   if (stream->rbuf_pos == stream->rbuf_len)
      stream->rbuf_pos = stream->rbuf_len = 0;
   return take;
}

#if defined(__GNUC__) && (__GNUC__ >= 4)
__attribute__((noinline))
#endif
static char *filestream_gets_refill(RFILE *stream, char *s, size_t want,
      size_t done)
{
   /* Mapped path: when the handle carries a file mapping
    * (RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS, or a frontend
    * mapped-ptr callback), find the line bound with memchr() over the
    * mapping and copy exactly the bytes returned.  Only taken with an
    * empty lookahead so the two never both hold stream position. */
   if (!done)
   {
      int64_t map_len    = 0;
      const uint8_t *map = filestream_get_mapped_ptr(stream, &map_len);
      if (map)
      {
         int64_t pos = filestream_raw_tell(stream);
         if (pos >= 0)
         {
            bool newline = false;
            size_t n = 0;
            if (pos < map_len)
            {
               uint64_t avail = (uint64_t)(map_len - pos);
               n = want;
               if ((uint64_t)n > avail)
                  n = (size_t)avail;
               n = filestream_gets_copy(map + pos, s, n, &newline);
               /* Copy before seeking since a seek may end the loan.
                * Do not report a line unless its cursor advanced. */
               if (filestream_seek_empty(stream, pos + (int64_t)n,
                        RETRO_VFS_SEEK_POSITION_START) == VFS_ERROR_RETURN_VALUE)
               {
                  s[0] = '\0';
                  return NULL;
               }
            }
            /* A frontend may map only a prefix. Continue the line
             * from the advanced cursor when the loan runs out. */
            if (newline || n == want || !filestream_read_cb
                  || !filestream_mapped_ptr_cb)
            {
               s[n] = '\0';
               return n ? s : NULL;
            }
            done = n;
         }
      }
   }

   while (done < want)
   {
      bool newline;
      int filled = filestream_rbuf_fill(stream);
      if (!filled)
         break;
      if (filled < 0)
      {
         if (stream->rbuf_no_tell)
         {
            /* Without a position we cannot read past the newline. */
            while (done < want
                  && filestream_raw_read(stream, s + done, 1) == 1)
               if (s[done++] == '\n')
                  break;
            break;
         }
         /* Allocation failed. Let getc retry lookahead. */
         while (done < want)
         {
            int c = filestream_getc(stream);
            if (c == EOF)
               break;
            s[done++] = (char)c;
            if (c == '\n')
               break;
         }
         break;
      }
      done += filestream_gets_span(stream, s + done, want - done, &newline);
      if (newline)
         break;
   }

   s[done] = '\0';

   return done ? s : NULL;
}

char* filestream_gets(RFILE *stream, char *s, size_t len)
{
   bool newline = false;
   size_t done = 0;
   size_t want;
   if (!stream || !len)
      return NULL;
   want = len - 1;
   if (want && stream->rbuf_pos < stream->rbuf_len)
      done = filestream_gets_span(stream, s, want, &newline);
   if (done == want || newline)
   {
      s[done] = '\0';
      return s;
   }
   return filestream_gets_refill(stream, s, want, done);
}

/* Keep the address-taken byte off both buffered paths. */
#if defined(__GNUC__) && (__GNUC__ >= 4)
__attribute__((noinline))
#endif
static int filestream_getc_unbuffered(RFILE *stream)
{
   uint8_t c = 0;
   return filestream_raw_read(stream, &c, 1) == 1 ? c : EOF;
}

int filestream_getc(RFILE *stream)
{
   int filled;
   if (!stream)
      return EOF;
   if (stream->rbuf_pos < stream->rbuf_len)
   {
      int out = stream->rbuf[stream->rbuf_pos++];
      if (stream->rbuf_pos == stream->rbuf_len)
         stream->rbuf_pos = stream->rbuf_len = 0;
      return out;
   }
   filled = stream->rbuf_no_tell ? -1 : filestream_rbuf_refill(stream, true);
   if (filled > 0)
      return stream->rbuf[0];
   if (!filled)
      return EOF;
   return filestream_getc_unbuffered(stream);
}

/* ---- internal scanf engine ----------------------------------------
 *
 * The previous implementation walked the format string and for each
 * %-spec built a per-conversion sub-format string (e.g. "%d%n") and
 * invoked sscanf() for every specifier. sscanf on most libcs runs
 * strlen() over the entire remaining input on every call to compute
 * the internal FILE-stream length, and glibc additionally allocates
 * transient state per call. For input parsed one conversion at a
 * time this is the dominant cost.
 *
 * The native engine below scans every supported conversion in place
 * with no sscanf call anywhere in the path:
 *
 *   %d %i %u %o %x %X      - via fs_scan_int (custom digit loop)
 *   %f %e %g %a (+caps)    - via fs_scan_float (uses strtod, which
 *                            unlike sscanf does not strlen the buffer
 *                            or allocate per-call state)
 *   %p                     - via fs_scan_pointer (hex parse)
 *   %s %c %[..]            - via fs_scan_str/char/set (byte loop)
 *   %ls %lc %l[..]         - via fs_scan_wide (UTF-8 decoding via
 *                            libretro-common's utf8_walk; no
 *                            mbrtowc dependency)
 *   %n                     - direct write of chars-consumed-so-far
 *   %%                     - literal match
 *
 * with the full grammar: '*' assignment suppression, decimal width,
 * and length modifiers hh / h / l / ll / z / j / t / L (plus the
 * MSVC-only I / I32 / I64 size prefixes that some legacy core code
 * still uses). */

#define FS_LM_NONE  0
#define FS_LM_HH    1
#define FS_LM_H     2
#define FS_LM_L     3
#define FS_LM_LL    4
#define FS_LM_J     5
#define FS_LM_Z     6
#define FS_LM_T     7
#define FS_LM_BIG_L 8

typedef struct
{
   int  width;       /* 0 means unbounded */
   int  length_mod;  /* FS_LM_* */
   char specifier;   /* d i u o x X c s [ n % f e g a F E G A p */
   bool suppress;    /* %* */
   /* For '[' specifiers: bounds of the scanset (after '[' or '[^',
    * up to but not including ']'). */
   const char *set_start;
   const char *set_end;
   bool        set_negate;
} fs_scan_spec_t;

/* Parse one conversion specifier starting at `fmt` (which points
 * just past '%'). Returns updated fmt position, or NULL if the
 * specifier is malformed. */
static const char *fs_parse_spec(const char *fmt, fs_scan_spec_t *sp)
{
   sp->width      = 0;
   sp->length_mod = FS_LM_NONE;
   sp->specifier  = '\0';
   sp->suppress   = false;
   sp->set_start  = NULL;
   sp->set_end    = NULL;
   sp->set_negate = false;

   if (*fmt == '*')
   {
      sp->suppress = true;
      fmt++;
   }
   while (*fmt >= '0' && *fmt <= '9')
   {
      sp->width = sp->width * 10 + (*fmt - '0');
      fmt++;
   }
   switch (*fmt)
   {
      case 'h':
         if (fmt[1] == 'h') { sp->length_mod = FS_LM_HH; fmt += 2; }
         else               { sp->length_mod = FS_LM_H;  fmt += 1; }
         break;
      case 'l':
         if (fmt[1] == 'l') { sp->length_mod = FS_LM_LL; fmt += 2; }
         else               { sp->length_mod = FS_LM_L;  fmt += 1; }
         break;
      case 'j': sp->length_mod = FS_LM_J;     fmt++; break;
      case 'z': sp->length_mod = FS_LM_Z;     fmt++; break;
      case 't': sp->length_mod = FS_LM_T;     fmt++; break;
      case 'L': sp->length_mod = FS_LM_BIG_L; fmt++; break;
      /* MSVC-style "I" size prefix: I64 -> __int64 (==int64_t), I32
       * -> 32-bit (==int), I alone -> ptrdiff_t / size_t.  This is a
       * Microsoft extension some libretro core authors use on
       * older MSVC toolchains that predate full C99 %lld support. */
      case 'I':
         if (fmt[1] == '6' && fmt[2] == '4')
            { sp->length_mod = FS_LM_LL;   fmt += 3; }
         else if (fmt[1] == '3' && fmt[2] == '2')
            { sp->length_mod = FS_LM_NONE; fmt += 3; }
         else
            { sp->length_mod = FS_LM_Z;    fmt += 1; }
         break;
      default: break;
   }
   if (!*fmt)
      return NULL;
   sp->specifier = *fmt++;
   if (sp->specifier == '[')
   {
      if (*fmt == '^')
      {
         sp->set_negate = true;
         fmt++;
      }
      sp->set_start = fmt;
      /* literal ']' as first scanset char is part of the set */
      if (*fmt == ']')
         fmt++;
      while (*fmt && *fmt != ']')
         fmt++;
      if (*fmt != ']')
         return NULL;
      sp->set_end = fmt;
      fmt++;
   }
   return fmt;
}

static void fs_store_int(const fs_scan_spec_t *sp, va_list *args,
      int64_t v, bool is_signed)
{
   if (is_signed)
   {
      switch (sp->length_mod)
      {
         case FS_LM_HH: *va_arg(*args, signed char*) = (signed char)v; break;
         case FS_LM_H:  *va_arg(*args, short*)       = (short)v;       break;
         case FS_LM_L:  *va_arg(*args, long*)        = (long)v;        break;
         case FS_LM_LL: *va_arg(*args, int64_t*)     = (int64_t)v;     break;
         case FS_LM_Z:  *va_arg(*args, size_t*)      = (size_t)v;      break;
         case FS_LM_J:  *va_arg(*args, intmax_t*)    = (intmax_t)v;    break;
         case FS_LM_T:  *va_arg(*args, ptrdiff_t*)   = (ptrdiff_t)v;   break;
         default:       *va_arg(*args, int*)         = (int)v;         break;
      }
   }
   else
   {
      uint64_t uv = (uint64_t)v;
      switch (sp->length_mod)
      {
         case FS_LM_HH: *va_arg(*args, unsigned char*)      = (unsigned char)uv;      break;
         case FS_LM_H:  *va_arg(*args, unsigned short*)     = (unsigned short)uv;     break;
         case FS_LM_L:  *va_arg(*args, unsigned long*)      = (unsigned long)uv;      break;
         case FS_LM_LL: *va_arg(*args, uint64_t*)           = (uint64_t)uv;           break;
         case FS_LM_Z:  *va_arg(*args, size_t*)             = (size_t)uv;             break;
         case FS_LM_J:  *va_arg(*args, uintmax_t*)          = (uintmax_t)uv;          break;
         case FS_LM_T:  *va_arg(*args, size_t*)             = (size_t)uv;             break;
         default:       *va_arg(*args, unsigned int*)       = (unsigned int)uv;       break;
      }
   }
}

/* Scan one integer conversion. `base` is 0 for %i (auto-detect),
 * else the explicit base (8/10/16). Returns chars consumed, or
 * -1 on parse failure. On success, advances *pp.
 *
 * Width handling: a width of 0 from sp->width means "unlimited" — we
 * normalize that to INT_MAX up front so every subsequent comparison
 * is a single check (no special-casing of "<= 0 means unbounded"
 * which broke when width was legitimately consumed down to 0 by
 * the sign/0x prefix). */
static int fs_scan_int(const char **pp, const fs_scan_spec_t *sp,
      int base, bool is_signed, va_list *args)
{
   const char        *start  = *pp;
   const char        *p      = start;
   const char        *digit_start;
   uint64_t acc    = 0;
   int                neg    = 0;
   int                width  = sp->width > 0 ? sp->width : INT_MAX;
   int                digits = 0;

   /* skip leading whitespace */
   while (isspace((unsigned char)*p))
      p++;

   /* optional sign */
   if ((*p == '+' || *p == '-') && width > 0)
   {
      if (*p == '-')
         neg = 1;
      p++;
      width--;
   }

   /* base autodetect / optional 0x prefix.
    * Note: sscanf's "%x" / "%i" treat "0x" with no following hex
    * digit as a successful match of the value 0, consuming the
    * "0x" (2 chars). We mirror that by counting the leading "0"
    * as our first digit when we commit to base 16 via "0x". */
   if (base == 0)
   {
      if (*p == '0')
      {
         if ((p[1] == 'x' || p[1] == 'X') && width >= 2)
         {
            base    = 16;
            acc     = 0;
            digits  = 1;          /* the "0" counts as a digit */
            p      += 2;
            width  -= 2;
         }
         else
            base = 8;
      }
      else
         base = 10;
   }
   else if (base == 16)
   {
      if (*p == '0' && (p[1] == 'x' || p[1] == 'X') && width >= 2)
      {
         acc     = 0;
         digits  = 1;             /* the "0" counts as a digit */
         p      += 2;
         width  -= 2;
      }
   }

   digit_start = p;
   while (*p && (p - digit_start) < width)
   {
      unsigned char c = (unsigned char)*p;
      int           d;
      if      (c >= '0' && c <= '9') d = c - '0';
      else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
      else                           break;
      if (d >= base)
         break;
      acc = acc * (uint64_t)base + (uint64_t)d;
      p++;
      digits++;
   }

   if (digits == 0)
      return -1;

   if (!sp->suppress)
   {
      int64_t sv = neg
         ? -(int64_t)acc
         :  (int64_t)acc;
      fs_store_int(sp, args, sv, is_signed);
   }
   *pp = p;
   return (int)(p - start);
}

/* %s — skip leading ws, copy non-ws up to width (default unbounded).
 * Always NUL-terminates output. Fails only on no chars matched. */
static int fs_scan_str(const char **pp, const fs_scan_spec_t *sp,
      va_list *args)
{
   const char *start = *pp;
   const char *p     = start;
   char       *out   = NULL;
   int         n     = 0;
   int         width = sp->width;

   while (isspace((unsigned char)*p))
      p++;

   if (!sp->suppress)
      out = va_arg(*args, char*);

   while (*p && !isspace((unsigned char)*p) && (width <= 0 || n < width))
   {
      if (out) out[n] = *p;
      n++;
      p++;
   }
   if (n == 0)
      return -1;
   if (out) out[n] = '\0';
   *pp = p;
   return (int)(p - start);
}

/* %c — read exactly width chars (default 1). Does NOT skip
 * whitespace. Does NOT NUL-terminate. Fails if fewer than width
 * chars available. */
static int fs_scan_char(const char **pp, const fs_scan_spec_t *sp,
      va_list *args)
{
   const char *p     = *pp;
   int         width = sp->width > 0 ? sp->width : 1;
   int         i;
   char       *out   = sp->suppress ? NULL : va_arg(*args, char*);

   for (i = 0; i < width; i++)
   {
      if (!p[i])
         return -1;
      if (out)
         out[i] = p[i];
   }
   *pp = p + width;
   return width;
}

/* Test scanset membership. `set` points just after '[' (or after
 * '[^' if negated); `end` points at the closing ']'. */
static bool fs_scanset_match(const char *set, const char *end,
      bool negate, unsigned char c)
{
   const char *p      = set;
   bool        in_set = false;
   /* literal ']' as first char is part of the set */
   if (p < end && *p == ']')
   {
      if (c == ']') in_set = true;
      p++;
   }
   while (p < end)
   {
      if (p + 2 < end && p[1] == '-' && p[2] != ']')
      {
         unsigned char lo = (unsigned char)p[0];
         unsigned char hi = (unsigned char)p[2];
         if (lo > hi) { unsigned char t = lo; lo = hi; hi = t; }
         if (c >= lo && c <= hi) in_set = true;
         p += 3;
      }
      else
      {
         if ((unsigned char)*p == c) in_set = true;
         p++;
      }
   }
   return negate ? !in_set : in_set;
}

/* %[..] — does NOT skip leading whitespace. */
static int fs_scan_set(const char **pp, const fs_scan_spec_t *sp,
      va_list *args)
{
   const char *start = *pp;
   const char *p     = start;
   char       *out   = sp->suppress ? NULL : va_arg(*args, char*);
   int         n     = 0;
   int         width = sp->width;

   while (*p && (width <= 0 || n < width)
         && fs_scanset_match(sp->set_start, sp->set_end,
               sp->set_negate, (unsigned char)*p))
   {
      if (out) out[n] = *p;
      n++;
      p++;
   }
   if (n == 0)
      return -1;
   if (out) out[n] = '\0';
   *pp = p;
   return n;
}

/* %n — store chars-consumed-so-far into the destination of the
 * appropriate width. Suppressed %n is a no-op. */
static void fs_store_n(const fs_scan_spec_t *sp, va_list *args, int n)
{
   if (sp->suppress)
      return;
   switch (sp->length_mod)
   {
      case FS_LM_HH: *va_arg(*args, signed char*) = (signed char)n; break;
      case FS_LM_H:  *va_arg(*args, short*)       = (short)n;       break;
      case FS_LM_L:  *va_arg(*args, long*)        = (long)n;        break;
      case FS_LM_LL: *va_arg(*args, int64_t*)   = (int64_t)n;   break;
      case FS_LM_Z:  *va_arg(*args, size_t*)      = (size_t)n;      break;
      case FS_LM_J:  *va_arg(*args, intmax_t*)    = (intmax_t)n;    break;
      case FS_LM_T:  *va_arg(*args, ptrdiff_t*)   = (ptrdiff_t)n;   break;
      default:       *va_arg(*args, int*)         = n;              break;
   }
}

/* Decides whether the engine can serve a (specifier, length_mod)
 * combination at all. All standard combinations are now handled
 * natively (no sscanf calls remain). Returns false only for an
 * unrecognized specifier or an out-of-spec length modifier
 * (e.g. %hf, %jc), in which case the dispatch breaks the parse
 * loop the same way the prior engine did on malformed input. */
static bool fs_native_handles(char specifier, int length_mod)
{
   switch (specifier)
   {
      case 'd': case 'i': case 'u': case 'o': case 'x': case 'X':
         /* Integers: every standard length modifier is supported.
          * The MSVC "I" prefix maps to LL/NONE/Z in fs_parse_spec. */
         return length_mod == FS_LM_NONE
             || length_mod == FS_LM_HH
             || length_mod == FS_LM_H
             || length_mod == FS_LM_L
             || length_mod == FS_LM_LL
             || length_mod == FS_LM_Z
             || length_mod == FS_LM_J
             || length_mod == FS_LM_T;
      case 'f': case 'e': case 'g': case 'a':
      case 'F': case 'E': case 'G': case 'A':
         /* Floats: NONE -> float, L -> double, BIG_L -> long double. */
         return length_mod == FS_LM_NONE
             || length_mod == FS_LM_L
             || length_mod == FS_LM_BIG_L;
      case 's': case 'c': case '[':
         /* Strings/chars/scansets: NONE writes char, L writes wchar_t. */
         return length_mod == FS_LM_NONE
             || length_mod == FS_LM_L;
      case 'p':
         return length_mod == FS_LM_NONE;
      case 'n':
         /* All standard int length mods are handled by fs_store_n. */
         return length_mod == FS_LM_NONE
             || length_mod == FS_LM_HH
             || length_mod == FS_LM_H
             || length_mod == FS_LM_L
             || length_mod == FS_LM_LL
             || length_mod == FS_LM_Z
             || length_mod == FS_LM_J
             || length_mod == FS_LM_T;
      default:
         return false;
   }
}

/* Scan a floating-point conversion.  Handles %f / %e / %g / %a and
 * their capitalized siblings.  Uses rstrtod() — which is C89 and,
 * unlike sscanf, does not run strlen() across the rest of the
 * buffer or allocate any per-call FILE-stream state.  Width is
 * honored by copying at most `width` non-whitespace bytes into a
 * stack scratch buffer, NUL-terminating, and letting strtod parse
 * that.  For %Lf, strtod's double result is cast to long double:
 * on platforms where long double is wider than double (notably
 * x86 with 80-bit extended), this loses precision relative to a
 * hypothetical strtold call — but strtold is C99 and not available
 * in strict MSVC C89, and %Lf via filestream_scanf is essentially
 * unused, so we accept the trade. */
static int fs_scan_float(const char **pp, const fs_scan_spec_t *sp,
      va_list *args)
{
   const char  *start = *pp;
   const char  *p     = start;
   char        *endp;
   double       val;
   ptrdiff_t    advance;

   while (isspace((unsigned char)*p))
      p++;
   if (!*p)
      return -1;

   if (sp->width > 0)
   {
      char  tmp[64];
      int   w     = sp->width;
      int   i;
      if (w >= (int)sizeof(tmp))
         w = (int)sizeof(tmp) - 1;
      for (i = 0; i < w && p[i] && !isspace((unsigned char)p[i]); i++)
         tmp[i] = p[i];
      tmp[i] = '\0';
      val = rstrtod(tmp, &endp);
      if (endp == tmp)
         return -1;
      advance = endp - tmp;
   }
   else
   {
      val = rstrtod(p, &endp);
      if (endp == p)
         return -1;
      advance = endp - p;
   }
   p += advance;

   if (!sp->suppress)
   {
      switch (sp->length_mod)
      {
         case FS_LM_NONE:  *va_arg(*args, float*)       = (float)val;       break;
         case FS_LM_L:     *va_arg(*args, double*)      = val;              break;
         case FS_LM_BIG_L: *va_arg(*args, long double*) = (long double)val; break;
         default: return -1;
      }
   }
   *pp = p;
   return (int)(p - start);
}

/* %p — implementation-defined per C99, but the de-facto format
 * everywhere (glibc, musl, BSD, MSVC's CRT for the common case)
 * is hex digits with an optional "0x"/"0X" prefix, optionally
 * preceded by whitespace.  Parse that, store as void*. */
static int fs_scan_pointer(const char **pp, const fs_scan_spec_t *sp,
      va_list *args)
{
   const char *start = *pp;
   const char *p     = start;
   const char *digit_start;
   uint64_t    acc    = 0;
   int         width  = sp->width > 0 ? sp->width : INT_MAX;
   int         digits = 0;

   while (isspace((unsigned char)*p))
      p++;

   if (*p == '0' && (p[1] == 'x' || p[1] == 'X') && width >= 2)
   {
      p     += 2;
      width -= 2;
   }
   digit_start = p;
   while (*p && (p - digit_start) < width)
   {
      unsigned char c = (unsigned char)*p;
      int           d;
      if      (c >= '0' && c <= '9') d = c - '0';
      else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
      else                           break;
      acc = (acc << 4) | (uint64_t)d;
      p++;
      digits++;
   }
   if (digits == 0)
      return -1;
   if (!sp->suppress)
      *va_arg(*args, void**) = (void*)(uintptr_t)acc;
   *pp = p;
   return (int)(p - start);
}

/* Wide-character scanset membership.  Set elements in the format
 * string are encoded as bytes; we promote each to wchar_t by zero
 * extension via unsigned char.  This is exact for ASCII set chars
 * (the typical case) and is the same convention glibc uses for
 * wide scansets with ASCII format strings. */
static bool fs_wscanset_match(const char *set, const char *end,
      bool negate, wchar_t c)
{
   const char *p      = set;
   bool        in_set = false;
   if (p < end && *p == ']')
   {
      if (c == (wchar_t)']') in_set = true;
      p++;
   }
   while (p < end)
   {
      if (p + 2 < end && p[1] == '-' && p[2] != ']')
      {
         wchar_t lo = (wchar_t)(unsigned char)p[0];
         wchar_t hi = (wchar_t)(unsigned char)p[2];
         if (lo > hi) { wchar_t t = lo; lo = hi; hi = t; }
         if (c >= lo && c <= hi) in_set = true;
         p += 3;
      }
      else
      {
         if ((wchar_t)(unsigned char)*p == c) in_set = true;
         p++;
      }
   }
   return negate ? !in_set : in_set;
}

/* Wide-char scanf primitive.  `mode` selects the variant:
 *   's' — skip ws, read non-ws wide chars until ws/width/end; NUL-terminate
 *   'c' — read exactly width wide chars (default 1); no ws skip; no NUL
 *   '[' — read wide chars while scanset matches; NUL-terminate
 *
 * Multibyte input is decoded as UTF-8 via libretro-common's stateless
 * utf8_walk(); this avoids any dependency on the host libc's
 * mbrtowc/mbstate_t (absent in DJGPP and other older toolchains) and
 * gives the same behavior across platforms. The lead byte's UTF-8
 * width is checked against the buffer's NUL boundary before walking
 * so truncated input never reads past the terminator. */
static int fs_scan_wide(const char **pp, const fs_scan_spec_t *sp,
      char mode, va_list *args)
{
   const char *start = *pp;
   const char *p     = start;
   wchar_t    *out;
   int         n     = 0;
   int         width = sp->width;
   int         max_n;

   if (mode == 's')
   {
      while (isspace((unsigned char)*p))
         p++;
      max_n = (width > 0) ? width : INT_MAX;
   }
   else if (mode == 'c')
      max_n = (width > 0) ? width : 1;
   else /* '[' */
      max_n = (width > 0) ? width : INT_MAX;

   out = sp->suppress ? NULL : va_arg(*args, wchar_t*);

   while (n < max_n)
   {
      const char   *before;
      unsigned char lead;
      int           needed;
      int           k;
      uint32_t      cp;

      if (!*p)
         break;
      if (mode == 's' && isspace((unsigned char)*p))
         break;

      /* Bounds-check the UTF-8 sequence width against the NUL
       * boundary before letting utf8_walk advance past it. */
      lead = (unsigned char)*p;
      if      (lead < 0x80) needed = 1;
      else if (lead < 0xC0) return -1;  /* stray continuation byte */
      else if (lead < 0xE0) needed = 2;
      else if (lead < 0xF0) needed = 3;
      else                  needed = 4;
      for (k = 1; k < needed; k++)
         if (!p[k])
            return -1;

      before = p;
      cp     = utf8_walk(&p);

      if (mode == '[' && !fs_wscanset_match(sp->set_start, sp->set_end,
               sp->set_negate, (wchar_t)cp))
      {
         p = before;  /* codepoint rejected — do not consume */
         break;
      }
      if (out)
         out[n] = (wchar_t)cp;
      n++;
   }

   /* %lc must read exactly max_n wide chars; falling short is failure. */
   if (mode == 'c' && n < max_n)
      return -1;
   /* %ls / %l[ must match at least one wide char. */
   if (mode != 'c' && n == 0)
      return -1;
   /* %ls and %l[ NUL-terminate; %lc does not. */
   if (mode != 'c' && out)
      out[n] = 0;

   *pp = p;
   return (int)(p - start);
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static bool filestream_scan_grow(RFILE *stream)
{
   /* A smaller buffer needs a separate scan window and a seek per
    * conversion. An exact fit slides almost the whole window after
    * each token. Leave up to 1 KiB for refills in either case. */
   if (!stream->scan_growth_failed)
   {
      size_t extra = stream->rbuf_cap < 1024 ? stream->rbuf_cap : 1024;
      size_t cap = FILESTREAM_SCANF_WINDOW + extra;
      uint8_t *grown = (uint8_t*)realloc(stream->rbuf, cap);
      if (grown)
      {
         stream->rbuf = grown;
         stream->rbuf_cap = cap;
      }
      else
         stream->scan_growth_failed = true;
   }
   return stream->rbuf_cap >= FILESTREAM_SCANF_WINDOW;
}

/* Keep the unconsumed suffix across refills. A positive short read
 * may have split a token, so continue until the scan window is full
 * or the backend stops. The physical cursor stays at the span end. */
static void filestream_scan_extend(RFILE *stream)
{
   size_t left = stream->rbuf_len - stream->rbuf_pos;
   if (stream->rbuf_pos)
   {
      if (stream->rbuf_cap == FILESTREAM_SCANF_WINDOW)
         filestream_scan_grow(stream);
      memmove(stream->rbuf, stream->rbuf + stream->rbuf_pos, left);
      stream->rbuf_file_off += (int64_t)stream->rbuf_pos;
      stream->rbuf_pos = 0;
      stream->rbuf_len = left;
   }
   while (stream->rbuf_len < FILESTREAM_SCANF_WINDOW - 1)
   {
      size_t space = stream->rbuf_cap - stream->rbuf_len;
      int64_t got = filestream_raw_read(stream,
            stream->rbuf + stream->rbuf_len, (int64_t)space);
      if (got <= 0)
      {
         stream->rbuf_at_end = got == 0;
         break;
      }
      stream->rbuf_len += (size_t)got;
   }
}

int filestream_vscanf(RFILE *stream, const char *format, va_list *args)
{
   char       *buf;
   va_list     args_copy;
   const char *bufiter;
   const char *fmt      = format;
   int         ret      = 0;
   int64_t     startpos = 0;
   int64_t     maxlen;
   char        saved    = 0;
   bool        buffered;

   if (!stream)
      return EOF;

   if (!stream->rbuf_len && !filestream_rbuf_fill(stream))
      return EOF;
   buffered = stream->rbuf_len && (stream->rbuf_cap >= FILESTREAM_SCANF_WINDOW
         || filestream_scan_grow(stream));
   if (buffered)
   {
      size_t left = stream->rbuf_len - stream->rbuf_pos;
      if (left < FILESTREAM_SCANF_WINDOW && !stream->rbuf_at_end)
      {
         filestream_scan_extend(stream);
         left = stream->rbuf_len - stream->rbuf_pos;
      }
      buf = (char*)stream->rbuf + stream->rbuf_pos;
      maxlen = FILESTREAM_SCANF_WINDOW - 1;
      if (left < FILESTREAM_SCANF_WINDOW)
         maxlen = (int64_t)left;
      else
         saved = buf[maxlen];
   }
   else
   {
      /* Keep the 4 KiB window off small thread stacks. A preceding
       * printf may have allocated a smaller formatting buffer. */
      if (stream->pbuf_cap < FILESTREAM_SCANF_WINDOW)
      {
         if (!(buf = (char*)malloc(FILESTREAM_SCANF_WINDOW)))
            return EOF;
         free(stream->pbuf);
         stream->pbuf = buf;
         stream->pbuf_cap = FILESTREAM_SCANF_WINDOW;
      }
      buf = stream->pbuf;
      startpos = filestream_tell(stream);
      maxlen = filestream_read(stream, buf, FILESTREAM_SCANF_WINDOW - 1);
      if (maxlen <= 0 || maxlen >= FILESTREAM_SCANF_WINDOW)
         return EOF;
      while (startpos >= 0 && maxlen < FILESTREAM_SCANF_WINDOW - 1)
      {
         int64_t want = FILESTREAM_SCANF_WINDOW - 1 - maxlen;
         int64_t got = filestream_read(stream, buf + maxlen, want);
         if (got <= 0 || got > want)
            break;
         maxlen += got;
      }
   }
   buf[maxlen] = '\0';

#ifdef __va_copy
   __va_copy(args_copy, *args);
#else
   va_copy(args_copy, *args);
#endif

   bufiter = buf;

   while (*fmt && *bufiter)
   {
      if (*fmt == '%')
      {
         fs_scan_spec_t  sp;
         const char     *fmt_next;
         int             consumed = -1;

         fmt++;  /* past '%' */

         /* literal %% */
         if (*fmt == '%')
         {
            if (*bufiter != '%')
               break;
            bufiter++;
            fmt++;
            continue;
         }

         fmt_next = fs_parse_spec(fmt, &sp);
         if (!fmt_next)
            break;  /* malformed spec — stop, matching prior behavior */

         if (!fs_native_handles(sp.specifier, sp.length_mod))
            break;  /* unsupported combination — stop, matching prior behavior */

         switch (sp.specifier)
         {
            case 'd':
               consumed = fs_scan_int(&bufiter, &sp, 10, true,  &args_copy); break;
            case 'i':
               consumed = fs_scan_int(&bufiter, &sp,  0, true,  &args_copy); break;
            case 'u':
               consumed = fs_scan_int(&bufiter, &sp, 10, false, &args_copy); break;
            case 'o':
               consumed = fs_scan_int(&bufiter, &sp,  8, false, &args_copy); break;
            case 'x':
            case 'X':
               consumed = fs_scan_int(&bufiter, &sp, 16, false, &args_copy); break;
            case 'f': case 'e': case 'g': case 'a':
            case 'F': case 'E': case 'G': case 'A':
               consumed = fs_scan_float(&bufiter, &sp, &args_copy); break;
            case 'p':
               consumed = fs_scan_pointer(&bufiter, &sp, &args_copy); break;
            case 's':
               if (sp.length_mod == FS_LM_L)
                  consumed = fs_scan_wide(&bufiter, &sp, 's', &args_copy);
               else
                  consumed = fs_scan_str(&bufiter, &sp, &args_copy);
               break;
            case 'c':
               if (sp.length_mod == FS_LM_L)
                  consumed = fs_scan_wide(&bufiter, &sp, 'c', &args_copy);
               else
                  consumed = fs_scan_char(&bufiter, &sp, &args_copy);
               break;
            case '[':
               if (sp.length_mod == FS_LM_L)
                  consumed = fs_scan_wide(&bufiter, &sp, '[', &args_copy);
               else
                  consumed = fs_scan_set(&bufiter, &sp, &args_copy);
               break;
            case 'n':
               fs_store_n(&sp, &args_copy, (int)(bufiter - buf));
               consumed = 0;  /* succeeds, consumes no input */
               break;
            default:
               /* Unreachable: fs_native_handles returned false for
                * anything not in this switch. */
               consumed = -1;
               break;
         }

         if (consumed < 0)
            break;

         /* %n doesn't count toward the return value; nor do
          * assignment-suppressed conversions. */
         if (!sp.suppress && sp.specifier != 'n')
            ret++;

         /* Suppressed conversion that consumed nothing — bail,
          * matching the prior "sublen == 0" guard. */
         if (sp.suppress && sp.specifier != 'n' && consumed == 0)
            break;

         fmt = fmt_next;
      }
      else if (isspace((unsigned char)*fmt))
      {
         while (isspace((unsigned char)*bufiter))
            bufiter++;
         while (isspace((unsigned char)*fmt))
            fmt++;
      }
      else
      {
         if (*bufiter != *fmt)
            break;
         bufiter++;
         fmt++;
      }
   }

   va_end(args_copy);

   if (buffered)
   {
      buf[maxlen] = saved;
      stream->rbuf_pos += (size_t)(bufiter - buf);
      if (stream->rbuf_pos == stream->rbuf_len)
         stream->rbuf_pos = stream->rbuf_len = 0;
   }
   else
      filestream_seek(stream, startpos + (bufiter - buf),
            RETRO_VFS_SEEK_POSITION_START);

   return ret;
}

int filestream_scanf(RFILE *stream, const char* format, ...)
{
   int ret;
   va_list vl;
   va_start(vl, format);
   ret = filestream_vscanf(stream, format, &vl);
   va_end(vl);
   return ret;
}

static int64_t filestream_raw_seek(RFILE *stream,
      int64_t offset, int seek_position)
{
   int64_t output;

   if (filestream_seek_cb)
      output = filestream_seek_cb(stream->hfile, offset, seek_position);
   else
      output = retro_vfs_file_seek_impl(
            (libretro_vfs_implementation_file*)stream->hfile,
            offset, seek_position);

   if (output == VFS_ERROR_RETURN_VALUE)
      stream->err_flag = true;
   else
      /* A successful positioning call satisfies the update-stream
       * transition rule in both directions. */
      stream->last_io = FILESTREAM_LAST_IO_NONE;

   return output;
}

int64_t filestream_seek(RFILE *stream, int64_t offset, int seek_position)
{
   if (stream && stream->rbuf_len != 0)
   {
      int64_t output;
      int64_t adjusted = offset;

      /* The underlying handle sits past the logical position by the
       * unconsumed lookahead; a relative seek must be taken from the
       * logical position. */
      if (seek_position == RETRO_VFS_SEEK_POSITION_CURRENT)
      {
         int64_t unread = (int64_t)(stream->rbuf_len - stream->rbuf_pos);
         if (offset < INT64_MIN + unread)
         {
            stream->err_flag = true;
            return VFS_ERROR_RETURN_VALUE;
         }
         adjusted -= unread;
      }

      output = filestream_raw_seek(stream, adjusted, seek_position);

      /* Every successful seek drops the lookahead rather than trying
       * to serve targets inside it: matching stdio, where fseek()
       * discards the read buffer, keeps rewind-and-reread of
       * synthetic files (procfs/sysfs pollers) returning fresh
       * bytes instead of cached ones.  On failure the underlying
       * position is unchanged, so the lookahead is still valid and
       * the logical position observably does not move. */
      if (output != VFS_ERROR_RETURN_VALUE)
      {
         stream->rbuf_pos = 0;
         stream->rbuf_len = 0;
      }
      return output;
   }

   return filestream_seek_empty(stream, offset, seek_position);
}

int filestream_eof(RFILE *stream)
{
   return filestream_tell(stream) == filestream_get_size(stream) ? EOF : 0;
}

static int64_t filestream_raw_tell(RFILE *stream)
{
   int64_t output;

   if (filestream_tell_cb)
      output = filestream_tell_cb(stream->hfile);
   else
      output = retro_vfs_file_tell_impl(
            (libretro_vfs_implementation_file*)stream->hfile);

   if (output == VFS_ERROR_RETURN_VALUE)
      stream->err_flag = true;

   return output;
}

int64_t filestream_tell(RFILE *stream)
{
   /* While the lookahead is active the logical position is tracked
    * here, a fill-time snapshot plus consumed bytes; no VFS call. */
   if (stream && stream->rbuf_len != 0)
      return stream->rbuf_file_off + (int64_t)stream->rbuf_pos;
   return filestream_raw_tell(stream);
}

void filestream_rewind(RFILE *stream)
{
   if (!stream)
      return;
   filestream_seek(stream, 0L, RETRO_VFS_SEEK_POSITION_START);
   stream->err_flag = false;
}

/* Keep the write state on failure so a retry (including a view
 * falling back to a read) must still synchronize the handle. */
static INLINE bool filestream_prepare_read(RFILE *stream)
{
   if (stream->last_io == FILESTREAM_LAST_IO_READ)
      return true;
   if (stream->last_io == FILESTREAM_LAST_IO_WRITE
         && filestream_raw_seek(stream, 0,
            RETRO_VFS_SEEK_POSITION_CURRENT) == VFS_ERROR_RETURN_VALUE)
      return false;
   stream->last_io = FILESTREAM_LAST_IO_READ;
   return true;
}

static INLINE int64_t filestream_backend_read(
      struct retro_vfs_file_handle *handle, void *s, int64_t len)
{
   if (filestream_read_cb)
      return filestream_read_cb(handle, s, len);
   return retro_vfs_file_read_impl(
         (libretro_vfs_implementation_file*)handle, s, len);
}

static int64_t filestream_raw_read(RFILE *stream, void *s, int64_t len)
{
   int64_t output;

   if (!filestream_prepare_read(stream))
      return -1;

   output = filestream_backend_read(stream->hfile, s, len);
   /* Reject both negative results and counts beyond the request. */
   if ((uint64_t)output > (uint64_t)len)
   {
      stream->err_flag = true;
      return -1;
   }

   return output;
}

int64_t filestream_read(RFILE *stream, void *s, int64_t len)
{
   if (!stream)
      return -1;
   if (len <= 0)
   {
      if (!len)
         return 0;
      stream->err_flag = true;
      return -1;
   }
   if (stream->rbuf_pos < stream->rbuf_len)
   {
      int64_t rest;
      size_t drained = stream->rbuf_len - stream->rbuf_pos;
      const uint8_t *span = stream->rbuf + stream->rbuf_pos;

      if ((uint64_t)len < drained)
      {
         memcpy(s, span, (size_t)len);
         stream->rbuf_pos += (size_t)len;
         return len;
      }
      memcpy(s, span, drained);
      stream->rbuf_pos = stream->rbuf_len = 0;
      if ((int64_t)drained == len)
         return len;

      /* err_flag is set by the raw read on failure; having already
       * moved bytes to the caller, report the short count the way a
       * partially satisfied stdio read would. */
      if ((rest = filestream_raw_read(stream,
                  (uint8_t*)s + drained, len - (int64_t)drained)) < 0)
         return (int64_t)drained;
      return (int64_t)drained + rest;
   }
   return filestream_raw_read(stream, s, len);
}

int filestream_flush(RFILE *stream)
{
   int output;

   /* Match stdio fflush() on an update stream: synchronize the
    * underlying position with the logical one. */
   if (!stream || !filestream_rbuf_discard(stream, false))
      return -1;

   if (filestream_flush_cb)
      output = filestream_flush_cb(stream->hfile);
   else
      output = retro_vfs_file_flush_impl(
            (libretro_vfs_implementation_file*)stream->hfile);

   if (output == VFS_ERROR_RETURN_VALUE)
      stream->err_flag = true;
   else if (stream)
      /* A flush also satisfies the update-stream transition rule. */
      stream->last_io = FILESTREAM_LAST_IO_NONE;

   return output;
}

int filestream_sync(RFILE *stream)
{
   if (!stream)
      return -1;
   /* The VFS interface has no sync. */
   if (filestream_open_cb)
      return 0;
   /* As filestream_flush() */
   if (!filestream_rbuf_discard(stream, false))
      return -1;
   if (retro_vfs_file_sync_impl(
            (libretro_vfs_implementation_file*)stream->hfile) != 0)
   {
      stream->err_flag = true;
      return -1;
   }
   stream->last_io = FILESTREAM_LAST_IO_NONE;
   return 0;
}

RFILE *filestream_open_for_sync(const char *path)
{
   RFILE *file = filestream_open(path,
         RETRO_VFS_FILE_ACCESS_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
#ifndef _WIN32
   /* Some SAF providers hand out no "rw" descriptor. fsync() needs no
    * write access; FlushFileBuffers() does. A frontend VFS has no sync,
    * so there the refusal stands. */
   if (!file && !filestream_open_cb)
      file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
#endif
   return file;
}

int filestream_delete(const char *path)
{
   if (filestream_remove_cb)
      return filestream_remove_cb(path);

   return retro_vfs_file_remove_impl(path);
}

int filestream_rename(const char *old_path, const char *new_path)
{
   if (filestream_rename_cb)
      return filestream_rename_cb(old_path, new_path);

   return retro_vfs_file_rename_impl(old_path, new_path);
}

static INLINE int64_t filestream_backend_write(
      struct retro_vfs_file_handle *handle, const void *data, int64_t len)
{
   if (filestream_write_cb)
      return filestream_write_cb(handle, data, len);
   return retro_vfs_file_write_impl(
         (libretro_vfs_implementation_file*)handle, data, len);
}

/* For fresh write-only handles or the remainder of an existing write.
 * Only a caller retaining the stream needs its error flag updated. */
static INLINE bool filestream_write_all(struct retro_vfs_file_handle *dst,
      const uint8_t *p, int64_t n, bool *err_flag)
{
   for (;;)
   {
      int64_t written = filestream_backend_write(dst, p, n);
      if (written == n)
         return true;
      if (written <= 0 || written > n)
      {
         if (err_flag && written == VFS_ERROR_RETURN_VALUE)
            *err_flag = true;
         return false;
      }
      p += written;
      n -= written;
   }
}

static INLINE int64_t filestream_forward_view(
      struct retro_vfs_file_handle *handle, int64_t want, const uint8_t **ptr);

/* When the VFS copy operation is unavailable, lend source spans to
 * the destination until a regular read is needed. */
static int filestream_copy_loop(const char *src, const char *dst)
{
   char    stack_buf[1024];
   char   *buf     = NULL;
   char   *scratch = stack_buf;
   size_t  buf_len = 256 * 1024;
   uint64_t lent = 0;
   int64_t n;
   int     ret     = -1;
   struct retro_vfs_file_handle *fp_src = NULL;
   struct retro_vfs_file_handle *fp_dst = NULL;
   const uint8_t *span = NULL;
   const char *slash;

   /* Only the parent needs a writable copy. A bare filename already
    * targets the current directory, even when it is a single byte. */
   if (strlen(dst) >= PATH_MAX_LENGTH)
      return -1;
   if ((slash = find_last_slash(dst)) != NULL)
   {
      size_t dir_len = (size_t)(slash - dst) + 1;
      if (dir_len >= sizeof(stack_buf))
      {
         if (!(buf = (char*)malloc(dir_len + 1)))
            return -1;
         scratch = buf;
      }
      memcpy(scratch, dst, dir_len);
      scratch[dir_len] = '\0';
      if (!path_is_directory(scratch))
         path_mkdir(scratch);
   }

   fp_src = filestream_backend_open(src, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
   if (!fp_src)
      goto end;
   fp_dst = filestream_backend_open(dst, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
   if (!fp_dst)
      goto end;

   /* Only touch fp_dst until it has consumed the entire span. */
   while ((n = filestream_forward_view(fp_src, buf_len, &span)) > 0)
   {
      if (!span || n > (int64_t)buf_len
            || !filestream_write_all(fp_dst, span, n, NULL))
         goto end;
      lent += (uint64_t)n;
      span = NULL;
   }
   if (n < 0)
   {
      /* A frontend handle need not be a native file. Use the size
       * only to choose scratch space, never to bound the copy. */
      int64_t size = filestream_open_cb && !filestream_size_cb
         ? -1 : filestream_backend_size(fp_src);
      /* After lending, probe with the stack buffer if the size is
       * unknown or already exhausted. The stream may still have data. */
      if (lent)
         size = size > 0 && (uint64_t)size > lent
              ? size - (int64_t)lent : (int64_t)sizeof(stack_buf);
      if (size < 0)
         size = sizeof(stack_buf);
      else if ((uint64_t)size >= buf_len)
         size = -1;
      for (;;)
      {
         size_t capacity = size < 0 ? buf_len : (size_t)size;
         scratch = stack_buf;
         if (capacity <= sizeof(stack_buf))
         {
            /* A short read can exceed a stale hint even when the
             * entire remainder fits in this window. */
            capacity = sizeof(stack_buf);
            size     = sizeof(stack_buf);
         }
         else
         {
            char *bulk = buf ? (char*)realloc(buf, capacity)
                             : (char*)malloc(capacity);
            if (bulk)
               scratch = buf = bulk;
            else
            {
               capacity = sizeof(stack_buf);
               size = -1;
            }
         }

         while ((n = filestream_backend_read(fp_src, scratch, capacity)) > 0)
         {
            if ((uint64_t)n > capacity
                  || !filestream_write_all(fp_dst,
                     (const uint8_t*)scratch, n, NULL))
               goto end;
            /* A negative size disables further growth. Only
             * count down while a smaller size hint is in effect. */
            if (size >= 0 && (size -= n) < 0)
               break;
         }
         if (n <= 0)
            break;
      }
   }
   ret = (n < 0) ? -1 : 0;

end:
   if (fp_src && filestream_backend_close(fp_src) != 0)
      ret = -1;
   if (fp_dst)
   {
      if (filestream_backend_close(fp_dst) != 0)
         ret = -1;
      if (ret != 0)
         filestream_delete(dst);
   }
   if (buf)
      free(buf);
   return ret;
}

struct retro_vfs_copy_handle *filestream_copy_begin(
      const char *src, const char *dst, unsigned flags)
{
   if (filestream_copy_begin_cb)
      return filestream_copy_begin_cb(src, dst, flags);
   if (filestream_copy_unavailable)
      return NULL;
   return retro_vfs_copy_begin_impl(src, dst, flags);
}

int filestream_copy_step(struct retro_vfs_copy_handle *handle,
      int64_t max_bytes, int64_t *bytes_done, int64_t *bytes_total)
{
   if (filestream_copy_step_cb)
      return filestream_copy_step_cb(handle, max_bytes, bytes_done, bytes_total);
   if (filestream_copy_unavailable)
      return RETRO_VFS_COPY_FAILED;
   return retro_vfs_copy_step_impl(handle, max_bytes, bytes_done, bytes_total);
}

int filestream_copy_close(struct retro_vfs_copy_handle *handle)
{
   if (filestream_copy_close_cb)
      return filestream_copy_close_cb(handle);
   if (filestream_copy_unavailable)
      return -1;
   return retro_vfs_copy_close_impl(handle);
}

/* Pre-v5 helper, kept for its existing callers.  Blocks by design;
 * new code uses filestream_copy_begin/poll/close. */
/* The VFS copy, run to the end: the platform's own primitive where
 * there is one (copy_file_range, clonefile), so the bytes never enter
 * user space.  Returns 1 when copied, -1 when the copy failed, and 0
 * when it could not start: no VFS v5 behind a core, or a target that
 * cannot be removed to make way (on Windows, one that another process
 * holds open), which the loop may still write in place. */
static int filestream_copy_vfs(const char *src, const char *dst)
{
   int status;
   struct retro_vfs_copy_handle *h = filestream_copy_begin(src, dst,
         RETRO_VFS_COPY_OVERWRITE);
   if (!h)
      return 0;
   do
   {
      status = filestream_copy_step(h, (int64_t)1 << 40, NULL, NULL);
   } while (status == RETRO_VFS_COPY_RUNNING);
   return filestream_copy_close(h) == 0 ? 1 : -1;
}

int filestream_copy(const char *src, const char *dst)
{
   int ret;
   if (!src || !*src || !dst || !*dst || string_is_equal(src, dst))
      return -1;
   if (!path_is_valid(src) || path_is_directory(src) || path_is_directory(dst))
      return -1;
   if ((ret = filestream_copy_vfs(src, dst)) != 0)
      return ret > 0 ? 0 : -1;
   return filestream_copy_loop(src, dst);
}

static INLINE int64_t filestream_backend_view(
      struct retro_vfs_file_handle *handle, int64_t len, const uint8_t **ptr)
{
   if (!filestream_read_cb)
      return retro_vfs_file_view_impl(
            (libretro_vfs_implementation_file*)handle, (uint64_t)len, ptr);
   return filestream_view_cb ? filestream_view_cb(handle, (uint64_t)len, ptr) : -1;
}

static int64_t filestream_mapped_view(RFILE *stream, int64_t len,
      const uint8_t **ptr);

/* Copy and comparison inputs move forward without lookahead.
 * Adapt a frontend mapping to the regular cursor logic on demand. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int64_t filestream_forward_mapped(struct retro_vfs_file_handle *handle,
      int64_t want, const uint8_t **ptr)
{
   RFILE cursor;
   filestream_attach(&cursor, handle, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   return filestream_mapped_view(&cursor, want, ptr);
}

static INLINE int64_t filestream_forward_view(
      struct retro_vfs_file_handle *handle,
      int64_t want, const uint8_t **ptr)
{
   bool frontend = filestream_read_cb != NULL;
   int64_t got = filestream_backend_view(handle, want, ptr);
   if (got < 0 && frontend && filestream_mapped_ptr_cb)
      return filestream_forward_mapped(handle, want, ptr);
   return got;
}

static INLINE int64_t filestream_compare_span(
      struct retro_vfs_file_handle *file, int64_t want,
      uint8_t *buf, const uint8_t **ptr)
{
   int64_t got;
   if ((uint64_t)want > SIZE_MAX)
      want = (int64_t)SIZE_MAX;
   /* The previous span points at this side's scratch once lending
    * stops. Keep reading that handle without probing again. */
   got = *ptr == buf ? -1 : filestream_forward_view(file, want, ptr);
   if (got < 0)
   {
      if (want > FILESTREAM_MATCHES_BUF_WINDOW)
         want = FILESTREAM_MATCHES_BUF_WINDOW;
      got = filestream_backend_read(file, buf, want);
      *ptr = buf;
   }
   return got > 0 && got <= want && *ptr ? got : -1;
}

/* Keep both scratch windows off the stack while both files lend.
 * A negative count means that handle already declined this loan. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int filestream_compare_windows(
      struct retro_vfs_file_handle *src, struct retro_vfs_file_handle *dst,
      int64_t left,
      const uint8_t *a, int64_t n, const uint8_t *b, int64_t m)
{
   uint8_t buf_src[FILESTREAM_MATCHES_BUF_WINDOW];
   uint8_t buf_dst[FILESTREAM_MATCHES_BUF_WINDOW];
   const uint8_t *pa, *pb;

   /* Keep the original span pointers as lending state. Only refill
    * exhausted spans, so each reader can use its entire window. */
   if (n < 0)
      a = buf_src;
   if (m < 0)
      b = buf_dst;
   pa = a;
   pb = b;
   for (;;)
   {
      int ret;
      size_t step;
      if (n <= 0)
      {
         if ((n = filestream_compare_span(src, left, buf_src, &a)) <= 0)
            return -1;
         pa = a;
      }
      if (m <= 0)
      {
         if ((m = filestream_compare_span(dst, left, buf_dst, &b)) <= 0)
            return -1;
         pb = b;
      }
      step = (size_t)(n < m ? n : m);
      ret = memcmp(pa, pb, step);
      if (ret)
         return ret;
      left -= step;
      if (!left)
         return 0;
      pa += step;
      pb += step;
      n -= step;
      m -= step;
   }
}

/* Keep the 1 KiB window off the fully lent path. A GEKKO thread
 * has only 8 KiB of stack. Once lending stops, read from the first
 * unmatched byte without probing the same backend on every read. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int filestream_compare_read(struct retro_vfs_file_handle *handle,
      const uint8_t *mem, size_t len, bool reverse)
{
   uint8_t window[FILESTREAM_MATCHES_BUF_WINDOW];
   while (len)
   {
      size_t want = len < sizeof(window) ? len : sizeof(window);
      int64_t got = filestream_backend_read(handle, window, (int64_t)want);
      int ret;
      if (got <= 0 || (uint64_t)got > want)
         return -1;
      ret = memcmp(window, mem, (size_t)got);
      if (ret)
         return reverse ? (ret < 0 ? 1 : -1) : ret;
      mem += (size_t)got;
      len -= (size_t)got;
   }
   return 0;
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int filestream_compare_buffered(
      struct retro_vfs_file_handle *src, struct retro_vfs_file_handle *dst,
      int64_t left,
      const uint8_t *a, int64_t n, const uint8_t *b, int64_t m)
{
   /* At least one handle declined a loan. If the other lent the
    * entire remainder, only the reader needs a scratch window. */
   if (n == left)
      return filestream_compare_read(dst, a, (size_t)n, true);
   if (m == left)
      return filestream_compare_read(src, b, (size_t)m, false);
   return filestream_compare_windows(src, dst, left, a, n, b, m);
}

static int64_t filestream_compare_loan(
      struct retro_vfs_file_handle *file, int64_t want,
      const uint8_t **ptr)
{
   int64_t got;
   if ((uint64_t)want > SIZE_MAX)
      want = (int64_t)SIZE_MAX;
   *ptr = NULL;
   got = filestream_forward_view(file, want, ptr);
   return got > want || (got > 0 && !*ptr) ? 0 : got;
}

/* Consume one longer loan with successive shorter loans. Only the
 * short handle is touched until both have reached the same offset. */
static int filestream_compare_uneven(
      struct retro_vfs_file_handle *src, struct retro_vfs_file_handle *dst,
      int64_t left,
      const uint8_t *a, int64_t n, const uint8_t *b, int64_t m, bool reverse)
{
   for (;;)
   {
      const uint8_t *cursor = a;
      left -= n;
      for (;;)
      {
         int ret = memcmp(cursor, b, (size_t)m);
         if (ret)
            return reverse ? (ret < 0 ? 1 : -1) : ret;
         if (n == m)
            break;
         cursor += m;
         n -= m;
         if ((m = filestream_compare_loan(dst, n, &b)) <= 0)
         {
            a = cursor;
            left += n;
            goto fallback;
         }
      }
      if (!left)
         return 0;
      n = filestream_compare_loan(src, left, &a);
      m = filestream_compare_loan(dst, n > 0 ? n : left, &b);
      if (n <= 0 || m <= 0)
         break;
   }

fallback:
   if (!n || !m)
      return -1;
   return reverse
      ? filestream_compare_buffered(dst, src, left, b, m, a, n)
      : filestream_compare_buffered(src, dst, left, a, n, b, m);
}

int filestream_cmp(const char *src, const char *dst)
{
   int ret = -1;
   int64_t left;
   struct retro_vfs_file_handle *fp_dst = NULL;
   struct retro_vfs_file_handle *fp_src = filestream_backend_open(src,
         RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!fp_src)
      return -1;
   if ((left = filestream_backend_size(fp_src)) >= 0)
      fp_dst = filestream_backend_open(dst, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (fp_dst && left == filestream_backend_size(fp_dst))
   {
      ret = 0;
      while (left)
      {
         const uint8_t *a, *b;
         int64_t n = filestream_compare_loan(fp_src, left, &a);
         int64_t m = filestream_compare_loan(fp_dst, left, &b);
         if (!n || !m)
         {
            ret = -1;
            break;
         }
         if (n < 0 || n != m)
         {
            if (n < 0 || m < 0)
               ret = filestream_compare_buffered(fp_src, fp_dst, left,
                     a, n, b, m);
            else if (n > m)
               ret = filestream_compare_uneven(fp_src, fp_dst, left,
                     a, n, b, m, false);
            else
               ret = filestream_compare_uneven(fp_dst, fp_src, left,
                     b, m, a, n, true);
            break;
         }
         if ((ret = memcmp(a, b, (size_t)n)) != 0)
            break;
         left -= n;
      }
   }

   if (filestream_backend_close(fp_src) != 0)
      ret = -1;
   if (fp_dst && filestream_backend_close(fp_dst) != 0)
      ret = -1;
   return ret;
}

const char* filestream_get_path(RFILE *stream)
{
   if (filestream_get_path_cb)
      return filestream_get_path_cb(stream->hfile);

   return retro_vfs_file_get_path_impl(
         (libretro_vfs_implementation_file*)stream->hfile);
}

bool filestream_matches_buf(const char *path, const void *data, size_t len)
{
   const uint8_t *mem     = (const uint8_t*)data;
   bool           match   = false;
   RFILE          file;
   size_t         total   = len;

   if (!path || !*path || (len && !data) || (uint64_t)len > INT64_MAX)
      return false;

   if (!filestream_init(&file, path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS))
      return false;

   /* The cheap answer, before a byte moves.  Callers that slurped the
    * file to memcmp it were paying a full-size allocation and a
    * full-file read to learn this, and learning it last. */
   if (filestream_get_size(&file) != (int64_t)len)
      goto done;

   while (len)
   {
      const uint8_t *ptr = NULL;
      int64_t got = filestream_backend_view(file.hfile, (int64_t)len, &ptr);
      if (got < 0)
      {
         /* This private stream closes after the comparison. A complete
          * mapping can supply the suffix without a tell or seek. */
         if (filestream_read_cb && filestream_mapped_ptr_cb)
         {
            int64_t size = 0;
            ptr = filestream_mapped_ptr_cb(file.hfile, &size);
            if (ptr && size == (int64_t)total)
            {
               match = !memcmp(ptr + (total - len), mem, len);
               goto done;
            }
         }
         match = filestream_compare_read(file.hfile, mem, len, false) == 0;
         goto done;
      }
      if (!got || (uint64_t)got > len || !ptr)
         goto done;
      if ((size_t)got == len)
      {
         match = !memcmp(ptr, mem, len);
         goto done;
      }
      if (memcmp(ptr, mem, (size_t)got))
         goto done;
      mem += (size_t)got;
      len -= (size_t)got;
   }
   match = true;

done:
   if (filestream_deinit(&file) != 0)
      match = false;
   return match;
}

/* Optional extension: a VFS provider that CAN expose a mapping for
 * some of its handles (a local-first hybrid, say) registers this and
 * answers per handle; NULL from the callback means unmapped, same as
 * everywhere else. Without a registration, an installed VFS keeps the
 * conservative answer below. */
void filestream_set_mapped_ptr_cb(filestream_mapped_ptr_cb_t cb)
{
   filestream_mapped_ptr_cb = cb;
}

static filestream_prefetch_cb_t filestream_prefetch_cb;

void filestream_set_prefetch_cb(filestream_prefetch_cb_t cb)
{
   filestream_prefetch_cb = cb;
}

void filestream_prefetch(RFILE *stream, uint64_t offset, uint64_t len)
{
   if (!stream || !stream->hfile)
      return;
   /* no such request in the libretro VFS interface */
   if (filestream_read_cb)
   {
      if (filestream_prefetch_cb)
         filestream_prefetch_cb(stream->hfile, offset, len);
      return;
   }
   retro_vfs_file_prefetch_impl(
         (libretro_vfs_implementation_file*)stream->hfile, offset, len);
}

const uint8_t *filestream_get_mapped_ptr(RFILE *stream, int64_t *len)
{
   if (len)
      *len = 0;
   if (!stream)
      return NULL;
   if (filestream_read_cb)
   {
      if (filestream_mapped_ptr_cb)
         return filestream_mapped_ptr_cb(stream->hfile, len);
      /* A v7 frontend lends its mapping of a file opened to be mapped,
       * the one its open made; any other stream, or an older frontend,
       * has none this side of the callbacks. */
      if (stream->map_hint && filestream_map_cb)
         return filestream_map_cb(stream->hfile, len);
      return NULL;
   }
   return retro_vfs_file_get_mapped_ptr_impl(
         (libretro_vfs_implementation_file*)stream->hfile, len);
}

#if defined(__GNUC__) && (__GNUC__ >= 4)
__attribute__((noinline))
#endif
static int64_t filestream_mapped_view(RFILE *stream, int64_t len,
      const uint8_t **ptr)
{
   /* a frontend's mapping, which starts at the start of the file */
   int64_t        mlen = 0;
   int64_t        pos;
   const uint8_t *map;
   map = filestream_mapped_ptr_cb
      ? filestream_mapped_ptr_cb(stream->hfile, &mlen) : NULL;
   if (!map || (pos = filestream_raw_tell(stream)) < 0 || pos >= mlen)
      return -1;
   if (len > mlen - pos)
      len = mlen - pos;
   if (filestream_raw_seek(stream, pos + len,
            RETRO_VFS_SEEK_POSITION_START) < 0)
      return -1;
   *ptr = map + pos;
   return len;
}

int64_t filestream_view(RFILE *stream, int64_t len, const uint8_t **ptr)
{
   if (!stream || !ptr || len < 0)
      return -1;
   if (!len)
      return 0;

   if (stream->rbuf_pos < stream->rbuf_len)
   {
      size_t n = stream->rbuf_len - stream->rbuf_pos;
      if ((uint64_t)len < (uint64_t)n)
         n = (size_t)len;
      *ptr              = stream->rbuf + stream->rbuf_pos;
      stream->rbuf_pos += n;
      /* emptied, it is refilled only by the next gets/getc */
      if (stream->rbuf_pos == stream->rbuf_len)
      {
         stream->rbuf_pos = 0;
         stream->rbuf_len = 0;
      }
      return (int64_t)n;
   }

   if (!filestream_prepare_read(stream))
      return -1;

   {
      bool frontend = filestream_read_cb != NULL;
      int64_t got = filestream_backend_view(stream->hfile, len, ptr);
      if (!frontend || got >= 0 || !filestream_mapped_ptr_cb)
         return got;
   }
   return filestream_mapped_view(stream, len, ptr);
}

/* A successful rewind also satisfies the update-stream transition.
 * Without unread bytes, a read still needs a positioning call. */
static INLINE bool filestream_prepare_write(RFILE *stream)
{
   /* Only a read can populate lookahead after a successful write. */
#if defined(__GNUC__) && (__GNUC__ >= 4)
   if (__builtin_expect(stream->last_io == FILESTREAM_LAST_IO_WRITE, 1))
#else
   if (stream->last_io == FILESTREAM_LAST_IO_WRITE)
#endif
      return true;
   if (!filestream_rbuf_discard(stream, true))
      return false;
   stream->last_io = FILESTREAM_LAST_IO_WRITE;
   return true;
}

int64_t filestream_write(RFILE *stream, const void *s, int64_t len)
{
   int64_t output;

   if (!stream)
      return -1;
   /* Validate before synchronizing an update stream's lookahead. */
   if (len <= 0)
   {
      if (!len)
         return 0;
      stream->err_flag = true;
      return -1;
   }
   if (!filestream_prepare_write(stream))
      return -1;

   output = filestream_backend_write(stream->hfile, s, len);
   if ((uint64_t)output > (uint64_t)len)
   {
      stream->err_flag = true;
      return -1;
   }

   return output;
}

const uint8_t *filestream_map(RFILE *stream, int64_t *len)
{
   if (len)
      *len = 0;
   if (!stream)
      return NULL;
   if (filestream_read_cb)
      return filestream_map_cb ? filestream_map_cb(stream->hfile, len) : NULL;
   return retro_vfs_file_map_impl(
         (libretro_vfs_implementation_file*)stream->hfile, len);
}

bool filestream_identity(RFILE *stream, struct retro_vfs_file_identity *id)
{
   if (!id)
      return false;
   memset(id, 0, sizeof(*id));
   if (!stream)
      return false;
   if (filestream_read_cb)
      return filestream_identity_cb
         && filestream_identity_cb(stream->hfile, id);
   return retro_vfs_file_identity_impl(
         (libretro_vfs_implementation_file*)stream->hfile, id);
}

int filestream_stat_identity(const char *path,
      struct retro_vfs_file_identity *id)
{
   if (!id)
      return -1;
   memset(id, 0, sizeof(*id));
   if (filestream_read_cb)
      return filestream_stat_identity_cb
         ? filestream_stat_identity_cb(path, id) : -1;
   return retro_vfs_stat_identity_impl(path, id);
}

bool filestream_volume(RFILE *stream, unsigned want,
      struct retro_vfs_volume *vol)
{
   if (!vol)
      return false;
   memset(vol, 0, sizeof(*vol));
   if (!stream)
      return false;
   if (filestream_read_cb)
      return filestream_volume_cb
         && filestream_volume_cb(stream->hfile, want, vol);
   return retro_vfs_file_volume_impl(
         (libretro_vfs_implementation_file*)stream->hfile, want, vol);
}

int filestream_stat_volume(const char *path, unsigned want,
      struct retro_vfs_volume *vol)
{
   if (!vol)
      return -1;
   memset(vol, 0, sizeof(*vol));
   if (filestream_read_cb)
      return filestream_stat_volume_cb
         ? filestream_stat_volume_cb(path, want, vol) : -1;
   return retro_vfs_stat_volume_impl(path, want, vol);
}

size_t filestream_verity_measure(RFILE *stream, uint8_t *digest, size_t cap)
{
   if (!stream || !digest)
      return 0;
   if (filestream_read_cb)
      return filestream_verity_measure_cb
         ? filestream_verity_measure_cb(stream->hfile, digest, cap) : 0;
   return retro_vfs_file_verity_measure_impl(
         (libretro_vfs_implementation_file*)stream->hfile, digest, cap);
}

int filestream_verity_enable(RFILE *stream)
{
   if (!stream)
      return -1;
   if (filestream_read_cb)
      return filestream_verity_enable_cb
         ? filestream_verity_enable_cb(stream->hfile) : 0;
   return retro_vfs_file_verity_enable_impl(
         (libretro_vfs_implementation_file*)stream->hfile);
}

int64_t filestream_read_at(RFILE *stream, void *data, int64_t len,
      int64_t offset)
{
   if (!stream || len < 0)
      return -1;
   /* The file itself, at the offset: the stream's position, its
    * read-ahead and its last operation are not touched, which is what
    * lets several threads call this at once */
   if (filestream_read_cb)
      return filestream_read_at_cb
         ? filestream_read_at_cb(stream->hfile, data, (uint64_t)len, offset)
         : -1;
   return retro_vfs_file_read_at_impl(
         (libretro_vfs_implementation_file*)stream->hfile,
         data, (uint64_t)len, offset);
}

int64_t filestream_write_at(RFILE *stream, const void *data, int64_t len,
      int64_t offset)
{
   if (!stream || len < 0)
      return -1;
   if (filestream_write_cb)
      return filestream_write_at_cb
         ? filestream_write_at_cb(stream->hfile, data, (uint64_t)len, offset)
         : -1;
   return retro_vfs_file_write_at_impl(
         (libretro_vfs_implementation_file*)stream->hfile,
         data, (uint64_t)len, offset);
}

int64_t filestream_writev(RFILE *stream,
      const struct retro_vfs_span *spans, size_t count)
{
   int64_t output = 0;
   retro_vfs_write_t write_cb;

   if (!stream || (count && !spans))
      return -1;

   /* Empty spans must not force a read-to-write transition. */
   while (count && !spans->len)
   {
      spans++;
      count--;
   }
   if (!count)
      return 0;

#if SIZE_MAX > INT64_MAX
   if (spans->len > INT64_MAX)
      goto error;
#endif
   if (count == 1)
      return filestream_write(stream, spans->data, (int64_t)spans->len);

   if (!filestream_prepare_write(stream))
      return -1;

   write_cb = filestream_write_cb;
   if (!write_cb)
   {
      output = retro_vfs_file_writev_impl(
            (libretro_vfs_implementation_file*)stream->hfile, spans, count);
      if (output == VFS_ERROR_RETURN_VALUE)
         stream->err_flag = true;
      return output;
   }

   /* A core's VFS has no gathered write. Stop at the first short
    * piece and preserve the completed prefix on a backend error. */
   for (; count; count--, spans++)
   {
      int64_t one;
      size_t len = spans->len;
      if (!len)
         continue;
      if (len > (uint64_t)(INT64_MAX - output))
         goto error;
      one = write_cb(stream->hfile, spans->data, len);
      if ((uint64_t)one != len)
      {
         if ((uint64_t)one > len)
            goto error;
         return output + one;
      }
      output += one;
   }
   return output;

error:
   stream->err_flag = true;
   return output ? output : -1;
}

int filestream_putc(RFILE *stream, int c)
{
   char c_char = (char)c;
   if (!stream)
      return EOF;
   return filestream_write(stream, &c_char, 1) == 1
      ? (int)(unsigned char)c
      : EOF;
}

#define FILESTREAM_PRINTF_CAP 1024

/* Reformat only when a line outgrows the reusable buffer. Leave
 * some slack for gradually increasing lines, bounded for large ones. */
#if defined(__GNUC__) && (__GNUC__ >= 4)
__attribute__((noinline))
#endif
static int filestream_printf_grow(RFILE *stream, const char *format,
      va_list args, int len)
{
   size_t cap = (size_t)len + 1;
   size_t extra = stream->pbuf_cap / 2;
   char *grown;
   if (extra > 65536)
      extra = 65536;
   if (cap < stream->pbuf_cap + extra)
      cap = stream->pbuf_cap + extra;
   if (!(grown = (char*)malloc(cap)))
      return -1;
   free(stream->pbuf);
   stream->pbuf = grown;
   stream->pbuf_cap = cap;
   return vsnprintf(grown, cap, format, args) == len ? len : -1;
}

#if defined(__GNUC__) && (__GNUC__ >= 4)
__attribute__((noinline))
#endif
static int filestream_printf_retry(RFILE *stream, int len, int64_t written)
{
   if (written <= 0 || written > len)
      return -1;
   return filestream_write_all(stream->hfile,
         (const uint8_t*)stream->pbuf + written, len - written,
         &stream->err_flag) ? len : -1;
}

int filestream_vprintf(RFILE *stream, const char* format, va_list args)
{
   va_list args_copy;
   int     _len;
   int64_t written;

   if (!stream)
      return -1;
   if (!stream->pbuf)
   {
      if (!(stream->pbuf = (char*)malloc(FILESTREAM_PRINTF_CAP)))
         return -1;
      stream->pbuf_cap = FILESTREAM_PRINTF_CAP;
   }

#ifdef __va_copy
   __va_copy(args_copy, args);
#else
   va_copy(args_copy, args);
#endif
   _len = vsnprintf(stream->pbuf, stream->pbuf_cap, format, args);
   if (_len > 0 && (size_t)_len >= stream->pbuf_cap)
      _len = filestream_printf_grow(stream, format, args_copy, _len);
   va_end(args_copy);
   if (_len <= 0)
      return _len < 0 ? -1 : 0;
   written = filestream_write(stream, stream->pbuf, _len);
   if (written == _len)
      return _len;
   return filestream_printf_retry(stream, _len, written);
}

int filestream_printf(RFILE *stream, const char* format, ...)
{
   va_list vl;
   int ret;
   va_start(vl, format);
   ret = filestream_vprintf(stream, format, vl);
   va_end(vl);
   return ret;
}

int filestream_error(RFILE *stream)
{
   return (stream && stream->err_flag);
}

static INLINE int filestream_deinit(RFILE *stream)
{
   int output = filestream_backend_close(stream->hfile);

   /* VFS close consumes the handle even on failure (VFS API v1). */
   if (stream->rbuf)
      free(stream->rbuf);
   if (stream->pbuf)
      free(stream->pbuf);
   return output;
}

int filestream_close(RFILE *stream)
{
   int output = filestream_deinit(stream);
   free(stream);

   return output;
}

/* Read an already-open stream to EOF, growing the buffer as it goes.
 *
 * For the path below that sizes its allocation from
 * filestream_get_size(), a file reporting zero bytes yields a zero-
 * byte read - so procfs, whose entries all stat as size 0, came back
 * as an empty string *and a success return*.  Callers cannot tell
 * that from a genuinely empty file, and did not: the /proc/apm
 * battery probe, the /proc/modules sg check in cdrom.c and the
 * dingux /proc/jz/battery reader all silently saw nothing.  (Which
 * is also why mem_stats.c reads /proc/meminfo through a raw open()
 * and read() rather than this helper.)
 *
 * A stat size is a hint, not a contract - synthetic filesystems have
 * no length until they are read, and a growing file's is stale the
 * moment it is taken - so when there is no usable hint, read until
 * the stream says stop.  Returns bytes read, or -1.
 */
static int64_t filestream_read_file_to_eof(RFILE *file, void **buf)
{
   /* Keep a cache line of slack at each growth step so a page-aligned
    * payload can reach EOF without doubling just for the terminator. */
   const size_t slack = 64;
   size_t   cap  = 4096 + slack;
   size_t   used = 0;
   char    *data = (char*)malloc(cap);

   if (!data)
      return -1;

   for (;;)
   {
      /* Read through the terminator slot. Only grow if a real byte
       * occupies it, so a page ending at EOF needs no reallocation. */
      size_t want = cap - used;
      int64_t got;
      if (want > FILESTREAM_BULK_READ_MAX)
         want = FILESTREAM_BULK_READ_MAX;
      got = filestream_backend_read(file->hfile, data + used, (int64_t)want);
      if (got < 0 || (uint64_t)got > want)
      {
         free(data);
         return -1;
      }
      if (!got)
         break;
      used += (size_t)got;
      if (used == cap)
      {
         char *tmp;
         size_t next = cap < 16384 ? 16384 + slack : cap + (cap - slack);
         if (next <= cap || (uint64_t)next > INT64_MAX
               || !(tmp = (char*)realloc(data, next)))
         {
            free(data);
            return -1;
         }
         data = tmp;
         cap  = next;
      }
   }

   *buf = data;
   return (int64_t)used;
}

int64_t filestream_read_file(const char *path, void **buf, int64_t *len)
{
   /* The bytes go straight into storage the caller keeps. */
   return filestream_read_file_or_map(path, buf, len,
         RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK, NULL);
}

int64_t filestream_read_file_or_map(const char *path, void **buf, int64_t *len,
      unsigned hints, RFILE **mapped)
{
   /* This private read-only stream never fills lookahead or changes
    * direction. Both size paths can read directly from the backend. */
   RFILE file;
   int64_t ret              = 0;
   int64_t content_buf_size = 0;
   void *content_buf        = NULL;
#if defined(VFS_DESCRIPTOR_READ_ALIGN)
   size_t content_buf_cap   = 0;
#endif

   if (mapped)
      *mapped = NULL;
   if (!filestream_init(&file, path, RETRO_VFS_FILE_ACCESS_READ, hints))
   {
      *buf = NULL;
      return 0;
   }

   if ((content_buf_size = filestream_get_size(&file)) < 0)
      goto error;

   /* Only lend a complete, nonempty view. Otherwise read the same
    * stream, including when a loose file overrides an archive entry. */
   if (mapped && content_buf_size > 0 && (uint64_t)content_buf_size <= SIZE_MAX)
   {
      int64_t size = 0;
      const uint8_t *view = filestream_get_mapped_ptr(&file, &size);
      if (view && size == content_buf_size)
      {
         /* The VFS handle owns the mapping. Transfer it to a persistent
          * wrapper only when the loan outlives this call. */
         RFILE *owner = (RFILE*)malloc(sizeof(*owner));
         if (!owner)
            goto error;
         filestream_attach(owner, file.hfile, RETRO_VFS_FILE_ACCESS_READ, hints);
         *mapped = owner;
         *buf    = (void*)view;
         if (len)
            *len = size;
         return 1;
      }
   }

   /* No usable size hint: read to EOF instead of trusting the zero.
    * See filestream_read_file_to_eof() above.
    *
    * A zero here is one of three things: a genuinely empty file, a
    * stream whose length is not known in advance (procfs and the
    * like), or a directory - which opens and seeks like a file on
    * every platform checked and then yields nothing.  Only the last
    * is an error, and nothing about the bytes distinguishes it from
    * the first, so it costs one stat.  Paid only on this branch: a
    * file with a size never reaches it, which is every read on the
    * paths that matter for throughput. */
   if (content_buf_size == 0)
   {
      if (path_is_directory(path))
         goto error;

      if ((ret = filestream_read_file_to_eof(&file, &content_buf)) < 0)
         goto error;

      goto finish;
   }

   /* Reject sizes that would not survive the cast to size_t for
    * the malloc below.  Pre-patch the only check here was a
    * tautological '(int64_t)(uint64_t)X != X' (which is false
    * for any positive int64_t), and on 32-bit hosts any file
    * larger than ~4 GiB silently truncated through (size_t),
    * the malloc was undersized, and the filestream_read below
    * overran it.
    *
    * The '+ 1' for the terminator is done in the unsigned domain and
    * only after the bound is known to hold.  It used to sit inside
    * the malloc argument as '(size_t)(content_buf_size + 1)', where
    * the addition happens in int64_t first: a size of INT64_MAX
    * overflows there, which is undefined behaviour rather than a
    * large number.  That is not hypothetical - opening a directory
    * succeeds on Linux through both fopen() and open(), and seeking
    * to its end reports exactly INT64_MAX, so any caller that hands
    * this function a path that turns out to be a directory reaches
    * it.  See FILESTREAM_READ_FILE_MAX above for why such a size is
    * refused here rather than left for malloc() to decline. */
   if (     content_buf_size < 0
         || (uint64_t)content_buf_size >= (uint64_t)((size_t)-1)
         || (uint64_t)content_buf_size >  FILESTREAM_READ_FILE_MAX)
      goto error;

#if defined(VFS_DESCRIPTOR_READ_ALIGN)
   /* Whole lines from a line boundary, with a line past them for the
    * terminator, so each request below can ask for whole lines and
    * the read lands in place. memalign()ed storage is what free()
    * takes on the targets that set this. */
   content_buf_cap = (((size_t)content_buf_size + VFS_DESCRIPTOR_READ_ALIGN - 1)
         & ~(size_t)(VFS_DESCRIPTOR_READ_ALIGN - 1)) + VFS_DESCRIPTOR_READ_ALIGN;
   if (!(content_buf = memalign(VFS_DESCRIPTOR_READ_ALIGN, content_buf_cap)))
      goto error;
#else
   if (!(content_buf = malloc((size_t)content_buf_size + 1)))
      goto error;
#endif

   /* Read in a loop rather than trusting a single call to satisfy the
    * whole request.  A read is permitted to come up short and try
    * again: fread() loops internally so the buffered path always did
    * return the full count, but a descriptor-backed one - which is
    * what the hint above now selects - hands back whatever read(2)
    * gave it, and a frontend-supplied VFS may do anything at all.
    * The single call this replaces then returned a buffer holding
    * fewer bytes than the file, with nothing to distinguish it from a
    * complete read of a shorter file.
    *
    * Requests are capped so no single read exceeds what a platform's
    * count argument can express: read(2) takes a size_t on POSIX but
    * _read() takes an unsigned int on Windows and returns int, so a
    * >2 GiB request there fails outright instead of coming up short.
    *
    * A genuinely short *file* - one truncated between the size query
    * and the read - still succeeds with the byte count it had, which
    * is what this function has always done. */
   while (ret < content_buf_size)
   {
      int64_t want = content_buf_size - ret;
      int64_t got;

      if (want > FILESTREAM_BULK_READ_MAX)
         want = FILESTREAM_BULK_READ_MAX;
#if defined(VFS_DESCRIPTOR_READ_ALIGN)
      /* Up to the next whole line: the file ends inside it and the
       * read stops there. The terminator's line stays out of reach. */
      want = (want + VFS_DESCRIPTOR_READ_ALIGN - 1)
            & ~(int64_t)(VFS_DESCRIPTOR_READ_ALIGN - 1);
      if ((uint64_t)want > (uint64_t)(content_buf_cap
               - VFS_DESCRIPTOR_READ_ALIGN) - (uint64_t)ret)
         want = (int64_t)(content_buf_cap - VFS_DESCRIPTOR_READ_ALIGN
               - (size_t)ret);
#endif

      if ((got = filestream_backend_read(file.hfile,
                  (uint8_t*)content_buf + ret, want)) < 0
            || got > want)
         goto error;
      if (got == 0)
         break;

      ret += got;
   }

   /* The size said there were bytes and not one arrived.  That is not
    * a file that shrank - a shrunk file still hands over what it has,
    * which the loop above accepts - it is a stream that cannot be
    * read at all.  A directory is exactly that shape wherever the
    * platform lets one through: Linux reports INT64_MAX from lseek
    * and is turned away by the ceiling above, but Darwin's buffered
    * path reports a small plausible length and then reads zero
    * bytes, and treating that as success handed back an empty buffer
    * indistinguishable from an empty file.  Same call, same
    * arguments, a different answer per platform. */
   if (ret == 0)
      goto error;

finish:
   if (filestream_deinit(&file) != 0)
      goto discard;

   *buf    = content_buf;

   /* Allow for easy reading of strings to be safe.
    * Will only work with sane character formatting (Unix). */
   ((char*)content_buf)[ret] = '\0';

   if (len)
      *len = ret;

   return 1;

error:
   filestream_deinit(&file);
discard:
   if (content_buf)
      free(content_buf);
   if (len)
      *len = -1;
   *buf = NULL;
   return 0;
}

/* A whole-file write never lends the stream to the caller. Keep the
 * wrapper local, and close even after a short or failed write. */
static INLINE bool filestream_write_and_close(RFILE *file,
      const void *data, int64_t size, bool sync)
{
   bool ok = !size || filestream_write_all(file->hfile,
         (const uint8_t*)data, size, NULL);
   if (ok && sync)
      ok = filestream_sync(file) == 0;
   return filestream_deinit(file) == 0 && ok;
}

static INLINE bool filestream_write_file_impl(const char *path,
      const void *data, int64_t size, bool discard_partial)
{
   RFILE file;
   if (size < 0 || (uint64_t)size > SIZE_MAX || (!data && size))
      return false;
   if (!filestream_init(&file, path, RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK))
      return false;
   if (!filestream_write_and_close(&file, data, size, false))
   {
      if (discard_partial)
         filestream_delete(path);
      return false;
   }
   return true;
}

bool filestream_write_file(const char *path, const void *data, int64_t size)
{
   return filestream_write_file_impl(path, data, size, false);
}

bool filestream_write_file_staged(const char *path, const void *data,
      int64_t size)
{
   return filestream_write_file_impl(path, data, size, true);
}

/* Only long sibling paths need a heap allocation. */
#define FILESTREAM_TEMP_CAP 512
/* <path><suffix>, the sibling an atomic write goes through, in @local
 * when it fits; NULL on OOM */
static char *filestream_atomic_temp_path_suffix(const char *path,
      const char *suffix, char *local)
{
   size_t path_len   = strlen(path);
   size_t suffix_len = strlen(suffix);
   char *temp_path   = local;
   if (path_len > SIZE_MAX - suffix_len - 1)
      return NULL;
   if (path_len + suffix_len + 1 > FILESTREAM_TEMP_CAP)
      temp_path = (char*)malloc(path_len + suffix_len + 1);
   if (!temp_path)
      return NULL;
   memcpy(temp_path, path, path_len);
   memcpy(temp_path + path_len, suffix, suffix_len + 1);
   return temp_path;
}

static char *filestream_atomic_temp_path(const char *path, char *local)
{
   return filestream_atomic_temp_path_suffix(path, ".tmp", local);
}

RFILE *filestream_open_atomic(const char *path)
{
   RFILE *file;
   char  local[FILESTREAM_TEMP_CAP];
   char *temp_path;

   if (!path || !*path)
      return NULL;
   if (!(temp_path = filestream_atomic_temp_path(path, local)))
      return NULL;

   file = filestream_open(temp_path,
         RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
   if (temp_path != local)
      free(temp_path);
   return file;
}

bool filestream_atomic_temp_name(char *s, size_t len, const char *path)
{
   size_t path_len;
   if (!s || !path || !*path)
      return false;
   path_len = strlen(path);
   if (len < sizeof(".tmp") || path_len > len - sizeof(".tmp"))
      return false;
   memcpy(s, path, path_len);
   memcpy(s + path_len, ".tmp", sizeof(".tmp"));
   return true;
}

/* A rename is on the disk only once its folder is synced too. */
static void filestream_sync_parent(const char *path)
{
   size_t _len;
   char  *dir;

   if (filestream_open_cb)
      return;
   _len = strlen(path);
   if (!(dir = (char*)malloc(_len + 1)))
      return;
   memcpy(dir, path, _len + 1);
   path_basedir(dir);
   retro_vfs_dir_sync_impl(dir);
   free(dir);
}

int filestream_commit_atomic(RFILE *file, const char *path, bool ok)
{
   if (!file)
      return -1;

   /* A buffered write reports a full disk at close, not at write,
    * so both have to agree before the rename goes ahead. */
   if (filestream_close(file) != 0)
      ok = false;

   return filestream_finish_atomic(path, ok);
}

/* The first aside name of @path (fill_pathname_aside()) that
 * does not exist.  NULL when all do, or on OOM. */
static char *filestream_aside_name(const char *path)
{
   unsigned n;
   size_t aside_size = strlen(path) + PATH_ASIDE_SUFFIX_SIZE;
   char  *aside      = (char*)malloc(aside_size);

   if (!aside)
      return NULL;
   for (n = 1; fill_pathname_aside(aside, path, n, aside_size); n++)
      if (!filestream_exists(aside))
         return aside;
   free(aside);
   return NULL;
}

/* A synced write's rename is on the disk too when it returns
 * (MOVEFILE_WRITE_THROUGH on Windows). */
static int filestream_rename_atomic(const char *old_path,
      const char *new_path, bool sync)
{
   if (sync && !filestream_rename_cb)
      return retro_vfs_file_rename_synced_impl(old_path, new_path);
   return filestream_rename(old_path, new_path);
}

/* @temp_path is @path's temporary file, as its writer named it.  With
 * @drop_temp, a temporary that is not renamed into place is deleted,
 * unless the old file could not be put back either: then it holds the
 * only copy of the new contents. */
static int filestream_finish_atomic_internal(const char *path,
      const char *temp_path, bool ok, bool sync, bool drop_temp)
{
   int ret = 1;

   if (!path || !*path || !temp_path || !*temp_path)
      return -1;

   if (!ok)
   {
      filestream_delete(temp_path);
      return -1;
   }

   if (filestream_rename_atomic(temp_path, path, sync) == 0)
      return 0;

   /* The built-in rename replaces the destination on every platform,
    * and puts it back when its replacement cannot be moved in, so a
    * failure there leaves the old file as it was.  A frontend's
    * rename may refuse an existing destination, as the libretro VFS
    * API allows, so the destination is moved aside and put back if
    * the temporary cannot take its place. */
   if (filestream_rename_cb)
   {
      char *aside = filestream_aside_name(path);

      if (aside)
      {
         if (filestream_rename(path, aside) == 0)
         {
            if (filestream_rename(temp_path, path) == 0)
            {
               filestream_delete(aside);
               ret = 0;
            }
            else if (filestream_rename(aside, path) != 0)
               drop_temp = false;
         }
         free(aside);
      }
   }

   if (ret == 1 && drop_temp)
      filestream_delete(temp_path);
   return ret;
}

static int filestream_finish_atomic_suffix_internal(const char *path,
      const char *suffix, bool ok, bool sync)
{
   int   ret;
   char  local[FILESTREAM_TEMP_CAP];
   char *temp_path;

   if (     !path || !*path
         || !(temp_path = filestream_atomic_temp_path_suffix(path, suffix,
               local)))
      return -1;
   ret = filestream_finish_atomic_internal(path, temp_path, ok, sync,
         false);
   if (temp_path != local)
      free(temp_path);
   return ret;
}

int filestream_finish_atomic_temp(const char *path, const char *temp_path,
      bool ok)
{
   return filestream_finish_atomic_internal(path, temp_path, ok, false,
         false);
}

static int filestream_finish_atomic_synced_internal(const char *path,
      const char *suffix, bool ok)
{
   int   ret;
   char  local[FILESTREAM_TEMP_CAP];
   char *temp_path;

   if (     !path || !*path
         || !(temp_path = filestream_atomic_temp_path_suffix(path, suffix,
               local)))
      return -1;

   if (ok && !filestream_open_cb)
   {
      RFILE *file = filestream_open_for_sync(temp_path);
      if (!file || filestream_sync(file) != 0)
         ok = false;
      if (file && filestream_close(file) != 0)
         ok = false;
   }

   if ((ret = filestream_finish_atomic_internal(path, temp_path, ok,
               true, false)) == 0)
      filestream_sync_parent(path);
   if (temp_path != local)
      free(temp_path);
   return ret;
}

int filestream_finish_atomic(const char *path, bool ok)
{
   return filestream_finish_atomic_suffix_internal(path, ".tmp", ok, false);
}

int filestream_finish_atomic_synced(const char *path, bool ok)
{
   return filestream_finish_atomic_synced_internal(path, ".tmp", ok);
}

int filestream_finish_atomic_suffix(const char *path, const char *suffix,
      bool ok, bool sync)
{
   if (!suffix || !*suffix)
      return -1;
   return sync
      ? filestream_finish_atomic_synced_internal(path, suffix, ok)
      : filestream_finish_atomic_suffix_internal(path, suffix, ok, false);
}

int filestream_finish_atomic_rename_synced(const char *path,
      const char *suffix, bool ok)
{
   int ret;
   if (!suffix || !*suffix)
      return -1;
   if ((ret = filestream_finish_atomic_suffix_internal(path, suffix, ok,
               true)) == 0)
      filestream_sync_parent(path);
   return ret;
}

bool filestream_atomic_in_place(const char *path)
{
   return string_starts_with_size(path, "smb://", STRLEN_CONST("smb://"))
      ||  string_starts_with_size(path, "nfs://", STRLEN_CONST("nfs://"));
}

static bool filestream_write_file_atomic_internal(const char *path,
      const void *data, int64_t size, bool sync)
{
   int    ret;
   bool   ok;
   bool   in_place;
   RFILE  file;
   char   local[FILESTREAM_TEMP_CAP];
   char  *temp_path = NULL;

   if (size < 0 || (uint64_t)size > SIZE_MAX || (!data && size))
      return false;
   if (!path || !*path)
      return false;
   if ((in_place = filestream_atomic_in_place(path)))
      ok = filestream_init(&file, path, RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
   else
   {
      if (!(temp_path = filestream_atomic_temp_path(path, local)))
         return false;
      ok = filestream_init(&file, temp_path, RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
   }
   if (!ok)
   {
      if (temp_path != local)
         free(temp_path);
      return false;
   }

   ok = filestream_write_and_close(&file, data, size, sync);
   if (in_place)
      return ok;
   if ((ret = filestream_finish_atomic_internal(path, temp_path, ok, sync,
               true)) == 0 && sync)
      filestream_sync_parent(path);
   if (temp_path != local)
      free(temp_path);
   return ret == 0;
}

bool filestream_write_file_atomic(const char *path,
      const void *data, int64_t size)
{
   return filestream_write_file_atomic_internal(path, data, size, false);
}

bool filestream_write_file_atomic_synced(const char *path,
      const void *data, int64_t size)
{
   return filestream_write_file_atomic_internal(path, data, size, true);
}

/* The first span was already searched, or lookahead was unavailable.
 * Keep growth and the one-byte fallback off the complete-line path. */
#if defined(__GNUC__) && (__GNUC__ >= 4)
__attribute__((noinline))
#endif
static char *filestream_getline_slow(RFILE *stream, int filled)
{
   char *line = NULL;
   size_t used = 0;
   size_t cap  = 0;

   for (;;)
   {
      const uint8_t *span, *nl = NULL;
      size_t take, need;
      uint8_t byte;

      if (filled > 0)
      {
         span = stream->rbuf + stream->rbuf_pos;
         take = stream->rbuf_len - stream->rbuf_pos;
         if (used && (nl = (const uint8_t*)memchr(span, '\n', take)))
            take = (size_t)(nl - span);
      }
      else
      {
         if (stream->rbuf_no_tell && line)
         {
            /* Leave room for the terminator. At capacity, probe one byte
             * before growing so a newline or EOF needs no allocation. */
            while (used < cap - 1)
            {
               if (filestream_raw_read(stream, line + used, 1) != 1
                     || line[used] == '\n')
                  goto finish;
               used++;
            }
         }
         /* Without lookahead retry the buffer on the next byte in
          * case allocation failed transiently. */
         if (!filled || filestream_raw_read(stream, &byte, 1) != 1)
            break;
         span = &byte;
         nl   = byte == '\n' ? span : NULL;
         take = nl ? 0 : 1;
      }

      if (take >= SIZE_MAX - used)
         goto error;
      need = used + take + 1;
      if (need > cap)
      {
         char *grown;
         /* Grow geometrically for long lines and short VFS reads. */
         cap = !nl && cap <= SIZE_MAX / 2 ? cap * 2 : need;
         if (!nl && cap < 256)
            cap = 256;
         if (cap < need)
            cap = need;
         if (!(grown = (char*)realloc(line, cap)))
            goto error;
         line = grown;
      }
      memcpy(line + used, span, take);
      used += take;
      if (filled > 0)
      {
         stream->rbuf_pos += take + (nl != NULL);
         if (stream->rbuf_pos == stream->rbuf_len)
            stream->rbuf_pos = stream->rbuf_len = 0;
      }
      if (nl)
         break;
      filled = filestream_rbuf_fill(stream);
   }

finish:
   if (line)
      line[used] = '\0';
   return line;

error:
   free(line);
   return NULL;
}

char *filestream_getline(RFILE *stream)
{
   const uint8_t *span, *nl;
   size_t len;
   char *line;

   if (!stream)
      return NULL;
   if (stream->rbuf_pos == stream->rbuf_len)
   {
      int filled = filestream_rbuf_fill(stream);
      if (filled <= 0)
         return filled ? filestream_getline_slow(stream, filled) : NULL;
   }

   span = stream->rbuf + stream->rbuf_pos;
   if (*span == '\n')
   {
      len = 0;
      if (!(line = (char*)malloc(1)))
         return NULL;
   }
   else
   {
      nl = (const uint8_t*)memchr(span, '\n', stream->rbuf_len - stream->rbuf_pos);
      if (!nl)
         return filestream_getline_slow(stream, 1);
      len = (size_t)(nl - span);
      if (!(line = (char*)malloc(len + 1)))
         return NULL;
      memcpy(line, span, len);
   }
   line[len] = '\0';
   stream->rbuf_pos += len + 1;
   if (stream->rbuf_pos == stream->rbuf_len)
      stream->rbuf_pos = stream->rbuf_len = 0;
   return line;
}

libretro_vfs_implementation_file* filestream_get_vfs_handle(RFILE *stream)
{
   return (libretro_vfs_implementation_file*)stream->hfile;
}
