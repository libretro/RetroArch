/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (interface_stream.h).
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

#ifndef _LIBRETRO_SDK_INTERFACE_STREAM_H
#define _LIBRETRO_SDK_INTERFACE_STREAM_H

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

#include <retro_common_api.h>
#include <boolean.h>

RETRO_BEGIN_DECLS

enum intfstream_type
{
   INTFSTREAM_FILE = 0,
   INTFSTREAM_MEMORY,
   INTFSTREAM_CHD,
   INTFSTREAM_RZIP,
   /* Read-only file access through a sliding buffer - see
    * intfstream_open_buffered(). */
   INTFSTREAM_BUFFERED
};

typedef struct intfstream_internal intfstream_internal_t, intfstream_t;

typedef struct intfstream_info
{
   struct
   {
      struct
      {
         uint8_t *data;
         uint64_t size;
      } buf;
      bool writable;
   } memory;
   struct
   {
      void *handle;
      int32_t track;
   } chd;
   enum intfstream_type type;
} intfstream_info_t;

void *intfstream_init(intfstream_info_t *info);

/* Points an open memory stream at @info's buffer, from its start, as
 * if it had been opened on it; false for any other kind of stream. */
bool intfstream_resize(intfstream_internal_t *intf,
      intfstream_info_t *info);

bool intfstream_open(intfstream_internal_t *intf,
      const char *path, unsigned mode, unsigned hints);

int64_t intfstream_read(intfstream_internal_t *intf,
      void *s, uint64_t len);

/**
 * intfstream_read_at:
 *
 * Up to @len bytes from @offset, the stream's position left where it
 * was. Returns the bytes read (0 at the end), or -1 on failure or for
 * an rzip stream, which cannot seek. Files (where filestream_read_at
 * reads at offsets) and memory streams are read without touching the
 * stream at all, and so from several threads at once; a CHD track, or
 * a file without positional reads, is sought, read and sought back, so
 * only by the thread that owns the stream.
 */
int64_t intfstream_read_at(intfstream_internal_t *intf,
      void *s, uint64_t len, int64_t offset);

/**
 * intfstream_read_at_direct:
 *
 * As intfstream_read_at(), but only where the read costs no seek: a
 * file read at its offset (pread, an overlapped ReadFile, a mapping)
 * or a memory stream. Returns -1, having touched nothing, for every
 * other stream and for a file on a platform or VFS without positional
 * reads, where intfstream_read_at() would seek there and back. A
 * reader that jumps about tries this first and, on -1, seeks and reads
 * itself, at the cost of one seek per jump rather than two.
 */
int64_t intfstream_read_at_direct(intfstream_internal_t *intf,
      void *s, uint64_t len, int64_t offset);

int64_t intfstream_write(intfstream_internal_t *intf,
      const void *s, uint64_t len);

int intfstream_printf(intfstream_internal_t *intf,
      const char* format, ...);

/* Borrow the entire writable memory binding without moving the cursor.
 * NULL and zero capacity for other streams. Valid until resize or close. */
uint8_t *intfstream_writable_memory(intfstream_internal_t *intf, size_t *capacity);

/* Advance a writable memory stream by len and lend that region for
 * immediate initialization. NULL leaves the cursor unchanged. */
uint8_t *intfstream_reserve_write(intfstream_internal_t *intf, size_t len);

int64_t intfstream_get_ptr(intfstream_internal_t *intf);

char *intfstream_gets(intfstream_internal_t *intf,
      char *buffer, uint64_t len);

int intfstream_getc(intfstream_internal_t *intf);

int64_t intfstream_seek(intfstream_internal_t *intf,
      int64_t offset, int whence);

int64_t intfstream_truncate(intfstream_internal_t *intf,
      uint64_t len);

void intfstream_rewind(intfstream_internal_t *intf);

int64_t intfstream_tell(intfstream_internal_t *intf);

