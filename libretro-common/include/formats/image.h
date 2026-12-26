/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (image.h).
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

#ifndef __RARCH_IMAGE_CONTEXT_H
#define __RARCH_IMAGE_CONTEXT_H

#include <stdint.h>
#include <stddef.h>

#include <retro_common_api.h>
#include <retro_inline.h>

#include <boolean.h>
#include <formats/video_hw_frame.h>
#include <formats/video_audio_track.h>

RETRO_BEGIN_DECLS

struct data_transfer;

enum image_process_code
{
   IMAGE_PROCESS_ERROR     = -2,
   IMAGE_PROCESS_ERROR_END = -1,
   IMAGE_PROCESS_NEXT      =  0,
   IMAGE_PROCESS_END       =  1,
   /* The transfer cannot advance until more of the file has been read
    * into the buffer (see image_transfer_set_avail); nothing was
    * consumed.  Only the video still decoders (WEBM, MP4) return
    * this, and only after the caller opts in by setting an avail
    * short of the full length. */
   IMAGE_PROCESS_WAIT      =  2
};

struct texture_compressed;  /* defined below, after enum image_type_enum */

/* An 8-bit YCbCr 4:2:0 frame where it lies. Plane 0 is luma; planes
 * 1 and 2 are Cb and Cr, @chroma_step bytes between neighbours (1 for
 * I420; 2 for NV12, whose one interleaved plane is planes 1 and 2 at
 * offsets 0 and 1). Strides in bytes; @yuv is IMAGE_YUV_FLAG_*
 * (formats/image_yuv_blit.h). */
struct texture_planar
{
   const uint8_t *planes[3];
   unsigned strides[3];
   unsigned chroma_step;
   unsigned yuv;
};

struct texture_image
{
   uint32_t *pixels;
   unsigned width;
   unsigned height;
   bool supports_rgba;
   /* When true, ->pixels holds packed XRGB2101010 (10-bit per channel,
    * bits [29:20]=R [19:10]=G [9:0]=B) rather than 8-bit RGBA/BGRA. Only
    * uploaded as such by drivers that answer TEXTURE_GPU_FORMAT_RGB10A2;
    * others get an 8-bit copy via image_texture_narrow_10bit(). */
   bool pix10;
   /* When true, ->pixels holds RGBA half floats, eight bytes a pixel in
    * memory order R,G,B,A - linear light, which no 8-bit encoding
    * covers - rather than 32-bit texels. Only uploaded by drivers that
    * answer TEXTURE_GPU_FORMAT_RGBA16F; exclusive with ->pix10. */
   bool fp16;
   /* Optional GPU-native compressed payload (BCn).  When non-NULL a
    * capable driver may upload it directly and leave ->pixels NULL;
    * image_texture_realize_rgba() decodes to ->pixels on demand for
    * drivers that cannot sample the format. */
   struct texture_compressed *compressed;
   /* When non-NULL the frame is this, ->pixels is NULL, and only a
    * driver answering TEXTURE_GPU_FORMAT_YUV420 is given it. */
   const struct texture_planar *planar;
};

enum image_type_enum
{
   IMAGE_TYPE_NONE = 0,
   IMAGE_TYPE_PNG,
   IMAGE_TYPE_JPEG,
   IMAGE_TYPE_BMP,
   IMAGE_TYPE_TGA,
   IMAGE_TYPE_WEBP,
   IMAGE_TYPE_DDS,
   IMAGE_TYPE_WEBM,
   IMAGE_TYPE_MP4,
   IMAGE_TYPE_GIF,
   IMAGE_TYPE_PDF,
   IMAGE_TYPE_AVI
};

static INLINE bool image_type_is_movie(enum image_type_enum type)
{
   return type == IMAGE_TYPE_MP4 || type == IMAGE_TYPE_WEBM || type == IMAGE_TYPE_AVI;
}

#define IMAGE_MAX_MIPS 16

/* Several MIPS toolchains (RS90/Dingux, PSP, PS2, ...) predefine the bare
 * macro `mips` as 1 in GNU mode, which collides with the `mips` field of
 * struct texture_compressed below (and every `->mips` access downstream).
 * RA never uses the legacy macro (it uses __mips__), so drop it here. */
#ifdef mips
#undef mips
#endif

/* GPU-native compressed texture formats (block-compressed).  Producers
 * (currently the DDS loader) report one of these when a texture can be
 * uploaded to the GPU as-is; capable drivers skip the CPU decode to
 * RGBA8 entirely.  Extend with ETC2 or ASTC entries later. */
enum texture_gpu_format
{
   TEXTURE_GPU_FORMAT_NONE = 0,
   TEXTURE_GPU_FORMAT_BC1,       /* DXT1               */
   TEXTURE_GPU_FORMAT_BC2,       /* DXT3               */
   TEXTURE_GPU_FORMAT_BC3,       /* DXT5               */
   TEXTURE_GPU_FORMAT_BC4,       /* RGTC1 (1 channel)  */
   TEXTURE_GPU_FORMAT_BC5,       /* RGTC2 (2 channel)  */
   TEXTURE_GPU_FORMAT_BC6H_UF,   /* BPTC unsigned HDR  */
   TEXTURE_GPU_FORMAT_BC6H_SF,   /* BPTC signed HDR    */
   TEXTURE_GPU_FORMAT_BC7,       /* BPTC LDR           */
   /* Not a compressed payload and never on a texture_compressed:
    * packed XRGB2101010 in ->pixels, flagged by ->pix10. Asked of
    * supports_texture_format to learn whether the driver's load and
    * in-place update sample it as 10-bit rather than reading its words
    * as 8-bit texels. */
   TEXTURE_GPU_FORMAT_RGB10A2,
   /* Likewise uncompressed: RGBA half floats in ->pixels, flagged by
    * ->fp16, eight bytes a pixel in memory order R,G,B,A. Asked of
    * supports_texture_format to learn whether the driver's load and
    * in-place update keep them as floats. */
   TEXTURE_GPU_FORMAT_RGBA16F,
   /* Asked of supports_texture_format to learn whether an RGBA16F
    * texture drawn in the menu or over content is shown as linear
    * scRGB - 1.0 at 80 nits, the 709 primaries - rather than as an
    * SDR-encoded one: true only while the output is HDR. */
   TEXTURE_GPU_FORMAT_SCRGB,
   /* 8-bit YCbCr 4:2:0 on ->planar (I420 or NV12), converted to RGB
    * on the GPU: whether load_texture and update_texture take one. */
   TEXTURE_GPU_FORMAT_YUV420,
   /* Capability, not a storage format: YUV420 uploads consume padded
    * rows without a separate API upload per row. A decoder may lend
    * its padded planes instead of packing another frame with this. */
   TEXTURE_GPU_FORMAT_YUV420_STRIDED
};

