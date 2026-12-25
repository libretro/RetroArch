/* Copyright  (C) 2010-2024 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rwebp.h).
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

#ifndef __LIBRETRO_SDK_FORMAT_RWEBP_H__
#define __LIBRETRO_SDK_FORMAT_RWEBP_H__

#include <stdint.h>
#include <stddef.h>

#include <retro_common_api.h>

#include <boolean.h>

RETRO_BEGIN_DECLS

typedef struct rwebp rwebp_t;

int rwebp_process_image(rwebp_t *rwebp, void **buf,
      size_t size, unsigned *width, unsigned *height,
      bool supports_rgba);

/* Prefix probe for partial reads: true once the bytes [0, avail)
 * contain the complete still-image chunk (the first VP8/VP8L,
 * standalone or inside the first ANMF frame), i.e. a decode whose
 * buffer length is bounded to avail will succeed without touching a
 * byte beyond it. */
bool rwebp_still_ready(const void *buf, size_t avail);

/* Set the resident prefix after binding the full file length, then
 * grow it on IMAGE_PROCESS_WAIT. Terminal VP8 and VP8L decode in slices. */
void rwebp_set_avail(rwebp_t *rwebp, size_t avail);

/* After NEXT or WAIT discard bytes below this offset until restart. */
size_t rwebp_still_consumed(const rwebp_t *rwebp);
/* As above, retaining the unread alpha interval [lo, hi) separately. */
size_t rwebp_still_consumed_pinned(const rwebp_t *rwebp, size_t *lo, size_t *hi);

/* Is this an animated WebP?  Decided from the file's first chunk: an
 * extended file (VP8X first) with the animation flag.  Needs the first
 * 30 bytes; 'need_more' (may be NULL) is set when fewer are given and
 * the answer is not yet known, so a caller probing a short header
 * prefix can tell that apart from a conclusive "still". */
bool rwebp_is_animated_ex(const uint8_t *buf, size_t len, int *need_more);

bool rwebp_set_buf_ptr(rwebp_t *rwebp, void *data, size_t len);

/* Where a decode's rows go instead of an image (rwebp_set_rows):
 *   size  the image's size, before any row; false: the image is made
 *         as without rwebp_set_rows (NULL: any size)
 *   done  row y, 0 to height - 1 in order, width 32-bit pixels in the
 *         format rwebp_process_image is asked for, in byte order (as an
 *         image's words lie on a little-endian host); valid until the
 *         call returns */
struct rwebp_rows
{
   bool (*size)(void *user, unsigned width, unsigned height);
   void (*done)(void *user, unsigned y, const uint8_t *px);
   void  *user;
};

/* Before the first rwebp_process_image: a still's decode, in its steps
 * as ever, hands its rows to @rows (a lossy one's with their alpha,
 * when it has an ALPH chunk; a lossless one's each as its pixels
 * complete), and the IMAGE_PROCESS_END that finishes it gives no image
 * (*buf NULL).  One whose size @rows declines is made as without the
 * call.  For that one image; @rows stays the
 * caller's until then.  Returns false once a decode has begun. */
bool rwebp_set_rows(rwebp_t *rwebp, const struct rwebp_rows *rows);

/* Before decoding: a still's samples as they are stored, whatever colour
 * profile the image carries. For images that hold data, a game's textures
 * say. */
void rwebp_set_raw_colour(rwebp_t *rwebp, bool raw);

void rwebp_free(rwebp_t *rwebp);

rwebp_t *rwebp_alloc(void);

/* ===== Animation (animated WebP / ANMF) =====
 * Opaque handle to a fully decoded animation. rwebp_anim_decode returns
 * NULL when no frame can be decoded; a malformed later frame leaves the
 * decoded prefix available. Frames are complete, composited RGBA canvases
 * (memory order R,G,B,A), owned until rwebp_anim_free. Independent canvases
 * are transferred from the stream; dependent frames retain copied pixels
 * so subsequent blending cannot modify an earlier result. */

typedef struct rwebp_anim rwebp_anim_t;

rwebp_anim_t *rwebp_anim_decode(const uint8_t *buf, size_t len);

void rwebp_anim_free(rwebp_anim_t *anim);

int rwebp_anim_num_frames(const rwebp_anim_t *anim);

void rwebp_anim_get_info(const rwebp_anim_t *anim,
      unsigned *width, unsigned *height, int *loop_count);

/* Returns the RGBA pixels of frame 'index' (0-based) and, if non-NULL,
 * writes its display duration in milliseconds. Returns NULL out of range.
 * The returned pointer is owned by the animation and valid until freed. */
const uint32_t *rwebp_anim_get_frame(const rwebp_anim_t *anim, int index,
      int *duration_ms);

/* Streaming animation iterator. Unlike rwebp_anim_decode, which holds
 * every composited canvas in memory at once, the stream keeps only two
 * canvas/frame buffers plus a BORROWED reference to the caller's file buffer, so
 * memory use is independent of frame count. The buffer passed to
 * rwebp_anim_stream_open must remain valid and unmodified until
 * rwebp_anim_stream_close. */

typedef struct rwebp_anim_stream rwebp_anim_stream_t;

rwebp_anim_stream_t *rwebp_anim_stream_open(const uint8_t *buf, size_t len);

