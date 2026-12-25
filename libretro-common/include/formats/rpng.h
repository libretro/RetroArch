/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rpng.h).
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

#ifndef __LIBRETRO_SDK_FORMAT_RPNG_H__
#define __LIBRETRO_SDK_FORMAT_RPNG_H__

#include <stdint.h>
#include <stddef.h>

#include <retro_common_api.h>

#include <boolean.h>
#include <streams/interface_stream.h>

RETRO_BEGIN_DECLS

typedef struct rpng rpng_t;

/* Buffers a decode can hand back for the next one to take instead of
 * allocating, for a caller that decodes many images of similar size in
 * a row - an APNG stream, every frame.  One per role; a slot holds at
 * most one buffer, kept if it is the larger.  See rpng.c. */
enum rpng_pool_slot
{
   RPNG_POOL_RING = 0,   /* inflate ring or earlier ICC scratch      */
   RPNG_POOL_OUT,        /* the decoded image, given back by the caller */
   RPNG_POOL_ICC,        /* reserved to preserve the pool layout */
   RPNG_POOL_SLOTS
};

struct trans_stream_backend;

struct rpng_pool
{
   bool reuse_decoder; /* keep the decoder independently of output ownership */
   rpng_t *idle;
   void  *buf[RPNG_POOL_SLOTS];
   size_t cap[RPNG_POOL_SLOTS];
   size_t output_bytes; /* latest owned output, including inflate padding */
   /* An inflate stream finished with, kept for the next decode when
    * its backend can reset one (trans_stream_backend.reset). */
   void  *stream;
   const struct trans_stream_backend *stream_backend;
};

rpng_t *rpng_alloc(void);
rpng_t *rpng_alloc_pooled(struct rpng_pool *pool);
/* Return the most recent pooled decode's owned pixels before the next
 * decode on this pool. A NULL pool just frees the allocation. */
void rpng_pool_recycle_output(struct rpng_pool *pool, void *pixels);
void rpng_pool_release(struct rpng_pool *pool);

bool rpng_is_valid(rpng_t *rpng);

bool rpng_set_buf_ptr(rpng_t *rpng, void *data, size_t len);

/* Prefix decoding support: rpng_set_avail declares how many bytes of
 * the buffer passed to rpng_set_buf_ptr are actually resident (a byte
 * count from the start; monotonic, clamped to the full length).  While
 * the resident frontier is below the full length, rpng_iterate_image
 * stops at a chunk that reaches past it with rpng_need_more() true -
 * distinct from a malformed or final chunk - so a caller feeding a
 * growing read can raise avail and iterate again.  Never calling
 * rpng_set_avail leaves the whole buffer resident (classic behaviour). */
void rpng_set_avail(rpng_t *rpng, size_t avail);
bool rpng_need_more(const rpng_t *rpng);

/* Prefix early-start gate: true once the resident bytes contain the
 * signature and the whole IHDR chunk (33 bytes), i.e. the chunk walk
 * can begin.  Mirrors rjpeg_header_ready. */
bool rpng_header_ready(const uint8_t *data, size_t len);

/* APNG (Animated PNG) streaming decode.  rpng_is_apng cheaply reports
 * whether a buffer carries an acTL animation-control chunk before the
 * first IDAT; a still PNG returns false and decodes through the ordinary
 * rpng path.  The stream emits composited RGBA frames one at a time onto
 * a persistent canvas (memory independent of frame count), mirroring the
 * rwebp_anim_stream / video-stream contract.  next() returns the canvas
 * (valid until the next call, do not free); NULL means end of one pass -
 * rewind to loop.  The buffer is BORROWED and must outlive the stream. */
typedef struct rpng_apng_stream rpng_apng_stream_t;

bool rpng_is_apng(const uint8_t *buf, size_t len);
/* As rpng_is_apng, but 'need_more' (may be NULL) is set when the answer
 * lies beyond the supplied bytes, so a caller probing a short header
 * prefix can tell that apart from a conclusive "still PNG". */
bool rpng_is_apng_ex(const uint8_t *buf, size_t len, int *need_more);
rpng_apng_stream_t *rpng_apng_stream_open(const uint8_t *buf, size_t len);
void rpng_apng_stream_close(rpng_apng_stream_t *s);
void rpng_apng_stream_get_info(const rpng_apng_stream_t *s,
      unsigned *width, unsigned *height, int *num_frames, int *loop_count);