/* Numeric mip layout reported by a loader without decoding.  Offsets are
 * byte offsets from the start of the source file buffer. */
struct image_gpu_layout
{
   enum texture_gpu_format format;
   unsigned                num_mips;
   unsigned                width[IMAGE_MAX_MIPS];
   unsigned                height[IMAGE_MAX_MIPS];
   size_t                  offset[IMAGE_MAX_MIPS];
   size_t                  size[IMAGE_MAX_MIPS];
};

struct texture_mip
{
   const void *data;
   unsigned    width;
   unsigned    height;
   size_t      size;
};

/* Owned, self-contained compressed payload carried on a texture_image.
 * storage holds the source file (so the mip pointers outlive the
 * loader's buffer), a private copy or, with source set, the
 * data_transfer it was read into, and doubles as the input for the CPU
 * decode fallback in image_texture_realize_rgba(). */
struct texture_compressed
{
   void                    *storage;
   void                    *source;
   size_t                   storage_len;
   struct texture_mip      *mips;
   unsigned                 num_mips;
   enum texture_gpu_format  format;
   enum image_type_enum     type;      /* for the CPU-decode fallback */
};

enum image_type_enum image_texture_get_type(const char *path);

/* For a NUL-terminated path with known byte length (excluding NUL). */
enum image_type_enum image_texture_get_type_len(const char *path, size_t len);

/* Borrow a NUL-terminated extension without its leading dot. */
enum image_type_enum image_texture_get_type_ext(const char *ext);

/* ---- The still loader ----------------------------------------------
 * One decoder for every still the frontend or a core takes from a
 * file: the bytes are the caller's, read whole or still arriving, and
 * the decode runs in steps that stop at a time budget, at an abort
 * hook, or at the byte frontier. image_texture_load() is this loader
 * run to completion in one call. */

/* Pixel layouts, a bit each, so a consumer can accept several and a
 * producer pick the best it can emit. A name is a promise about the
 * layout, not about any consumer taking it. The frontend's surfaces
 * and a core's own renderer name formats the same way. */
enum image_pixfmt
{
   /* 8 bits a channel in a 32-bit word, ARGB or memory-order RGBA */
   IMAGE_PIXFMT_8888     = (1 << 0),
   /* XRGB2101010: bits [29:20]=R [19:10]=G [9:0]=B */
   IMAGE_PIXFMT_2101010  = (1 << 1),
   /* Half float a channel, linear scRGB (1.0 = 80 nits) */
   IMAGE_PIXFMT_FP16     = (1 << 2),
   IMAGE_PIXFMT_FP32     = (1 << 3),
   IMAGE_PIXFMT_565      = (1 << 4),
   IMAGE_PIXFMT_4444     = (1 << 5),
   /* GX RGBA8, the GameCube/Wii layout: 4x4 tiles of 64 bytes, the AR
    * halves of a tile's 16 texels then their GB halves, both axes
    * multiples of 4 (image_texture_tile_gx) */
   IMAGE_PIXFMT_GX_RGBA8 = (1 << 6),
   /* YCbCr 4:2:0, as video decoders and cameras produce it: a luma
    * plane, then chroma at half resolution on both axes. I420 has the
    * two chroma planes apart, NV12 interleaves them Cb,Cr in one, P010
    * is NV12 with 16-bit samples holding 10 bits in the high bits. */
   IMAGE_PIXFMT_I420     = (1 << 7),
   IMAGE_PIXFMT_NV12     = (1 << 8),
   IMAGE_PIXFMT_P010     = (1 << 9),
   /* GPU-only Y,Cb,Cr integer samples in an RGBA16F texel. */
   IMAGE_PIXFMT_YUV8_FP16  = (1 << 10),
   IMAGE_PIXFMT_YUV10_FP16 = (1 << 11)
};

#define IMAGE_PIXFMT_PLANAR \
   (IMAGE_PIXFMT_I420 | IMAGE_PIXFMT_NV12 | IMAGE_PIXFMT_P010)

/* Planes of one image_pixfmt bit */
#define IMAGE_PIXFMT_PLANES(f) \
   (((f) & IMAGE_PIXFMT_I420) ? 3u \
   : ((f) & (IMAGE_PIXFMT_NV12 | IMAGE_PIXFMT_P010)) ? 2u : 1u)

/* Bytes a texel of a packed format takes, or a luma sample of a planar
 * one */
#define IMAGE_PIXFMT_BPP(f) \
   (((f) & IMAGE_PIXFMT_FP32) ? 16u \
   : ((f) & (IMAGE_PIXFMT_FP16 | IMAGE_PIXFMT_YUV8_FP16 \
         | IMAGE_PIXFMT_YUV10_FP16)) ? 8u \
   : ((f) & (IMAGE_PIXFMT_565 | IMAGE_PIXFMT_4444 | IMAGE_PIXFMT_P010)) ? 2u \
   : ((f) & (IMAGE_PIXFMT_I420 | IMAGE_PIXFMT_NV12)) ? 1u : 4u)

/* Bytes of a whole tightly packed @w x @h frame, every plane of it */
#define IMAGE_PIXFMT_FRAME_SIZE(f, w, h) \
   ((size_t)(w) * (size_t)(h) * IMAGE_PIXFMT_BPP(f) \
    + (((f) & IMAGE_PIXFMT_PLANAR) \
      ? 2u * (((size_t)(w) + 1) >> 1) * (((size_t)(h) + 1) >> 1) \
        * IMAGE_PIXFMT_BPP(f) : 0u))