void rwebp_anim_stream_close(rwebp_anim_stream_t *stream);

/* num_frames is the number of ANMF frames indexed so far: the whole
 * count for a stream opened over a complete buffer, a lower bound for a
 * progressive stream (rwebp_anim_stream_open_avail) until its scan has
 * reached the end of the file. */
void rwebp_anim_stream_get_info(const rwebp_anim_stream_t *stream,
      unsigned *width, unsigned *height, int *num_frames, int *loop_count);

/* Composites and returns the next frame as a full RGBA canvas (memory
 * order R,G,B,A), writing its display duration in milliseconds. The
 * returned pointer refers to the stream's internal canvas: it is valid
 * until the next call into the stream and must not be freed. Returns
 * NULL at the end of one pass; call rwebp_anim_stream_rewind to loop.
 * A progressive stream also returns NULL on input waits. The canvas
 * stays intact while compressed bytes may already be consumed. */
const uint32_t *rwebp_anim_stream_next(rwebp_anim_stream_t *stream,
      int *duration_ms);

/* True if the last next() needs another refill. Rewind clears it. */
bool rwebp_anim_stream_waiting(const rwebp_anim_stream_t *stream);

/* Progressive open over a partially-resident buffer: only the first
 * 'avail' bytes are guaranteed present.  The container is walked chunk
 * header by chunk header, never past the wall; VP8X's animation flag
 * decides "animated" (a still returns NULL with *need_more clear, from
 * its first chunk alone), and the open succeeds once two ANMF headers
 * are indexed (so the first frame is resident and the file is known to
 * animate), or one when the whole file is within 'avail'.  Otherwise
 * NULL with *need_more set (may be NULL): retry with a larger prefix.
 * A VP8X EXIF flag also waits for orientation metadata (or a complete
 * scan without it) before opening, so display geometry stays fixed.
 * Frames are indexed lazily. A partial frame may decode privately
 * before all of its bytes are resident. rwebp_anim_stream_open(buf, len)
 * is this with avail == len. */
rwebp_anim_stream_t *rwebp_anim_stream_open_avail(const uint8_t *buf,
      size_t len, size_t avail, int *need_more);

/* For a seekable reservation, ensure makes [lo,hi) readable through
 * open. Only container headers and required metadata are requested.
 * Restore the playback window at media_floor and set_avail before next. */
typedef bool (*rwebp_anim_ensure_t)(void *user, size_t lo, size_t hi);
rwebp_anim_stream_t *rwebp_anim_stream_open_window(const uint8_t *buf,
      size_t len, size_t prefix, rwebp_anim_ensure_t ensure, void *user);

/* Exact store of the readable bound (not a raise: a windowed caller's
 * bytes un-arrive when its feeder decommits behind the decoder or
 * rewinds the window at a loop).  Clamped to the buffer length. */
void rwebp_anim_stream_set_avail(rwebp_anim_stream_t *stream, size_t avail);

/* Byte cursor for a windowing feeder.  media_floor is the offset of the
 * first ANMF chunk header (fixed for the stream's life); consumed is
 * the earliest byte still needed inside a partial frame, the next header
 * to decode, the scan position once every indexed frame is out, the
 * buffer length once the file is exhausted.  rewind() drops it back to
 * the floor.  next_span reports the byte range [lo, hi) the next frame
 * still needs, or 0/0 when no frame is indexed at the cursor. */
size_t rwebp_anim_stream_media_floor(const rwebp_anim_stream_t *stream);
size_t rwebp_anim_stream_consumed(const rwebp_anim_stream_t *stream);
void rwebp_anim_stream_next_span(const rwebp_anim_stream_t *stream,
      size_t *lo, size_t *hi);

void rwebp_anim_stream_rewind(rwebp_anim_stream_t *stream);

/* Transfer the last emitted canvas when its successor is known not to need
 * it, or disposal/end-of-pass supplies a fresh baseline. Unknown successor
 * metadata declines the transfer. Acquire on the decode owner; free() the
 * returned pixels on any thread, even after decoding, rewind or stream close.
 * A frame written into caller-owned output cannot be taken. */
void *rwebp_anim_stream_take_pixels(rwebp_anim_stream_t *stream);

/* Lend output for an opaque full-frame VP8 replacement whose successor does
 * not need its pixels. Progressive streams may qualify from cached header
 * facts before the complete file arrives. Stride is in pixels (0 = width).
 * Unknown/dependent frames disable the previous lend and return false;
 * invalid strides leave it unchanged. EXIF-transformed frames use the
 * cached oriented canvas and decline direct output. NULL restores cached
 * decoder output. */
bool rwebp_anim_stream_set_output_stride(rwebp_anim_stream_t *stream,
      uint32_t *out, unsigned stride);

/* Select the channel order of subsequently emitted frames: non-zero
 * for ARGB words, zero for the default memory-order R,G,B,A.  The
 * order is a property of the compositing canvas, so a switch after
 * frames have been emitted converts the canvas in place once (a
 * single full-canvas pass); sub-frame decoding then stores the new
 * order directly at no per-frame cost.  Persists across rewind. */
void rwebp_anim_stream_set_argb(rwebp_anim_stream_t *stream, int argb);

RETRO_END_DECLS

#endif