/**
 * intfstream_view:
 *
 * intfstream_read() without the copy: points @ptr at up to @len
 * octets at the stream position, where the stream holds them, and
 * moves past them as a read of that many would.
 *
 * Returns: the octets lent, 0 at the end, or -1 when the stream holds
 * nothing there it can lend; the caller then reads. Lent octets stay
 * valid until the next call on @intf and must not be written.
 */
int64_t intfstream_view(intfstream_internal_t *intf, uint64_t len,
      const uint8_t **ptr);

/**
 * Consume up to max_bytes (at most 256 KiB) from the current position.
 * A positive return lends that many read-only bytes until the next
 * operation on this stream. Consume the entire span before continuing.
 * Sequential filters may stop at a chunk boundary and cannot seek back.
 * Streams without a view use bounded scratch owned by the stream.
 * Returns zero at EOF or for zero length, and -1 on failure.
 */
int64_t intfstream_read_chunk(intfstream_internal_t *intf, size_t max_bytes,
      const uint8_t **ptr);

int intfstream_eof(intfstream_internal_t *intf);

/* Returns the stream's recorded error indicator, without I/O.
 * Streams without an error indicator return zero. */
int intfstream_error(intfstream_internal_t *intf);

void intfstream_putc(intfstream_internal_t *intf, int c);

int intfstream_close(intfstream_internal_t *intf);

int64_t intfstream_get_size(intfstream_internal_t *intf);

int intfstream_flush(intfstream_internal_t *intf);

uint32_t intfstream_get_offset_to_start(intfstream_internal_t *intf);

uint32_t intfstream_get_frame_size(intfstream_internal_t *intf);

uint32_t intfstream_get_first_sector(intfstream_internal_t* intf);

bool intfstream_is_compressed(intfstream_internal_t *intf);

/**
 * intfstream_crc_step:
 *
 * Hash at most @max_bytes more of @intf into @accumulator, resuming
 * from where the previous call stopped.  Returns bytes hashed, 0 at
 * end of stream, -1 on error.
 *
 * For callers inside a task handler that must bound how long one tick
 * spends hashing; intfstream_get_crc() consumes the whole stream in
 * one call, making the tick cost a function of file size.  Timing
 * policy stays with the caller, which owns the deadline and the
 * quantum.  Position the stream and zero @accumulator before the
 * first step.
 **/
int64_t intfstream_crc_step(intfstream_internal_t *intf,
      uint32_t *accumulator, size_t max_bytes);

bool intfstream_get_crc(intfstream_internal_t *intf, uint32_t *crc);

intfstream_t *intfstream_open_file(const char *path,
      unsigned mode, unsigned hints);

/* Open @path read-only behind a sliding window of @window bytes.
 *
 * Reads that fall inside the window are a memcpy; the window is
 * refilled by seek+read when one does not.  For a consumer issuing
 * very many small reads - a MsgPack walk over an .rdb spends its time
 * there - this removes the per-read trip through
 * filestream/VFS/fread while keeping the resident cost fixed at
 * @window rather than the size of the file.
 *
 * A backwards seek inside the window is free; one outside it costs a
 * refill, so @window should comfortably exceed the caller's largest
 * backwards jump.
 *
 * Returns NULL if the file cannot be opened or the window cannot be
 * allocated; callers should fall back to intfstream_open_file(). */
intfstream_t *intfstream_open_buffered(const char *path, uint64_t window);

intfstream_t *intfstream_open_memory(void *data,
      unsigned mode, unsigned hints, uint64_t size);

/* Deprecated.  Has the same effect as `intfstream_open_memory` with
   a mode including `RETRO_VFS_FILE_ACCESS_WRITE`. */
intfstream_t *intfstream_open_writable_memory(void *data,
      unsigned mode, unsigned hints, uint64_t size);

intfstream_t *intfstream_open_chd_track(const char *path,
      unsigned mode, unsigned hints, int32_t track);

intfstream_t *intfstream_open_rzip_file(const char *path,
      unsigned mode);

RETRO_END_DECLS

#endif