/* What the caller takes of a still, asked of it once by whoever knows
 * (the video driver, a core's own renderer) and handed down. Zero is
 * the ordinary 8-bit image, ARGB words. */
typedef struct
{
   /* Memory-order R,G,B,A rather than ARGB words */
   bool rgba;
   /* XRGB2101010 where the file has more than 8 bits a channel */
   bool want_10bit;
   /* Linear scRGB half floats where the source is HDR (video stills) */
   bool want_fp16;
   /* A GPU-native compressed payload (BCn) as it lies in the file,
    * rather than its CPU decode; the caller then samples it as such or
    * decodes it later with image_texture_realize_rgba() */
   bool want_compressed;
   /* Permit reduced progressive JPEG reconstruction for a capped
    * row sink. Its source dimensions and filtering may then differ
    * from a full decode followed by image_texture_scale. */
   bool jpeg_thumbnail;
} image_texture_request_t;

typedef struct image_loader image_loader_t;

enum image_loader_state
{
   IMAGE_LOADER_ERROR = -1,
   IMAGE_LOADER_RUNNING,   /* more steps to take */
   IMAGE_LOADER_WAIT,      /* needs bytes not yet available */
   IMAGE_LOADER_DONE       /* image_loader_finish() has the image */
};

/* Whether a decode of @type may start on the first @avail bytes of
 * a file still being read: the header is resident for the decoders
 * that paint from a prefix (PNG, JPEG, TGA, BMP, GIF, WebP and video
 * stills). On false, retry after a refill or start with the whole file. */
bool image_loader_ready(enum image_type_enum type,
      const void *buf, size_t avail);

/* A loader for a still of @type. JPEG/WebP EXIF orientation is applied
 * after any row-sink reduction; returned dimensions match displayed pixels.
 * Raw codec row APIs retain coded order. @req may be NULL for the ordinary
 * image. NULL when out of memory. */
image_loader_t *image_loader_new(enum image_type_enum type,
      const image_texture_request_t *req);

/* For callers with a shared allocation: supply naturally aligned storage
 * of at least image_loader_size() bytes, valid until image_loader_free().
 * The loader releases its resources but leaves this storage to the caller. */
size_t image_loader_size(void);
image_loader_t *image_loader_init_inplace(void *storage, size_t size,
      enum image_type_enum type, const image_texture_request_t *req);

/* The file's bytes: @buf of @len bytes once fully read, of which
 * @avail are resident now (@len for a whole file). The buffer is the
 * caller's and stays where it is until the loader is freed. False
 * when the decoder refused the start. */
bool image_loader_start(image_loader_t *l, const void *buf, size_t len,
      size_t avail);

/* Where a row decode's rows go: begin is told the size and returns
 * the sink's state, or NULL to decline the image; put is shown each
 * row (4-byte pixels in memory order) once; finish yields the image,
 * a malloc'd surface, or false; release ends the state either way. */
struct image_row_sink
{
   void *(*begin)(unsigned width, unsigned height, unsigned cap);
   void  (*put)(void *state, unsigned y, const uint8_t *px);
   bool  (*finish)(void *state, uint32_t **pixels, unsigned *width,
         unsigned *height);
   void  (*release)(void *state);
};

/* With a NULL begin, the sink is the first member of this type.
 * A sink that owns its output may return dimensions and NULL pixels
 * from finish, keeping the storage outside the texture_image. */
struct image_row_sink_context
{
   struct image_row_sink sink;
   void *(*begin_context)(void *user, unsigned width, unsigned height);
   void *user;
};

/* Before image_loader_start: where the decoder has a row decode (PNG,
 * JPEG, TGA, BMP, lossy WebP) the rows go to @sink with @cap instead of a full-size surface,
 * the decode running in its steps and against the frontier as ever;
 * when @sink declines the image at its size, the ordinary decode runs.
 * 0 or NULL: never. */
void image_loader_set_row_sink(image_loader_t *l, unsigned cap,
      const struct image_row_sink *sink);

/* image_texture_scale's downscale as a row sink, for
 * image_loader_set_row_sink with the cap the image is headed for: an
 * image that scale would box-reduce goes straight to its capped size,
 * bit for bit what the scale makes of the whole decode (which then
 * leaves it as it is), and the full-size surface is never made.
 * In formats/image_texture_scale.c. */
extern const struct image_row_sink image_texture_downscale_sink;

/* @dt holds the bytes given to image_loader_start, and may be kept
 * instead of copied should the image be a compressed payload. Afterwards
 * image_loader_source_kept() says whether the image now owns @dt. */
void image_loader_keep_source(image_loader_t *l, void *dt);
bool image_loader_source_kept(const image_loader_t *l);

/* More of the file has arrived: the first @avail bytes are resident
 * ((size_t)-1: all of them). */
void image_loader_set_avail(image_loader_t *l, size_t avail);

/* Asked between steps of the decode: true abandons it, and the loader
 * reports IMAGE_LOADER_ERROR. For decodes that must stop promptly at
 * shutdown or once their result is no longer wanted. */
void image_loader_set_abort(image_loader_t *l,
      bool (*should_abort)(void *ud), void *ud);

/* Decode until @now's clock reaches @deadline, at least one iteration
 * and, between a transfer and its pixels, never both in one step;
 * @now NULL runs until the decode is done, aborts, or wants bytes. */
enum image_loader_state image_loader_step(image_loader_t *l,
      int64_t (*now)(void), int64_t deadline);

#if defined(HAVE_RJPEG) || defined(HAVE_RPNG) || defined(HAVE_RWEBP) \
      || defined(HAVE_RBMP) || defined(HAVE_RTGA) || defined(HAVE_RGIF)
#define IMAGE_LOADER_HAS_WINDOW 1
bool image_loader_window_supported(enum image_type_enum type);

