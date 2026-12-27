/* Copyright  (C) 2010-2017 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rmsgpack.h).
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

#ifndef __LIBRETRODB_MSGPACK_H__
#define __LIBRETRODB_MSGPACK_H__

#include <stdint.h>

#include <streams/interface_stream.h>

struct rmsgpack_read_callbacks
{
   int (*read_nil        )(void *);
   int (*read_bool       )(int, void *);
   int (*read_int        )(int64_t, void *);
   int (*read_uint       )(uint64_t, void *);
   int (*read_string     )(char *, uint32_t, void *);
   int (*read_bin        )(void *, uint32_t, void *);
   int (*read_map_start  )(uint32_t, void *);
   int (*read_array_start)(uint32_t, void *);
};

int rmsgpack_write_array_header(intfstream_t *stream, uint32_t size);

int rmsgpack_write_map_header(intfstream_t *stream, uint32_t size);

int rmsgpack_write_string(intfstream_t *stream, const char *s, uint32_t len);

int rmsgpack_write_bin(intfstream_t *stream, const void *s, uint32_t len);

int rmsgpack_write_nil(intfstream_t *stream);

int rmsgpack_write_bool(intfstream_t *stream, int value);

int rmsgpack_write_int(intfstream_t *stream, int64_t value);

int rmsgpack_write_uint(intfstream_t *stream, uint64_t value);

int rmsgpack_read(intfstream_t *stream, struct rmsgpack_read_callbacks *callbacks, void *data);

/* The next value, a binary of at most @cap octets, read into @dst with
 * no allocation; @len is its length. -1 when it is anything else, or
 * longer. */
int rmsgpack_read_bin_into(intfstream_t *stream, void *dst, uint32_t cap,
      uint32_t *len);

int rmsgpack_read_uint(intfstream_t *fd, uint64_t *s, size_t len);

int rmsgpack_skip_value(intfstream_t *fd);

/* The next value, a map: its first non-empty string under the string
 * key @field (@field_len octets), malloc()ed in *@out up to its first
 * NUL, or NULL; every other value is stepped over unread. 0 for a map,
 * 2 for a value that is not one (stepped over), 1 for a nil, -1 on a
 * read error (*@out NULL). Values are skipped as rmsgpack_skip_value()
 * does. */
int rmsgpack_read_string_field(intfstream_t *fd, const char *field,
      size_t field_len, char **out);

/* With a pool, returned strings stay valid until the pool is freed.
 * Initialise *pool to NULL. Without one, the caller owns each string. */
struct rmsgpack_string_pool;
int rmsgpack_read_string_field_pool(intfstream_t *fd, const char *field,
      size_t field_len, char **out, struct rmsgpack_string_pool **pool);
void rmsgpack_string_pool_free(struct rmsgpack_string_pool *pool);

/* A value being read in place, handed to a rmsgpack_read_map_select()
 * taker: rmsgpack_reader_read() reads the one value at its position,
 * as rmsgpack_read() reads one from a stream. */
typedef struct rmsgpack_src rmsgpack_reader_t;

struct rmsgpack_read_callbacks;
int rmsgpack_reader_read(rmsgpack_reader_t *rd,
      struct rmsgpack_read_callbacks *callbacks, void *data);

/* The value at @rd, for a taker that wants it without allocating:
 * a binary of at most @cap octets into @dst; a string shorter than
 * @cap octets into @dst, NUL-terminated; an unsigned integer. 0 with
 * the value read, 1 with it stepped over when it is anything else or
 * longer, -1 on a read error. */
/* For binary values, *len receives their length even when they exceed
 * cap. It is unchanged for other types, and unspecified on read errors. */
int rmsgpack_reader_bin(rmsgpack_reader_t *rd, void *dst, size_t cap,
      uint64_t *len);
int rmsgpack_reader_str(rmsgpack_reader_t *rd, char *dst, size_t cap,
      uint64_t *len);
int rmsgpack_reader_uint(rmsgpack_reader_t *rd, uint64_t *v);

/* The next value, a map of at most @max_pairs pairs, walked a pair at
 * a time over the stream's window: @want is asked of each string key
 * shorter than 64 octets (not NUL-terminated) whether its value is
 * wanted. A wanted value is @take's to read through @rd, with the key
 * NUL-terminated; @take returns 0 to go on, 1 to have the rest of the
 * map stepped over, -1 on an error. Every other key and value is
 * stepped over as rmsgpack_skip_value() does. 0 once the map is walked
 * (the stream after it), 1 for a nil, 2 for a value that is not a map
 * or holds more pairs (the stream anywhere in it), -1 on an error. */
int rmsgpack_read_map_select(intfstream_t *fd, uint64_t max_pairs,
      int (*want)(void *ud, const char *key, size_t key_len),
      int (*take)(void *ud, const char *key, size_t key_len,
         rmsgpack_reader_t *rd),
      void *ud);

#endif