const uint32_t *rpng_apng_stream_next(rpng_apng_stream_t *s,
      int *duration_ms);
bool rpng_apng_stream_set_argb(rpng_apng_stream_t *s, int argb);
void rpng_apng_stream_rewind(rpng_apng_stream_t *s);

/* Lend output storage for fully indexed, full-canvas SOURCE animations
 * without PREVIOUS disposal. Stride is in pixels (0 means width). False
 * leaves the previous output unchanged. Caller owns the buffer, which is
 * written only by next(); NULL restores the private canvas. */
bool rpng_apng_stream_set_output_stride(rpng_apng_stream_t *s,
      uint32_t *out, unsigned stride);

/* Progressive open needs the first animated data chunk header.
 * Raise avail as bytes arrive. A NULL frame with waiting() true leaves
 * the previous canvas intact and resumes on the next call. */
rpng_apng_stream_t *rpng_apng_stream_open_avail(const uint8_t *buf,
      size_t len, size_t avail, int *need_more);
/* During open, ensure makes [lo,hi) readable until the header and
 * colour setup are cached. Restore the window at media_floor before
 * playback. Ignored chunk bodies need not be mapped. */
typedef bool (*rpng_apng_ensure_t)(void *user, size_t lo, size_t hi);
rpng_apng_stream_t *rpng_apng_stream_open_window(const uint8_t *buf,
      size_t len, size_t prefix, rpng_apng_ensure_t ensure, void *user);
size_t rpng_apng_stream_feed_frontier(const rpng_apng_stream_t *s);
void rpng_apng_stream_set_avail(rpng_apng_stream_t *s, size_t avail);

/* consumed advances within IDAT/fdAT as input is drained. Rewind
 * requires restoring input from media_floor. next_span reports the
 * remaining indexed range, which may grow with additional chunks.
 * set_avail may also lower the readable bound for a moving window. */
size_t rpng_apng_stream_media_floor(const rpng_apng_stream_t *s);
size_t rpng_apng_stream_consumed(const rpng_apng_stream_t *s);
/* True after next() paused for more compressed input or a frame boundary. */
bool rpng_apng_stream_waiting(const rpng_apng_stream_t *s);

void rpng_apng_stream_next_span(const rpng_apng_stream_t *s,
      size_t *lo, size_t *hi);

void rpng_free(rpng_t *rpng);

bool rpng_iterate_image(rpng_t *rpng);

int rpng_process_image(rpng_t *rpng,
      void **data, size_t size, unsigned *width, unsigned *height,
      bool supports_rgba);

bool rpng_start(rpng_t *rpng);

/* After rpng_start, use this in place of iterate/process for a still
 * over a growing prefix. Raise rpng_set_avail on IMAGE_PROCESS_WAIT.
 * Keep the same pixels pointer between steps. END requires IEND. */
int rpng_stream_step(rpng_t *r, void **pixels, unsigned *width,
      unsigned *height, bool rgba);
/* Between steps, bytes below this offset may be discarded, keeping
 * the base address stable. Restore them before replay. */
size_t rpng_stream_consumed(const rpng_t *r);
/* acTL before IDAT, or -1 until IEND. */
int rpng_stream_apng(const rpng_t *r);

/* What the image header says, as the PNG stores it: @color_type and
 * @depth are IHDR's (0 gray, 2 RGB, 3 palette, 4 gray+alpha, 6 RGBA; 1
 * to 16 bits), @interlace is 1 for Adam7, and @has_trns says a tRNS
 * chunk was seen - final once rpng_iterate_image has walked the chunks
 * (returned false), since tRNS sits between IHDR and the image data.
 * Returns false before IHDR has been read. */
struct rpng_info
{
   unsigned width;
   unsigned height;
   uint8_t  depth;
   uint8_t  color_type;
   uint8_t  interlace;
   uint8_t  has_trns;
};

bool rpng_get_info(const rpng_t *rpng, struct rpng_info *info);

/* Decode into the caller's memory instead of a buffer rpng allocates:
 * @dst holds the image's rows @stride pixels apart (at least its
 * width), 32 bits a pixel in the format rpng_process_image is asked
 * for, and rpng_process_image hands back @dst as the image, which the
 * caller keeps (it is not to be freed as an allocated one would be).
 * Set after the chunk walk and before the first rpng_process_image;
 * NULL goes back to allocating. Pixels between a row's end and the
 * next row's start are not written.
 * Returns false when it is too late, IHDR has not been read, or @stride
 * is short of the width. */