/* Drive a fresh supported still loader over an exclusive zero-keep window.
 * Keep the same window alive through loader teardown. RUNNING includes
 * input waits, with one additional 64 KiB read per call at most
 * during normal iteration. */
struct data_transfer;
enum image_loader_state image_loader_step_window(image_loader_t *l,
      struct data_transfer *dt, int64_t (*now)(void), int64_t deadline);
#endif

#ifdef HAVE_RJPEG
enum image_loader_state image_loader_step_jpeg_window(image_loader_t *l,
      struct data_transfer *dt, int64_t (*now)(void), int64_t deadline);
/* Let timed steps yield at progressive scan boundaries. Poll for
 * previews after each step. Blocking loads continue uninterrupted. */
void image_loader_enable_jpeg_previews(image_loader_t *l);
/* At most once per stage. On success the caller owns the preview. */
bool image_loader_jpeg_preview(image_loader_t *l, struct texture_image *img);
#endif

/* The decoded image, the loader's no more: @img's pixels or compressed
 * payload are the caller's to free with image_texture_free(). Only
 * after IMAGE_LOADER_DONE. */
bool image_loader_finish(image_loader_t *l, struct texture_image *img);

/* Whether the loader's PNG is animated: 1 yes, 0 a still, -1 unknown
 * (not a PNG, or the file is not wholly resident). */
int image_loader_png_probe(const image_loader_t *l);

/* The animation stream a video still's decode opened, detached for
 * the caller to play on; NULL when there is none. The stream borrows
 * the loader's buffer, which the caller keeps alive for it. */
void *image_loader_detach_anim_stream(image_loader_t *l);

void image_loader_free(image_loader_t *l);

/* Resample a decoded still in place: a whole-factor upscale when an
 * edge is under @upscale_threshold, then a box reduction to keep the
 * longer edge within @downscale_cap; 0 skips either. Half-float
 * images are left as they are. In formats/image_texture_scale.c,
 * which brings the scaler with it. */
bool image_texture_scale(struct texture_image *img,
      unsigned upscale_threshold, unsigned downscale_cap);

/* image_texture_scale's downscale to @cap of a @w x @h image, fed a
 * source row at a time instead of a whole decoded surface, so the
 * full-size image never exists: the box stage sums rows as they come,
 * and for an image given top-down the sinc stage runs as they come
 * too, straight into the result.  NULL when the downscale would leave
 * the image as it is, or there is nothing to gain over the whole
 * decode.  Rows are 4-byte
 * pixels in memory order, each given once, top-down or bottom-up;
 * finish yields what image_texture_scale would have, bit for bit, as
 * a malloc'd surface the caller owns.  8-bit images only.  In
 * formats/image_texture_scale.c. */
typedef struct image_box_rows image_box_rows_t;
image_box_rows_t *image_box_rows_new(unsigned w, unsigned h, unsigned cap);
void image_box_rows_put(image_box_rows_t *b, unsigned y,
      const uint8_t *px);
bool image_box_rows_finish(image_box_rows_t *b, uint32_t **pixels,
      unsigned *width, unsigned *height);
void image_box_rows_free(image_box_rows_t *b);

bool image_texture_load_buffer(struct texture_image *img,
   enum image_type_enum type, void *s, size_t len);

/* The loader run to completion over a whole buffer, with @req naming
 * what the caller takes (NULL: the ordinary image). The abort hook is
 * asked between steps; it may be NULL. False leaves @img empty. Loading
 * by path - image_texture_load and the rest - is in
 * <streams/image_texture_file.h>. */
bool image_texture_load_buffer_request(struct texture_image *img,
      enum image_type_enum type, const void *buf, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud);

/* image_texture_load_buffer_request over bytes @keep, a data_transfer,
 * holds: an image that can go on reading them (a compressed texture)
 * takes @keep, frees it with itself and sets *@kept; *@png_probe, where
 * not NULL, says whether the bytes are an animated PNG - 1 yes, 0 a
 * still, -1 not a PNG or no decode. @keep and @kept may be NULL. */
bool image_texture_load_buffer_probe(struct data_transfer *keep,
      bool *kept, struct texture_image *img,
      enum image_type_enum type, const void *buf, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud, int *png_probe);

/* image_texture_load_buffer_probe with the rows going to @sink with
 * @cap (image_loader_set_row_sink) where the decoder can: with
 * image_texture_downscale_sink, the image headed for
 * image_texture_scale(..., @cap) made at that size, never whole. */
bool image_texture_load_buffer_sink(struct data_transfer *keep,
      bool *kept, struct texture_image *img,
      enum image_type_enum type, const void *buf, size_t len,
      const image_texture_request_t *req, unsigned cap,
      const struct image_row_sink *sink);

/* image_texture_load_buffer_sink with an abort hook, asked between
 * steps as image_texture_load_buffer_request's is (may be NULL) */
bool image_texture_load_buffer_sink_ex(struct data_transfer *keep,
      bool *kept, struct texture_image *img,
      enum image_type_enum type, const void *buf, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud,
      unsigned cap, const struct image_row_sink *sink);

struct rpng_pool;
bool image_texture_load_buffer_sink_pooled(struct rpng_pool *pool,
      struct data_transfer *keep,
      bool *kept, struct texture_image *out_img,
      enum image_type_enum type, const void *ptr, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *abort_ud, int *png_probe,
      unsigned cap, const struct image_row_sink *sink);

/* As above, also returning the PNG animation verdict from the decoded bytes. */
bool image_texture_load_buffer_sink_probe(struct data_transfer *keep,
      bool *kept, struct texture_image *out_img,
      enum image_type_enum type, const void *ptr, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *abort_ud, int *png_probe,
      unsigned cap, const struct image_row_sink *sink);

#ifdef IMAGE_LOADER_HAS_WINDOW
/* Synchronously decode a borrowed window. The caller retains the
 * transfer and releases it after this call. */
bool image_texture_load_window_sink_probe(struct data_transfer *window,
      struct texture_image *out_img, enum image_type_enum type,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud, int *png_probe,
      unsigned cap, const struct image_row_sink *sink);
#endif

