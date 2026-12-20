/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (memory_stream.h).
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

#ifndef _LIBRETRO_SDK_FILE_MEMORY_STREAM_H
#define _LIBRETRO_SDK_FILE_MEMORY_STREAM_H

#include <stdint.h>
#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

typedef struct memstream memstream_t;

memstream_t *memstream_open(uint8_t *data, uint64_t size, unsigned writing);

void memstream_close(memstream_t *stream);

uint64_t memstream_read(memstream_t *stream, void *data, uint64_t bytes);

/**
 * memstream_read_at:
 *
 * Up to @bytes from @offset, the stream's position left where it was.
 * Returns the bytes copied, 0 at or past the end, -1 for a negative
 * offset. Safe from any number of threads while nothing writes.
 */
int64_t memstream_read_at(memstream_t *stream, void *data, uint64_t bytes,
      int64_t offset);

uint64_t memstream_write(memstream_t *stream, const void *data, uint64_t bytes);

int memstream_getc(memstream_t *stream);

void memstream_putc(memstream_t *stream, int c);

char *memstream_gets(memstream_t *stream, char *s, size_t len);

uint64_t memstream_pos(memstream_t *stream);

uint64_t memstream_get_size(memstream_t *stream);

void memstream_rewind(memstream_t *stream);

int64_t memstream_seek(memstream_t *stream, int64_t offset, int whence);

uint64_t memstream_get_ptr(memstream_t *stream);

/**
 * memstream_view:
 *
 * Up to @len bytes at the position, lent in place through @ptr, and
 * the position past them. Returns the bytes lent, 0 at the end.
 */
int64_t memstream_view(memstream_t *stream, uint64_t len,
      const uint8_t **ptr);

/**
 * memstream_set_buffer:
 *
 * Points the stream at @size bytes at @buf, from their start, as
 * memstream_open() would a new one. An unrepresentable size or a null
 * buffer with a nonzero size leaves the existing binding intact.
 */
void memstream_set_buffer(memstream_t *stream, uint8_t *buf, uint64_t size,
      unsigned writing);

RETRO_END_DECLS

#endif