bool rpng_set_output(rpng_t *rpng, uint32_t *dst, size_t stride);

/* Where a decode's rows go instead of an image (rpng_set_rows):
 *   size  the image's size, before any row; false: the image is made
 *         as without rpng_set_rows (NULL: any size)
 *   done  row y, 0 to height - 1 in order, width 32-bit pixels in the
 *         format rpng_process_image is asked for, in byte order (as an
 *         image's words lie on a little-endian host); valid until the
 *         call returns */
struct rpng_out_rows
{
   bool (*size)(void *user, unsigned width, unsigned height);
   void (*done)(void *user, unsigned y, const uint8_t *px);
   void  *user;
};

/* Before the first rpng_process_image: the decode, in its steps as
 * ever, hands its rows to @rows, and the IMAGE_PROCESS_END that
 * finishes it gives no image (*buf NULL), so the image is never made
 * whole (an interlaced one keeps its even rows until its last pass
 * brings the odd ones between them).  One decoded to 10-bit, one given
 * rpng_set_output, or one whose size @rows declines is made as without
 * the call.  For that one image; @rows stays the caller's until then.
 * Returns false once the decode has begun. */
bool rpng_set_rows(rpng_t *rpng, const struct rpng_out_rows *rows);

/* Source pixel format for the encoder.  Bytes-per-pixel alone cannot
 * select the 32-bit path: ARGB32 and RGBA32 are both four bytes per
 * pixel and differ only in channel order, so the format is carried
 * explicitly and the PNG depth/colour type derived from it. */
enum rpng_pixfmt
{
   RPNG_PIXFMT_BGR24 = 0,
   RPNG_PIXFMT_ARGB32,
   RPNG_PIXFMT_RGBA32,
   RPNG_PIXFMT_RGB48,
   /* 32-bit X8R8G8B8 (RETRO_PIXEL_FORMAT_XRGB8888) and 16-bit R5G6B5
    * (RETRO_PIXEL_FORMAT_RGB565) sources, encoded as 8-bit RGB
    * (colour type 2).  The per-row conversion happens inside the
    * encoder, so callers can feed core framebuffers directly instead
    * of allocating a whole-frame BGR24 conversion buffer first.
    * RGB565 expands channels as (c << 3) | (c >> 2) (and the 6-bit
    * green as (g << 2) | (g >> 4)), matching conv_rgb565_bgr24 in the
    * scaler, so the emitted pixels are identical to the historical
    * convert-then-encode path. */
   RPNG_PIXFMT_XRGB8888,
   RPNG_PIXFMT_RGB565,
   /* 32-bit X8B8G8R8 - R,G,B,X ascending in memory, the RGBA32 byte
    * order with its fourth byte ignored - encoded as 8-bit RGB (colour
    * type 2), converted per row inside the encoder like XRGB8888. */
   RPNG_PIXFMT_XBGR8888
};

struct rpng_hdr_metadata;

/* Pure encode into an already-open intfstream (file, memory, or
 * custom).  This is the core entry point: everything else - the
 * *_string buffer encoders here and the deprecated path wrappers in
 * file/rpng_file.c - is built on top of it.  `pitch` is the row stride in
 * bytes and may be negative to walk a bottom-up source top-down.
 * Peak scratch memory is a handful of rows regardless of image size;
 * output is produced in ~16 KiB IDAT chunks as compression proceeds. */
bool rpng_save_image_stream_fmt(const uint8_t *data,
      intfstream_t *intf_s, unsigned width, unsigned height, signed pitch,
      enum rpng_pixfmt fmt, const struct rpng_hdr_metadata *hdr);

/* The same encode in steps, for a caller that must not hold its thread
 * for the whole image: begin writes the header, each step encodes rows
 * while within(userdata) returns true, asked before every row (the
 * first row of a step runs whatever the answer; NULL means to the
 * end), and the step that encodes the last row writes the rest of the
 * file.  The output is byte-identical to the one-go
 * encode.  data must stay valid until the encode is done.
 *
 * rpng_encode_begin returns NULL on failure; rpng_encode_step returns 0
 * with rows left, 1 once the file is complete, -1 on an error; free the
 * encoder with rpng_encode_free either way, done or abandoned.  The
 * stream stays the caller's. Keep its cursor and memory binding
 * exclusive to the encoder until it is freed. */