/* Run @fn for every index below @n, across the cores at once where
 * there are threads: on Apple over the dispatch pool, elsewhere on
 * threads of its own with the caller working alongside, and in order
 * on one thread where there is only one. Returns once every call has.
 * In formats/image_texture_set.c. */
void image_texture_set_run(unsigned n,
      void (*fn)(unsigned i, void *ud), void *ud);

bool image_texture_set_has_pool(void);

/* Join a small batch on system workers where available, otherwise
 * run serially. Callbacks must be safe on reused threads. */
void image_texture_set_run_pooled(unsigned n,
      void (*fn)(unsigned i, void *ud), void *ud);

/* image_texture_set_run with @thread_done called on each thread of
 * the set's own as it finishes, for state it kept per thread - the
 * data_transfer pool above all, which a thread that exits with it
 * full would leave resident for good. Not called on the caller's
 * thread, nor on a dispatch pool's, which live on. May be NULL. */
void image_texture_set_run_ex(unsigned n,
      void (*fn)(unsigned i, void *ud), void *ud,
      void (*thread_done)(void));

/* Decode the @n files @paths name into @imgs together, each as
 * image_texture_load_request (<streams/image_texture_file.h>) does with
 * @req; a path that is NULL, empty or unreadable leaves its image
 * empty. Returns how many decoded. In formats/image_texture_set.c. */
unsigned image_texture_load_set(const char *const *paths,
      struct texture_image *imgs, unsigned n,
      const image_texture_request_t *req);

/* As above, also run @work once on the calling thread, potentially
 * alongside the decoders. It must not access the set being decoded. */
unsigned image_texture_load_set_with_work(const char *const *paths,
      struct texture_image *imgs, unsigned n,
      const image_texture_request_t *req, void (*work)(void*), void *ud);

/* Decode the first min(head, n) images before invoking work once on
 * the caller. Only this prefix may be used by work while the remaining
 * images decode. Both parts share one directory snapshot. */
void image_texture_load_set_split(const char *const *paths,
      struct texture_image *imgs, unsigned n,
      const image_texture_request_t *req, unsigned head,
      void (*work)(void*), void *ud);

void image_texture_free(struct texture_image *img);

/* Force a CPU decode of a compressed texture_image into ->pixels (RGBA8).
 * No-op returning true if ->pixels is already present.  The fallback when
 * a driver cannot sample img->compressed->format. */
bool image_texture_realize_rgba(struct texture_image *img);

/* Narrow a texture_image whose ->pixels hold packed XRGB2101010 down to
 * 8 bits a channel in place (and clear ->pix10), for drivers that cannot
 * sample a 10-bit texture: ARGB8888 words, or memory-order R,G,B,A when
 * ->supports_rgba is set, so ->supports_rgba stays true of the result.
 * No-op unless ->pix10 is set. */
void image_texture_narrow_10bit(struct texture_image *img);

/* Rewrite ->pixels, linear 32-bit texels, in place as GX RGBA8 tiles:
 * the layout the GameCube/Wii GPU samples straight from memory, 4x4
 * tiles of 64 bytes holding the AR halves of a tile's sixteen texels
 * and then their GB halves. ->width and ->height are rounded down to
 * multiples of 4, which the layout requires. Decoders always emit
 * linear images; only a consumer that hands the pixels to the GX
 * itself asks for this. False, with @img untouched, when scratch space
 * (two rounded rows plus at most four texels) cannot be allocated. */
bool image_texture_tile_gx(struct texture_image *img);

/* Write @width x @height linear 32-bit texels, @src (ARGB8888 words,
 * or memory-order R,G,B,A when @rgba), to @dst as GX RGBA8 tiles of a
 * texture rounded up to multiples of 4 a side, the padding clear: the
 * layout image_texture_tile_gx() makes, but in a buffer of its own and
 * keeping every texel. @dst holds image_texture_tile_gx_size() bytes. */
void image_texture_tile_gx_copy(uint16_t *dst, const uint32_t *src,
      unsigned width, unsigned height, bool rgba);

/* The bytes image_texture_tile_gx_copy() writes for @width x @height */
size_t image_texture_tile_gx_size(unsigned width, unsigned height);

/* Image transfer */

void image_transfer_free(void *data, enum image_type_enum type);

void *image_transfer_new(enum image_type_enum type);

bool image_transfer_start(void *data, enum image_type_enum type);

/* Before image_transfer_start: the decode, sliced and against the
 * frontier as ever, hands its rows to @done (BGRA, or RGBA as
 * image_transfer_set_rgba said, in byte order) instead of making an
 * image, and its IMAGE_PROCESS_END gives no pixels.  @size is told the
 * size once the header is read; should it decline, the image is made
 * as without this call.  For the decoders that have a row decode (PNG,
 * JPEG, TGA, BMP, lossy WebP); NULL for the others or out of memory.  Otherwise the handle the
 * decoder reads its hooks through, to free() once the transfer is
 * freed. */
void *image_transfer_set_rows(void *data, enum image_type_enum type,
      bool (*size)(void *user, unsigned width, unsigned height),
      void (*done)(void *user, unsigned y, const uint8_t *px),
      void *user);

void image_transfer_set_buffer_ptr(
      void *data,
      enum image_type_enum type,
      void *ptr,
      size_t len);

int image_transfer_process(
      void *data,
      enum image_type_enum type,
      uint32_t **buf,
      size_t len,
      unsigned *width,
      unsigned *height,
      bool supports_rgba);

/* Report the GPU-native compressed mip layout of an already-started
 * transfer without decoding.  Returns false for formats that must be
 * CPU-decoded (non-DDS, uncompressed DDS, premultiplied, BC4/5/6H). */
bool image_transfer_get_gpu_layout(
      void *data,
      enum image_type_enum type,
      size_t len,
      struct image_gpu_layout *out);

bool image_transfer_iterate(void *data, enum image_type_enum type);

/* True when the last image_transfer_iterate stopped because the decoder
 * reached the resident byte frontier declared by
 * image_transfer_set_avail, rather than because the image finished.
 * Both cases return false from iterate, so a caller feeding a growing
 * read MUST consult this before concluding the transfer is complete -
 * treating a wall as completion decodes a partially-gathered image and
 * fails.  Always false for types without an avail wall. */
