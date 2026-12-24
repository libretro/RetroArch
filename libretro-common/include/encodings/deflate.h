/* Copyright  (C) 2010-2024 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (deflate.h).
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

#ifndef _LIBRETRO_ENCODINGS_DEFLATE_H
#define _LIBRETRO_ENCODINGS_DEFLATE_H

#include <stdint.h>
#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Clean-room, zlib-free implementation of RFC 1951 (raw DEFLATE) and
 * RFC 1950 (zlib-wrapped) compression and decompression.
 *
 * Both directions are non-blocking and resumable in the style of the
 * image/audio transfer APIs: create a stream, point it at an input buffer
 * and an output buffer, then call process() repeatedly.  Each call consumes
 * as much input and produces as much output as it can, then returns:
 *
 *   RDEFLATE_PROCESS_NEXT  (0) - suspended; provide more input and/or output
 *                                room and call again
 *   RDEFLATE_PROCESS_END   (1) - the stream is complete
 *   RDEFLATE_PROCESS_ERROR (-2)- the stream is malformed / an error occurred
 *
 * The `window_bits` argument selects the container format, matching zlib's
 * convention:
 *
 *   < 0        raw DEFLATE - no header, no checksum
 *   0 .. 15    zlib wrapper - 2-byte header + adler32 (RFC 1950)
 *   16 .. 31   gzip wrapper - RFC 1952 header + crc32/isize
 *   32 .. 47   decompression only: detect zlib or gzip from the stream
 *
 * so the values a zlib caller passes as -15, 15, 31 and 47 mean here what
 * they mean there.  When compressing, 32..47 writes gzip.  The gzip reader
 * skips the optional FEXTRA/FNAME/FCOMMENT fields and verifies both the
 * crc32 and the length in the trailer; the writer emits a minimal header
 * with no mtime and OS 255.
 */

enum
{
   RDEFLATE_PROCESS_ERROR = -2,
   RDEFLATE_PROCESS_END   =  1,
   /* stop-at-block: a deflate block just ended and another follows */
   RDEFLATE_PROCESS_BLOCK = 2,
   RDEFLATE_PROCESS_NEXT  =  0
};

/* -------- decompression (inflate) -------- */

/* Allocate an idle inflater with extra storage for a stream adapter.
 * On success *tail points to bytes of uninitialized storage aligned
 * for pointers and uint32_t. Call rinflate_reset before first use.
 * rinflate_free releases both, even before the first reset. */
void *rinflate_alloc_with_tail(size_t bytes, void **tail);

/* History storage is allocated on demand for dictionaries and streams
 * that suspend after producing output. Resets retain this allocation. */
void *rinflate_new(int window_bits);
void  rinflate_free(void *stream);

/**
 * rinflate_reset:
 * @stream       : stream returned by rinflate_new()
 * @window_bits  : as for rinflate_new()
 *
 * Returns @stream to its freshly-created state so it can decode an
 * unrelated stream, without freeing and reallocating. Equivalent to a
 * rinflate_free()/rinflate_new() pair, and cheaper: callers decoding
 * many independent streams (CHD hunks, for instance) avoid repeated
 * allocation of the window and decode tables.
 **/
void  rinflate_reset(void *stream, int window_bits);
void  rinflate_set_in(void *stream, const uint8_t *in, size_t in_size);
/* Borrow the first output as history across input refills. Keep all
 * produced bytes intact until completion or reset. No dictionary.
 * Outputs below 65536 bytes cannot wrap. For larger buffers the same
 * wrap rules as rinflate_use_output_ring apply. */
int   rinflate_use_output_history(void *stream, uint32_t size);

/* After binding the first output, opt into borrowing its history until
 * reset. Requires an unchanged buffer of at least 65536 bytes, no
 * dictionary and rebinding only after a full wrap at the same address.
 * The final binding may be shorter. Returns zero if unavailable. */
int   rinflate_use_output_ring(void *stream, uint32_t size);

/* Before decoding, offer the first 32 KiB of the unused output
 * binding as history storage until reset or free. On success bind
 * a separate output before calling rinflate_process. */
int   rinflate_borrow_window(void *stream);

/* Start a ring after previously committed output. Bind its first
 * slice with set_out, then extend through size before each wrap.
 * Existing history remains readable during the first fill. The same
 * address, minimum size and lifetime rules as use_output_ring apply. */
int   rinflate_finish_in_ring(void *stream, uint32_t size);

/* After filling the last binding, save the trailing history before
 * reusing the ring. Bind a new output with set_out before resuming. */
int   rinflate_release_ring(void *stream);

void  rinflate_set_out(void *stream, uint8_t *out, size_t out_size);

/* After set_out, keep this buffer intact and bound until full or END.
 * Save history only when full, before the caller can reuse the bytes.
 * Unlike a borrowed ring, this permits different successive buffers. */
int   rinflate_defer_window(void *stream);

/* As above, but extend this binding in steps with rinflate_extend_out.
 * Keep all bytes intact until final_size bytes have been written or END. */
int   rinflate_defer_window_until(void *stream, size_t final_size);

/**
 * rinflate_extend_out:
 * @stream       : stream returned by rinflate_new()
 * @out_size     : the output's new size, from where rinflate_set_out()
 *                 put its start
 *
 * Moves the end of the bound output, keeping what is written and where:
 * a decode into one buffer runs a part at a time, its matches reaching
 * back into the buffer itself. A size short of what is written is
 * ignored.
 **/
void  rinflate_extend_out(void *stream, size_t out_size);