typedef struct rpng_encoder rpng_encoder_t;

rpng_encoder_t *rpng_encode_begin(const uint8_t *data,
      intfstream_t *intf_s, unsigned width, unsigned height, signed pitch,
      enum rpng_pixfmt fmt, const struct rpng_hdr_metadata *hdr);
/* Point sample a BGR24, XRGB8888 or RGB565 source directly into the
 * encoder rows. Both output axes must fit the source. Same borrowed
 * input lifetime and signed pitch as rpng_encode_begin. */
rpng_encoder_t *rpng_encode_begin_thumbnail(const uint8_t *data,
      intfstream_t *intf_s, unsigned src_width, unsigned src_height,
      signed pitch, enum rpng_pixfmt fmt, unsigned width, unsigned height);
/* Start a new image, optionally reusing a completed encoder and its
 * compressor. Consumes e even on failure. Pass NULL for a fresh encoder.
 * Different source and output sizes use the thumbnail rules above and
 * require a NULL HDR argument. */
rpng_encoder_t *rpng_encode_restart(rpng_encoder_t *e, const uint8_t *data,
      intfstream_t *intf_s, unsigned src_width, unsigned src_height,
      signed pitch, enum rpng_pixfmt fmt, unsigned width, unsigned height,
      const struct rpng_hdr_metadata *hdr);

int rpng_encode_step(rpng_encoder_t *e,
      bool (*within)(void *userdata), void *userdata);
void rpng_encode_free(rpng_encoder_t *e);
/* Consume the encoder, keeping at most one completed workspace in
 * screenshot builds. Drain the cache after all workers have stopped. */
void rpng_encode_recycle(rpng_encoder_t *e);
void rpng_encode_cache_free(void);

/* Bytes-per-pixel variant of rpng_save_image_stream_fmt, kept for
 * callers that predate the format enum: 3 = BGR24, 4 = ARGB32,
 * 6 = RGB48.  RGBA32 is only reachable through the fmt entry point. */
bool rpng_save_image_stream(const uint8_t *data, intfstream_t *intf_s,
      unsigned width, unsigned height, signed pitch, unsigned bpp,
      const struct rpng_hdr_metadata *hdr);

/* Deprecated path-based convenience wrappers (open + stream encode +
 * close), implemented in file/rpng_file.c so the pure encoder TU carries no
 * filesystem dependency.  Prefer the *_string entry points plus a
 * single filestream_write_file() at the edge, or the stream entry
 * points above. */
bool rpng_save_image_argb(const char *path, const uint32_t *data,
      unsigned width, unsigned height, unsigned pitch);
bool rpng_save_image_bgr24(const char *path, const uint8_t *data,
      unsigned width, unsigned height, unsigned pitch);

/* As rpng_save_image_argb, but the source is plain RGBA byte order:
 * R,G,B,A ascending in memory, i.e. the uint32_t 0xAABBGGRR on a
 * little-endian host.  This is what GL_RGBA / VK_FORMAT_R8G8B8A8
 * readbacks and most texture caches hold, and it is also PNG's own
 * colour-type-6 channel order, so this path swizzles nothing.  pitch is
 * in bytes. */
bool rpng_save_image_rgba(const char *path, const uint8_t *data,
      unsigned width, unsigned height, unsigned pitch);

/* Pure encode: returns a heap buffer holding the complete PNG file and
 * stores its size in *bytes.  Caller frees.  Pair with e.g.
 * filestream_write_file() to save to disk with a single bulk write. */
uint8_t* rpng_save_image_xrgb_string(const uint32_t *pixels, unsigned width,
      unsigned height, bool xbgr, uint64_t *bytes);
uint8_t* rpng_save_image_bgr24_string(const uint8_t *data,
      unsigned width, unsigned height, signed pitch, uint64_t *bytes);

/* Leave prefix bytes unused before the PNG and retain spare capacity.
 * Both outputs are required. The PNG begins at result + prefix and
 * occupies *bytes bytes. *allocated includes the prefix and spare space.
 * Free the returned allocation base, not the PNG pointer. */