bool image_transfer_need_more(void *data, enum image_type_enum type);

/* Video-to-image transfers (WEBM, MP4) keep their decoder stream open
 * after a successful image_transfer_process, positioned just past the
 * first displayed frame.  This takes ownership of that stream so the
 * caller can continue the video as an animation without re-opening the
 * file; the returned handle is the same opaque stream the
 * image_transfer_anim_stream_* helpers operate on (free it with
 * image_transfer_anim_stream_free).  It BORROWS the buffer given via
 * image_transfer_set_buffer_ptr, which must outlive it.  Returns NULL
 * for other types, when no stream is held, or if it was already
 * detached; an undetached stream is closed by image_transfer_free. */
void *image_transfer_detach_anim_stream(void *data,
      enum image_type_enum type);

bool image_transfer_is_valid(void *data, enum image_type_enum type);

/* True if the last processed frame was written as packed XRGB2101010
 * (10-bit) rather than 8-bit RGBA: 10-bit was requested and the source
 * could supply it.  Only PNG, WEBM and MP4 can report this; false for
 * every other type. */
bool image_transfer_is_10bit(void *data, enum image_type_enum type);

/* Ask a video still (WEBM, MP4) for linear scRGB half floats from an
 * HDR (PQ or HLG) source - RGBA half floats, 8 bytes a pixel, in the
 * frame image_transfer_process hands out - and whether the last frame
 * came out so. A no-op and false for every other type and source. Only
 * for a caller that can take them: nothing narrows half floats. */
void image_transfer_set_want_fp16(void *data, enum image_type_enum type,
      bool want);
bool image_transfer_is_fp16(void *data, enum image_type_enum type);

/* Ask a decoder to emit packed XRGB2101010 instead of 8-bit RGBA.
 * Honoured by PNG (16-bit-per-channel RGB sources) and by the video
 * types (10-bit HDR sources); ignored by every other type, and by an
 * 8-bit source of an honouring type. */
void image_transfer_set_want_10bit(void *data, enum image_type_enum type,
      int want);

/* Animation.  The whole-buffer form below is animated WEBP only; the
 * streaming form further down also covers APNG, GIF, WEBM and MP4.
 *
 * image_transfer_anim_new returns an opaque animation handle, or NULL
 * for still images / unsupported types, so a caller can try it first and
 * fall back to the single-frame image_transfer_* path. Frames are fully
 * composited RGBA canvases (memory order R,G,B,A); the caller advances
 * frames on its own clock using each frame's duration in milliseconds. */

void *image_transfer_anim_new(void *buf, size_t len,
      enum image_type_enum type);

void image_transfer_anim_free(void *anim, enum image_type_enum type);

int image_transfer_anim_num_frames(void *anim, enum image_type_enum type);

void image_transfer_anim_get_info(void *anim, enum image_type_enum type,
      unsigned *width, unsigned *height, int *loop_count);

const uint32_t *image_transfer_anim_get_frame(void *anim,
      enum image_type_enum type, int index, int *duration_ms);

/* Streaming animation: memory use independent of frame count. The
 * buffer passed to image_transfer_anim_stream_new is BORROWED and must
 * outlive the stream. next() returns the stream's internal canvas
 * (valid until the next call, do not free); NULL means end of one
 * pass - rewind to loop. */

void *image_transfer_anim_stream_new(void *buf, size_t len,
      enum image_type_enum type);

/* Progressive open over a partially-resident buffer: only the first
 * 'avail' bytes are guaranteed present.  On success the stream decodes
 * forward as far as 'avail' allows; move the bound with
 * image_transfer_anim_stream_set_avail as more arrives.  need_more (may
 * be NULL) is set when the header/index needed to open is not yet
 * resident and a larger prefix should be retried; NULL with it clear
 * is conclusive (a still, or malformed).  Every streaming type (APNG, GIF,
 * animated WEBP, WEBM, MP4) has a partial open; a type compiled out
 * returns NULL with need_more clear. */
/* need_lo/need_hi (optional): a precise byte range that unblocks a
 * stalled progressive open, when the container can name one (MP4's
 * box headers and moov body).  0/0 otherwise; the caller then grows
 * the available prefix instead. */
void *image_transfer_anim_stream_new_avail(void *buf, size_t len,
      size_t avail, enum image_type_enum type, int *need_more,
      size_t *need_lo, size_t *need_hi);

/* Hardware-capable open: software preference is unchanged. Hardware-only
 * candidates require an available backend and a GPU sink; no CPU canvas
 * is supplied. The caller must retain the borrowed buffer as above. */
void *image_transfer_anim_stream_new_hw_avail(void *buf, size_t len,
      size_t avail, enum image_type_enum type, int *need_more,
      size_t *need_lo, size_t *need_hi);

/* Metadata-first GPU-player open. Software preference is unchanged; native-only
 * candidates are returned without opening a backend. The decoder owner must
 * call set_hw(true) before advancing such a candidate. Admission can still
 * fail, including when no native backend is available. */
void *image_transfer_anim_stream_new_hw_deferred_avail(void *buf, size_t len,
      size_t avail, enum image_type_enum type, int *need_more,
      size_t *need_lo, size_t *need_hi);

void image_transfer_anim_stream_free(void *stream,
      enum image_type_enum type);

void image_transfer_anim_stream_get_info(void *stream,
      enum image_type_enum type,
      unsigned *width, unsigned *height, int *num_frames, int *loop_count);

/* Decoder owner: the last movie advance reached clean EOF. */
bool image_transfer_anim_stream_completed(const void *stream,
      enum image_type_enum type);

const uint32_t *image_transfer_anim_stream_next(void *stream,
      enum image_type_enum type, int *duration_ms);