/**
 * rinflate_set_dictionary:
 *
 * Primes the 32KB back-reference window with the tail of @dict, so a
 * raw-deflate decode can resume mid-stream given the preceding
 * plaintext - the indexed-gzip random access pattern. Only the last
 * 32768 bytes of @dict are used; the call replaces any existing
 * history. Raw streams (negative window_bits) only.
 * If allocating history fails, the next rinflate_process() reports
 * RDEFLATE_PROCESS_ERROR.
 */
void  rinflate_set_dictionary(void *stream, const uint8_t *dict, size_t len);

/** Report RDEFLATE_PROCESS_BLOCK at each interior block boundary. */
void     rinflate_set_stop_at_block(void *stream, int stop);
/** Exact input position in bits, relative to the current input window. */
uint64_t rinflate_tell_bits(const void *stream);
/** Discard 0..7 bits at stream start: resume mid-byte at a boundary. */
void     rinflate_set_start_bit(void *stream, int bits);

/* Decompress.  Writes the number of input bytes consumed to *read and the
 * number of output bytes produced to *wrote (either may be NULL).  Returns
 * one of the RDEFLATE_PROCESS_* codes. */
int   rinflate_process(void *stream, size_t *read, size_t *wrote);

/**
 * rinflate64_decode:
 * @dst        : where the stream decodes to, @dst_len octets of room
 * @src        : a raw Deflate64 stream (no header), @src_len octets
 * @wrote      : receives the octets decoded (may be NULL)
 *
 * Deflate64 - RFC 1951 with a 64 KiB window, a 16-bit length extension
 * and distance codes 30 and 31 - decoded whole, in one call, into a
 * buffer that holds all of it, as zip (method 9) and 7z store it.
 *
 * Returns: RDEFLATE_PROCESS_END, or RDEFLATE_PROCESS_ERROR for a stream
 * that is malformed, ends early or decodes to more than @dst_len.
 **/
int   rinflate64_decode(uint8_t *dst, size_t dst_len,
      const uint8_t *src, size_t src_len, size_t *wrote);

/* What rinflate64_process() leaves unread of an input that is not the
 * last: fewer octets than this, which the next call is given again in
 * front of what follows them. */
#define RINFLATE64_LOOKAHEAD 1024

/**
 * rinflate64_new:
 *
 * A Deflate64 decoder that runs a piece at a time: into a buffer of
 * the caller's that need not hold the whole stream, from input that
 * can arrive in parts. It keeps the last 64 KiB it decoded for the
 * matches that reach back into it. NULL when out of memory.
 **/
void *rinflate64_new(void);
void  rinflate64_free(void *stream);

/**
 * rinflate64_process:
 * @in         : the next of the stream, @in_len octets
 * @final      : nonzero when nothing follows @in
 * @consumed   : receives how many of @in were taken (may be NULL); an
 *               input that is not the last is taken up to fewer than
 *               RINFLATE64_LOOKAHEAD octets from its end, and the rest
 *               goes first in the next call's
 * @out        : where to decode to, @out_len octets of room
 * @wrote      : receives the octets decoded into @out (may be NULL)
 *
 * Returns: RDEFLATE_PROCESS_END at the end of the stream,
 * RDEFLATE_PROCESS_NEXT when @out is full or more input is wanted, or
 * RDEFLATE_PROCESS_ERROR.
 **/
int   rinflate64_process(void *stream, const uint8_t *in, size_t in_len,
      int final, size_t *consumed, uint8_t *out, size_t out_len,
      size_t *wrote);

/* -------- compression (deflate) -------- */

/* Allocate a compressor and caller storage together. Call rdeflate_reset
 * before first use. rdeflate_free releases both. */
void *rdeflate_alloc_with_tail(size_t bytes, void **tail);

/* level: 0 (store) .. 9 (maximum). */
void *rdeflate_new(int level, int window_bits);
/* Start an independent stream, discarding previous buffers and history
 * while retaining the workspace. Set input and output again before use. */
void  rdeflate_reset(void *stream, int level, int window_bits);
void  rdeflate_free(void *stream);
void  rdeflate_set_in(void *stream, const uint8_t *in, size_t in_size);
void  rdeflate_set_out(void *stream, uint8_t *out, size_t out_size);

/* Signal that no more input will be supplied after the current input buffer
 * is consumed, so the final block and trailer can be emitted. */
void  rdeflate_finish(void *stream);
/**
 * rdeflate_flush:
 * @stream       : stream returned by rdeflate_new()
 *
 * Sync flush, zlib's Z_SYNC_FLUSH: once the current input is consumed,
 * everything given so far is written out, ending with an empty stored
 * block on a byte boundary, so a reader of the output up to there
 * decodes all of it - a log compressed as it is written stays readable
 * up to its last line after a crash. Call rdeflate_process() until it
 * returns with room left in the output; the flush is then done and the
 * stream goes on, its window kept. A no-op once rdeflate_finish() was
 * called.
 */
void  rdeflate_flush(void *stream);

int   rdeflate_process(void *stream, size_t *read, size_t *wrote);

/**
 * encoding_adler32:
 * @adler        : the checksum so far, 1 to start
 * @buf          : the data
 * @len          : its length
 *
 * Adler-32 (RFC 1950) of @buf continued from @adler, as zlib's adler32()
 * gives it: the checksum rinflate and rdeflate keep for the zlib wrapper.
 */
uint32_t encoding_adler32(uint32_t adler, const uint8_t *buf, size_t len);

RETRO_END_DECLS

#endif