uint8_t* rpng_save_image_bgr24_prefixed(const uint8_t *data,
      unsigned width, unsigned height, signed pitch, size_t prefix,
      uint64_t *bytes, size_t *allocated);

/* Optional HDR colour-space signalling, written as PNG 3rd-edition
 * cICP / cLLI / mDCV chunks. These label the colour space and light
 * levels; they do not alter the pixel data (which for an HDR image is
 * expected to already be encoded, e.g. PQ). For HDR10 use cICP code
 * points primaries=9 (BT.2100), transfer=16 (PQ), matrix=0 (always 0
 * for PNG, since PNG stores RGB), full_range=1. */
struct rpng_hdr_metadata
{
   /* cICP - always written when this struct is passed. */
   uint8_t colour_primaries;      /* H.273 code point, e.g. 9 = BT.2100  */
   uint8_t transfer_function;     /* H.273 code point, e.g. 16 = PQ      */
   uint8_t matrix_coefficients;   /* Must be 0 for PNG (RGB).            */
   uint8_t video_full_range_flag; /* 1 = full range, 0 = narrow.        */

   /* cLLI - written when either value is non-zero. Units: cd/m^2. */
   float max_cll;                 /* Maximum Content Light Level.        */
   float max_fall;                /* Maximum Frame-Average Light Level.  */

   /* mDCV - written when write_mdcv is true. Chromaticities in xy,
    * luminance in cd/m^2. Primaries are ordered R, G, B. */
   uint8_t write_mdcv;
   float primary_chromaticity[3][2]; /* R,G,B -> {x,y}                   */
   float white_point[2];             /* {x,y}                           */
   float max_luminance;              /* Mastering display max, cd/m^2.   */
   float min_luminance;              /* Mastering display min, cd/m^2.   */
};

/* As rpng_save_image_bgr24_string, but also writes the given HDR
 * colour-space chunks (cICP, and cLLI / mDCV as populated). Passing
 * NULL for hdr is identical to rpng_save_image_bgr24_string. */
uint8_t* rpng_save_image_bgr24_hdr_string(const uint8_t *data,
      unsigned width, unsigned height, signed pitch,
      const struct rpng_hdr_metadata *hdr, uint64_t *bytes);

/* Encode a 16-bit-per-channel RGB image (three uint16_t per pixel, in
 * host byte order, R,G,B order) as a 48-bit PNG, optionally with the
 * given HDR colour-space chunks. This is the higher-precision companion
 * to the 8-bit bgr24 path, suitable for HDR content. `pitch` is the
 * row stride in BYTES (typically width * 6). Samples are written to the
 * PNG big-endian per the spec. */
uint8_t* rpng_save_image_rgb48_hdr_string(const uint16_t *data,
      unsigned width, unsigned height, signed pitch,
      const struct rpng_hdr_metadata *hdr, uint64_t *bytes);

/* As rpng_save_image_rgb48_hdr_string, but writes directly to a file
 * at @path. `pitch` is the row stride in bytes (typically width * 6). */
bool rpng_save_image_rgb48_hdr(const char *path, const uint16_t *data,
      unsigned width, unsigned height, unsigned pitch,
      const struct rpng_hdr_metadata *hdr);

/* After a successful decode, retrieve any HDR colour-space metadata
 * parsed from cICP / cLLI / mDCV chunks. Returns true and fills *out
 * when the image carried a cICP chunk; returns false otherwise (in
 * which case the image should be treated as sRGB). */
bool rpng_get_hdr_metadata(rpng_t *rpng, struct rpng_hdr_metadata *out);

/* Request native 10-bit output: when set before decoding, a 16-bit RGB
 * source is decoded to packed XRGB2101010 (R in bits [29:20], G [19:10],
 * B [9:0]) instead of being narrowed to 8-bit ARGB, letting HDR PNGs feed
 * a 10-bit display path. Ignored for 8-bit sources and for RGBA. */
void rpng_set_want_10bit(rpng_t *rpng, int want);

/* Before decoding: the samples as they are stored, whatever colour space
 * the image names. For images that hold data, a game's textures say. */
void rpng_set_raw_colour(rpng_t *rpng, bool raw);

/* True when the decode produced packed 10-bit output (10-bit was requested
 * and the source is a 16-bit RGB image). */
bool rpng_is_10bit(const rpng_t *rpng);

RETRO_END_DECLS

#endif