/* Ask the stream to emit ARGB words (non-zero) or the default R,G,B,A
 * memory order (zero) from the next frame on.  Returns true when the
 * stream type honours the request (GIF, WEBM, MP4, and animated WEBP - the
 * video streams bake the order in their blit, WEBP in its sub-frame
 * decode stores, converting its persistent canvas once if the order
 * changes mid-animation) so the caller can skip its own R/B swizzle
 * pass; false for types that always emit the default order, where the
 * caller must keep converting. */
bool image_transfer_anim_stream_set_argb(void *stream,
      enum image_type_enum type, int argb);

/* Ask the stream to decode its frames straight into @out (width *
 * height words of the caller's), which image_transfer_anim_stream_next
 * then returns, instead of into a frame of its own that the caller
 * would copy from. NULL restores the stream's own frame. Returns true
 * when the stream type does so (WEBM, MP4: the blit out of the
 * decoder's planes has one destination either way); false for APNG
 * and WEBP, whose frames are composed on a persistent canvas, where
 * the caller keeps copying. @out must stay valid until the next call
 * that decodes has returned. */
/* Behind the clock: while @behind is set, pictures nothing references
 * are consumed without being decoded and their presentation slots
 * pass, so the stream catches up; what is shown is decoded exactly as
 * before. Only the MP4 codecs (H.264, HEVC) have such pictures; for
 * the rest this is a no-op. Clear it once caught up. */
/* The stream's H.264 decoder (an rh264_video*), for a bench to ask
 * what its pipeline did; NULL for any other type. */
void *image_transfer_anim_stream_h264(void *stream, enum image_type_enum type);
void *image_transfer_anim_stream_h265(void *stream, enum image_type_enum type);

void image_transfer_anim_stream_set_catchup(void *stream,
      enum image_type_enum type, int behind);

/* HDR video sources: whether the stream's source is PQ or HLG; asking
 * for linear scRGB half floats for it, which the video streams honour
 * when they decode into the caller's frame
 * (image_transfer_anim_stream_set_output) - 8 bytes a pixel then; and
 * whether the last frame came out so. False and a no-op for every type
 * without such a source. */
bool image_transfer_anim_stream_is_hdr(const void *stream,
      enum image_type_enum type);
void image_transfer_anim_stream_set_want_fp16(void *stream,
      enum image_type_enum type, bool want);
bool image_transfer_anim_stream_is_fp16(const void *stream,
      enum image_type_enum type);

/* 8-bit 4:2:0 SDR video sources: whether the stream can hand its
 * frames out as their decoded planes rather than converted pixels, so
 * the caller's GPU does the colour conversion - known from the
 * container before any decode. With set_planar on, each frame goes
 * into the caller's frame (image_transfer_anim_stream_set_output) as
 * packed I420 of the stream's size (IMAGE_PIXFMT_FRAME_SIZE of
 * IMAGE_PIXFMT_I420) instead; set_planar is false where the stream
 * cannot. planar_yuv is the IMAGE_YUV_FLAG_* (BT709, FULL_RANGE) of
 * the last frame so decoded. A frame that cannot be handed out so
 * ends the stream there. */
bool image_transfer_anim_stream_can_planar(const void *stream,
      enum image_type_enum type);
bool image_transfer_anim_stream_set_planar(void *stream,
      enum image_type_enum type, bool planar);
/* Opt in after set_planar. Consume synchronously unless retain_planar
 * extends the borrow through an immutable decoder-frame lease. Where the
 * decoder can lend its current planes, next() leaves the output slot
 * untouched and borrowed_planar() describes the frame instead. Otherwise
 * the packed-slot fallback remains. The borrow lasts until the next
 * decode, seek, rewind or stream free; consume it before any of those. */
/* Without @strided, borrow only tightly packed planes: a backend that
 * otherwise uploads each row separately keeps the packed fallback. */
bool image_transfer_anim_stream_borrow_planar(void *stream,
      enum image_type_enum type, bool strided);
/* Retain the last packed frame when it can outlive decoder progress.
 * Acquire on the decode owner. On success release(*owner) exactly once on
 * any thread, including after stream free. False keeps the copy fallback. */
bool image_transfer_anim_stream_retain_pixels(void *stream,
      enum image_type_enum type, void **owner, void (**release)(void*));

/* Extend the current planar borrow beyond the next decode. The decoder
 * owner acquires it; release(*owner) may run on any thread after the reader
 * finishes, including after stream free. False keeps the copy fallback. */
bool image_transfer_anim_stream_retain_planar(const void *stream,
      enum image_type_enum type, void **owner, void (**release)(void*));
const struct texture_planar *image_transfer_anim_stream_borrowed_planar(
      const void *stream, enum image_type_enum type);
unsigned image_transfer_anim_stream_planar_yuv(const void *stream,
      enum image_type_enum type);

bool image_transfer_anim_stream_set_output(void *stream,
      enum image_type_enum type, uint32_t *out);

/* Caller output with rows @stride pixels apart (0: width). The stride
 * counts pixels for both 32-bit and FP16 output. False leaves the
 * output unchanged for an unsupported stream or invalid stride. */
bool image_transfer_anim_stream_set_output_stride(void *stream,
      enum image_type_enum type, uint32_t *out, unsigned stride);

/* Frames decoded on the GPU (formats/video_hw_frame.h) rather than
 * into pixels, where the stream's decoder has a hardware backend that
 * takes it (MP4 H.264, rmp4_video_stream_set_hw); true when they will
 * be. A stream under way starts over. The frame of each shown frame is
 * then taken with _hw_frame after _next - whose pointer only says a
 * frame came - and read or abandoned by the caller. */
/* enable=false only queries an already admitted backend. */
bool image_transfer_anim_stream_set_hw(void *stream,
      enum image_type_enum type, bool enable);
/* Exclusive decoder owner, after decode jobs settle: withdraw hardware
 * preference and restart the software stream where that type supports it. */
bool image_transfer_anim_stream_stop_hw(void *stream, enum image_type_enum type);
bool image_transfer_anim_stream_waiting(const void *stream,
      enum image_type_enum type);
bool image_transfer_anim_stream_hw_frame(void *stream,
      enum image_type_enum type, struct video_hw_frame *out);

/* Have the stream convert each decoded frame to pixels in @bands row
 * bands on @pool (an rthreads tpool_t with at least bands - 1 threads;
 * the decoding thread takes one band and joins the rest), so a large
 * frame's colour conversion is spread over cores, and decode a VP9
 * frame's tile columns on the same threads where the stream carries
 * more than one. NULL or bands <= 1 keeps all of it on the decoding
 * thread as before. Returns true for the
 * stream types that convert this way (WEBM, MP4); APNG and WEBP
 * compose their frames and have no such pass. The pool is the
 * caller's and must outlive every decode made while it is set. */
bool image_transfer_anim_stream_set_blit_pool(void *stream,
      enum image_type_enum type, void *pool, unsigned bands);

/* For decoding a still from a file whose read is still in progress:
 * declare how many leading bytes of the buffer are valid.  Monotonic.
 * PNG, JPEG, GIF, BMP, TGA, WebP, WebM and MP4 can wait for more
 * bytes during iteration or processing. DDS requires a full buffer. */
void image_transfer_set_avail(void *data, enum image_type_enum type,
      size_t avail);

/* Declare the output byte order before the transfer starts, so
 * decoders that emit final pixels during transfer (JPEG's fused
 * iterate+resample) can use the caller's order directly. */
void image_transfer_set_rgba(void *data, enum image_type_enum type,
      bool rgba);

/* The stream-level counterpart, for an animation stream adopted from
 * a still whose file read was still in flight: the demuxer's byte
 * wall was captured at open, and nothing else raises it once the
 * still's task is gone - without this, a stream adopted at N bytes
 * read treats N as the end of the file and loops the animation
 * there, forever.  Call with the full length once the read
 * completes (or progressively, should a streaming consumer appear).
 * An exact store for every streaming type: a windowing feeder lowers
 * it when it takes pages back, and the stream then refuses (NULL from
 * next(), nothing consumed) a frame whose bytes lie past it. */
void image_transfer_anim_stream_set_avail(void *stream,
      enum image_type_enum type, size_t avail);

/* Bounded-memory streaming: media_floor is the fixed byte offset
 * where media data begins; consumed is the byte offset the decoder's
 * next read lands on, rising through a pass and dropping back to the
 * floor on rewind.  A feeder keeps [consumed - margin, consumed +
 * lookahead) resident and can free below that.  Every streaming type
 * carries the cursor; 0 means the stream has not indexed anything
 * yet (anchor at the floor).
 *
 * next_span names the byte range [lo, hi) the next frame occupies
 * when the container indexes its frames (APNG, animated WEBP), so a
 * feeder can make a frame larger than its lookahead resident before
 * asking for it - without this a lossless 4K frame past the lookahead
 * would never become readable and the stream would sit at the wall
 * forever. WebM reports a blocked complete element (a BlockGroup can
 * exceed ordinary lookahead); admit it with bounded I/O over subsequent
 * polls. Other video types and unindexed frames report 0/0. */
size_t image_transfer_anim_stream_media_floor(void *stream,
      enum image_type_enum type);
/* Container duration in nanoseconds for the video types, 0 for the
 * frame-indexed ones (WEBP, APNG carry per-frame delays only) and
 * when the file does not say. Lets a windowed reader size its
 * lookahead to the bitrate instead of a fixed byte count. */
int64_t image_transfer_anim_stream_duration_ns(void *stream,
      enum image_type_enum type);
size_t image_transfer_anim_stream_consumed(void *stream,
      enum image_type_enum type);
/* Feed-owner read demand and retained coded span. Demand can lead
 * consumed() during metadata lookahead; window owners retain the span. */
size_t image_transfer_anim_stream_feed_frontier(void *stream, enum image_type_enum type);
void image_transfer_anim_stream_pin_span(void *stream, enum image_type_enum type,
      size_t *lo, size_t *hi);
int image_transfer_anim_stream_seek_span(void *stream,
      enum image_type_enum type, size_t *lo, size_t *hi);
void image_transfer_anim_stream_next_span(void *stream,
      enum image_type_enum type, size_t *lo, size_t *hi);

/* Companion to the above for WEBM, whose timestamp pre-scan is
 * truncated by the wall (timestamps live in the block headers): once
 * the buffer is complete, finish the scan so per-frame durations
 * match a stream opened over the whole file.  No-op for MP4 (its
 * scan reads the moov tables and is never truncated) and for types
 * without a scan. */
void image_transfer_anim_stream_complete_scan(void *stream,
      enum image_type_enum type, const void *buf, size_t len);

/* Exclusive decoding-thread bounded seek. MP4, software WebM and AV1
 * hardware WebM support it;
 * begin selects the request, step returns -1/0/1 (failed/retry/positioned).
 * The owner feeds the stream's selected byte frontier between steps. */
/* Exclusive-owner query; cache before handing the decoder to a worker. */
int64_t image_transfer_anim_stream_start_ns(void *stream, enum image_type_enum type);
/* Most recently decoded display frame in movie time. Decoder-owner
 * query only; -1 before a frame or when the format has no such query.
 * MP4 and WebM. Still-image decoding and decoder-specific raw seek
 * coordinates do not change. Generic seeks below use movie time. */
int64_t image_transfer_anim_stream_frame_time_ns(void *stream, enum image_type_enum type);

/* Decoder owner: enumerate audio without allocating, reading or seeking.
 * Ordinals skip non-audio tracks; out->index retains the demux index.
 * Borrowed fields expire with the stream/input. Clears out on failure. */
bool image_transfer_anim_stream_audio_track(const void *stream,
      enum image_type_enum type, unsigned ordinal, video_audio_track_t *out);

bool image_transfer_anim_stream_seekable(void *stream, enum image_type_enum type);
bool image_transfer_anim_stream_seek_begin(void *stream,
      enum image_type_enum type, int64_t target_us);
int image_transfer_anim_stream_seek_step(void *stream,
      enum image_type_enum type, int64_t *position_us);

void image_transfer_anim_stream_rewind(void *stream,
      enum image_type_enum type);

RETRO_END_DECLS

#endif
