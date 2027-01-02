/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - Libretro team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef __GFX_SURFACE_H
#define __GFX_SURFACE_H

#include <stdint.h>
#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <formats/image.h>
#include <formats/video_player.h>

#include "video_driver.h"
#ifdef HAVE_THREADS
#include "video_thread_wrapper.h"
#endif

RETRO_BEGIN_DECLS

/* A streaming GPU surface: one persistent texture that a producer
 * refreshes frame after frame, and the pixel slots it produces into.
 *
 * The producer writes a whole frame into a slot and submits it. The
 * first submit creates the texture; every later one of the same size
 * and channel order rewrites it in place through the driver's
 * update_texture, so a playing preview costs one upload a frame and
 * no allocation, texture creation or destruction. Drivers without an
 * in-place path get a replacement texture per frame, which is what
 * every driver used to do.
 *
 * Threading is the video layer's business, not the caller's. Without
 * the threaded wrapper a submit runs the driver directly and returns
 * DONE, the slot free again. With it, the submit hands the slot to
 * the video thread - a descriptor, not a copy of the pixels - and
 * returns QUEUED; the slot is the surface's until release() arrives
 * on the main thread, from a later frame's video_thread_async_poll().
 * One submit is in flight at a time: a second one before the release
 * gets BUSY and the caller keeps its frame for the next poll, which
 * is what a slow present would have shown anyway.
 *
 * An update the driver takes without uploading is DROPPED, or under the
 * wrapper reaches release() with dropped set. A surface without slots
 * is never left on a dropped frame: it loads, or is sent again.
 *
 * The struct is public so producers can address the slots directly;
 * everything else is the surface's. */

#define GFX_SURFACE_MAX_SLOTS 2

enum gfx_surface_submit_result
{
   GFX_SURFACE_SUBMIT_FAILED = 0, /* nothing uploaded, slot is free */
   GFX_SURFACE_SUBMIT_DONE,       /* uploaded, slot is free */
   GFX_SURFACE_SUBMIT_QUEUED,     /* slot held until release() */
   GFX_SURFACE_SUBMIT_BUSY,       /* a queued submit is still in
                                     flight; nothing taken */
   GFX_SURFACE_SUBMIT_DROPPED     /* not uploaded; the slot is free
                                     and still holds the frame */
};

typedef struct gfx_surface gfx_surface_t;

/* The texture of a surface that may not exist or not have one yet */
#define GFX_SURFACE_HANDLE(s) ((s) ? (s)->handle : 0)

/* Frees what a submit handed over with its pixels (the decoded image
 * they live in, say). Main thread. */
typedef void (*gfx_surface_payload_free_t)(void *payload);

/* Main thread. The slot is the caller's again. s->handle is current:
 * a first submit's texture is installed before this runs. */
typedef void (*gfx_surface_release_t)(void *user, gfx_surface_t *s,
      unsigned slot);

struct gfx_surface
{
#ifdef HAVE_THREADS
   video_thread_async_load_t node; /* the one handoff, embedded */
#endif
   struct texture_image img;       /* the frame in flight */
#ifdef HAVE_RBMP
   struct rbmp *bmp;
   size_t bmp_bytes; /* allocation held by the current upload */
#endif
#ifdef HAVE_RPNG
   struct rpng_pool *png_pool;      /* repeated synchronous buffer decodes */
#endif
   gfx_surface_release_t release;
   void *user;
   /* What a QUEUED external submit took ownership of. The completion
    * frees it before release() runs, and frees it just the same when
    * the surface was freed meanwhile and release() never runs - so a
    * cancelled upload cannot strand it. NULL otherwise. */
   gfx_surface_payload_free_t payload_free;
   void *payload;
   /* Each slot is a frame of @pixfmt, with rows pitch[i] bytes apart.
    * Owned slots are packed; opted-in producers may borrow wider rows. */
   uint32_t *slots[GFX_SURFACE_MAX_SLOTS];
   /* The surface's own slot memory. Under direct video a slot whose
    * texture the driver can stream may instead be lent upload memory
    * (texture_lend; under the thread wrapper the video thread lends it
    * after an update and the node brings it back): slots[i] then
    * points there, and own_slots[i] is
    * where it points again once the texture is replaced or freed. A
    * surface of one slot borrows two of the driver's, so it is double
    * buffered as the driver's own copy path is: slots[0] is the one to
    * write next and lent_spare the other, and the writability check
    * turns to the spare while the GPU still reads the current one. */
   uint32_t *own_slots[GFX_SURFACE_MAX_SLOTS];
   uint32_t *lent_spare;
   /* A replaced texture retains these until the producer ends. */
   uint32_t *producer_mem[GFX_SURFACE_MAX_SLOTS];
   size_t pitch[GFX_SURFACE_MAX_SLOTS];
   size_t producer_pitch[GFX_SURFACE_MAX_SLOTS];
   size_t lent_spare_pitch;
   size_t img_pitch;
   /* The texture, 0 until a submit has completed. A replacement load
    * in flight leaves the previous texture here, drawable, until the
    * new one arrives. */
   uintptr_t handle;
   /* Both axes in one word, VIDEO_SCALE_PACK's layout. */
   unsigned dims;
   unsigned num_slots;
   unsigned inflight_slot;
   /* The one image_pixfmt bit the slots hold; 0 for a static
    * surface, whose every submit names its own. */
   uint32_t pixfmt;
   /* Which submit_path asked for the decode out now; an older one's
    * answer lands nowhere. Wide enough never to come round on one. */
   uint32_t decode_gen;
   enum texture_filter_type filter;
   enum texture_filter_type texture_filter;
   /* Producer honours pitch[]; otherwise lending requires packed rows. */
   uint8_t padded;
   uint8_t inflight;
   uint8_t dying;      /* freed while in flight; the completion frees */
   /* Decodes of this surface's image still on the task queue
    * (gfx_surface_submit_path). Only the newest one lands, and a
    * surface freed with one out stays until it is answered. */
   uint8_t decoding;
   /* Format and channel order of the texture, one key: an in-place
    * update only ever writes the layout the texture was made with.
    * 0xff = none. */
   uint8_t fmt;
   uint8_t lent;       /* driver slots borrowed, a bit each */
   uint8_t lend_refresh; /* per-write mappings, a bit each */
   uint8_t lent_cur;   /* one slot: the driver slot slots[0] is */
   /* Under the thread wrapper, the wrapper's record of each driver
    * slot lent, plus one (video_thread_lend_ready); 0 under direct
    * video, where the driver answers itself. */
   uint8_t lend_rec[2];
   /* Slots a producer is writing on another thread, a bit each
    * (gfx_surface_slot_begin / _end). A texture replaced while one is
    * may still own the memory that producer writes - lent upload
    * memory - so it is kept as retired_handle, not unloaded, until the
    * last such slot comes back. */
   uint8_t writing;
   uintptr_t retired_handle;
   /* An image handed to a still while an upload of it was in flight:
    * it goes up when that one completes, and replaces it. */
   struct texture_image *next_img;
   uint8_t can_update; /* driver updates in place */
   uint8_t menu_mask; /* immutable white sprite, eligible for grouped loads */
   /* Set while release() runs for a dropped submit. */
   uint8_t dropped;
   /* A planar surface (I420, NV12): the colour space its frames are
    * in, as IMAGE_YUV_FLAG_* (BT709, FULL_RANGE, VU). */
   uint8_t yuv;
   uint8_t pending_type; /* decoder owning the queued pixels, or IMAGE_TYPE_NONE */
   /* Only planar surfaces submit planes. A non-planar still can use
    * the same space to hold a replacement until the upload completes. */
   union
   {
      struct texture_planar planar;
      struct
      {
         struct texture_image img;
#if defined(HAVE_RPNG) || defined(HAVE_RBMP)
         size_t bytes; /* owned allocation including inflate padding */
#endif
      } pending;
   } frame;
   /* A planar surface under a driver that does not: the frame
    * converted for upload, made on the first such frame. The
    * conversion reads the planes where they lie, so it is the one pass
    * over the frame. NULL until then, and for any other surface. */
   uint32_t *rgb;
   /* An imported surface's frame in flight (gfx_surface_submit_import) */
   video_frame_import_t import;
   uint8_t imported;
};

#define GFX_SURFACE_IS_PLANAR(s) \
   (((s)->pixfmt & (IMAGE_PIXFMT_I420 | IMAGE_PIXFMT_NV12)) != 0)

/* What the active video driver wants of an image, asked once before
 * it is decoded rather than guessed from a flag at every producer.
 *
 * The answers live in three places today - a display flag for channel
 * order, a context flag for 10-bit sources, a poke for compressed
 * formats - and every producer that cared had to know all three. A
 * decoder asks this instead, and emits what it is told. */
/* A planar frame where it lies: a decoder's output surface, a camera
 * buffer. Plane 0 is luma; planes 1 and 2 are Cb and Cr, each
 * @chroma_step bytes from one sample to the next (1 for I420, 2 for
 * NV12, whose single interleaved plane is then planes[1] at offset 0
 * and planes[2] at offset 1). Strides in bytes. */
typedef struct
{
   const uint8_t *planes[3];
   unsigned strides[3];
   unsigned chroma_step;
} gfx_surface_planes_t;

/* An upload of pixels the caller keeps (gfx_surface_submit_external). */
typedef struct
{
   /* Tightly packed rows of @pixfmt, read and never written. */
   const void *pixels;
   /* Handed to the surface with a QUEUED submit, freed by
    * @payload_free at its completion whatever became of the surface
    * meanwhile. Any other result leaves it the caller's. May be NULL;
    * @pixels usually live inside it. */
   void *payload;
   gfx_surface_payload_free_t payload_free;
   /* Exactly one image_pixfmt bit. */
   uint32_t pixfmt;
   /* Channel order of the 8-bit formats, as gfx_surface_requirements_t
    * names it. */
   bool rgba;
} gfx_surface_src_t;

typedef struct
{
   /* The channel order to emit: true for memory-order R,G,B,A, false
    * for ARGB words. A decoder that can do either should do this one;
    * anything else costs a swizzle pass. Applies to the 8-bit
    * formats; the wider ones have their layout fixed by the format. */
   bool rgba;
   /* Every format the driver samples without the frontend converting
    * first, as image_pixfmt bits: IMAGE_PIXFMT_8888 and
    * whatever the driver adds to it. A format is only listed
    * when a submit of it reaches the GPU as that format - a scRGB
    * framebuffer is not by itself a reason to list FP16. I420 and
    * NV12 are listed where the driver converts the planes itself;
    * never @preferred, being a choice only a planar source has. */
   uint32_t formats;
   /* The one of @formats worth decoding into when the producer has a
    * choice: the widest the driver takes that its source can fill.
    * A producer that cannot emit it falls back to any other bit in
    * @formats, 8888 at worst. */
   uint32_t preferred;
   /* The driver can replace a texture's contents in place, so a
    * streaming producer keeps one texture rather than loading a
    * replacement per frame. */
   bool can_update;
   /* Padded decoder planes can be uploaded efficiently in place;
    * otherwise a producer should keep packing into its owned slot. */
   bool planar_strided;
   /* Packed upload row pitch in bytes for @width pixels of
    * @preferred, and the alignment the first row should start on.
    * Both are what the current upload paths use; a producer that can
    * honour them saves the repack. Streaming lends report slot pitches separately. */
   size_t pitch;
   unsigned align;
} gfx_surface_requirements_t;

/* Fill @req for an image of @width pixels on the active driver.
 * Safe before any surface exists; with no driver up it answers with
 * the defaults a software path would use. A producer that does not
 * know its width yet may pass 0 and read the capability fields; the
 * layout fields are then 0 as well.
 *
 * Formats: a producer asks whether a bit is in @formats rather than
 * assuming a bit depth, so a driver that starts taking FP16 scRGB, or
 * anything else added to image_pixfmt, is picked up by every
 * producer that can emit it without this contract changing again.
 *
 * False when @width has no row that size_t can express - reachable
 * only on a 32-bit size_t, and then only for a width no image has,
 * but this is the contract every producer's layout comes through and
 * it does not get to begin with an unchecked multiply. @req is
 * untouched on false. */
bool gfx_surface_query_requirements(unsigned width,
      gfx_surface_requirements_t *req);

/* The channel order alone, for the many producers that decode 32-bit
 * images and have no other question: true for memory-order R,G,B,A,
 * false for ARGB words. Shorthand for the rgba field of a full query,
 * and the same answer. */
bool gfx_surface_wants_rgba(void);

/* What a decode for the active driver is asked for: @rgba as the
 * caller names it, 10-bit where the driver samples it, linear half
 * floats with GFX_SURFACE_REQ_HDR where it samples those, the file's
 * compressed payload with GFX_SURFACE_REQ_COMPRESSED. The one place a
 * request is made from the driver's answers. */
#define GFX_SURFACE_REQ_HDR        (1 << 0)
#define GFX_SURFACE_REQ_COMPRESSED (1 << 1)
void gfx_surface_image_request(image_texture_request_t *req,
      bool rgba, unsigned flags);

/* Whether the active driver can sample @fmt as a compressed texture,
 * so a decoder can keep the GPU-native payload instead of expanding
 * it. */
bool gfx_surface_supports_compressed(enum texture_gpu_format fmt);

/* A surface with no slots of its own, for an image whose pixels the
 * caller keeps: an overlay asset, a still. Submitted through
 * gfx_surface_submit_external(), which is the only submit it takes.
 * NULL when out of memory. */
gfx_surface_t *gfx_surface_new_static(unsigned dims,
      enum texture_filter_type filter);

/* A still with no image yet: the texture a menu icon slot owns. Its
 * size comes with each image it is given. A caller that has to know
 * when an image has landed sets release/user on it; a still whose
 * texture is read when drawn needs neither. NULL when out of memory. */
gfx_surface_t *gfx_surface_new_still(enum texture_filter_type filter);

/* A surface whose frames live on the driver's device - a hardware
 * decoder's - and are converted into its texture on the GPU
 * (video_poke_interface::import_texture): no slots, no pixels. NULL
 * when out of memory. */
gfx_surface_t *gfx_surface_new_import(unsigned dims,
      enum texture_filter_type filter, gfx_surface_release_t release,
      void *user);

/* Hands @frame to the driver; the descriptor is copied. DONE or QUEUED:
 * the driver will signal frame->done once it reads the frame no more
 * (QUEUED: release() comes once the video thread has taken it, with
 * dropped set when it was not, and then done is never signalled).
 * DROPPED: not taken, done never signalled. BUSY: a frame is still on
 * its way to the video thread. FAILED: the driver imports no such
 * frame. Main thread. */
enum gfx_surface_submit_result gfx_surface_submit_import(gfx_surface_t *s,
      const video_frame_import_t *frame);

/* The still in @slot, made on first use; its filter is @filter from
 * here, for the next image it is given. NULL when out of memory. */
gfx_surface_t *gfx_surface_still(gfx_surface_t **slot,
      enum texture_filter_type filter);

/* Upload the image @img describes to a still, taking the image: its
 * pixels are the surface's from here, freed once uploaded or when the
 * surface goes. The texture up stays until the new one has landed; a
 * second image given while the first is still on its way goes up
 * after it. A 10-bit image is narrowed for a driver that cannot sample
 * it; a half-float one for such a driver is refused. True with the
 * surface inflight when the upload is on its way to the video thread
 * and release() will tell; true otherwise means the texture is up.
 * False when the image is unusable and was freed. Main thread. */
bool gfx_surface_submit_image(gfx_surface_t *s, struct texture_image *img);
/* Consume the image and finish the upload before returning. Requires an idle surface. */
bool gfx_surface_submit_image_now(gfx_surface_t *s, struct texture_image *img);
/* Upload before returning. The caller retains the image, including on failure.
 * Fitting it to the driver may change its pixel format in place. */
bool gfx_surface_submit_image_now_borrowed(gfx_surface_t *s, struct texture_image *img);
#ifdef HAVE_THREADS
/* Optional batch loader on the video thread. Declining a batch leaves
 * each still on the ordinary load path. */
typedef bool (*gfx_surface_load_set_t)(const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids);
/* Fresh, distinct stills only. Pixels remain caller-owned through return. */
unsigned gfx_surface_submit_stills_now(gfx_surface_t *const *slots,
      struct texture_image *imgs, unsigned count, gfx_surface_load_set_t load_set);
#endif

/* Fresh button still, same ownership as take_image. The first width *
 * height bytes hold R8 coverage in a malloc'd RGBA-sized buffer. */
bool gfx_surface_take_coverage(gfx_surface_t *s, struct texture_image *img);

/* gfx_surface_submit_image for an image the caller keeps: the pixels
 * move to the surface and @img is left without them, for the caller
 * to free as before. Main thread. */
bool gfx_surface_take_image(gfx_surface_t *s, struct texture_image *img);

/* gfx_surface_submit_image for pixels the caller keeps and may upload
 * again: @img stays the caller's and is fitted in place. Its pixels
 * are read before the call returns, or, under threaded video, by the
 * completion, which calls @payload_free(@payload) on the main thread
 * when the pixels are no longer read. @payload_free is called exactly
 * once for a true return, before it or at that completion, and never
 * for a false one: the surface has an upload in flight, or the image
 * cannot be sampled or was refused, and the pixels were not kept. For
 * uncompressed images. Main thread. */
bool gfx_surface_submit_image_borrowed(gfx_surface_t *s,
      struct texture_image *img, void *payload,
      gfx_surface_payload_free_t payload_free);

/* Decode the image of @type held in @buf here and now and upload it
 * as gfx_surface_submit_image does. Main thread. */
bool gfx_surface_submit_buffer(gfx_surface_t *s,
      enum image_type_enum type, const void *buf, size_t len,
      bool supports_rgba);

/* Decode the image file at @path here and now and upload it as
 * gfx_surface_submit_image does. False when it could not be read.
 * Main thread. */
bool gfx_surface_submit_file(gfx_surface_t *s, const char *path,
      bool supports_rgba);

/* Decode and upload one first-frame asset to an idle slot. */
bool gfx_surface_submit_file_now(gfx_surface_t *slot, const char *path,
      bool supports_rgba);

/* Decode the image files at @paths, @n of them, across the cores at
 * once, then upload each as gfx_surface_submit_image does, to the
 * still of the same index in @slots (a NULL slot takes nothing). A
 * file that cannot be read is skipped. Returns how many went up. Main
 * thread; it returns once every upload has been given to its still. */
unsigned gfx_surface_submit_files(gfx_surface_t *const *slots,
      const char *const *paths, unsigned n, bool supports_rgba);

/* Writes the path of the file for slot @i into @buf, @len bytes;
 * leaves it empty for a slot that gets no file */
typedef void (*gfx_surface_path_t)(unsigned i, void *ud, char *buf,
      size_t len);

/* gfx_surface_submit_files for a set of slots whose stills are made on
 * first use with @filter and whose files @path names one by one: an
 * icon set at a context reset. Paths are requested in slot order,
 * one batch at a time, with uploads between batches. Returns how
 * many went up. */
unsigned gfx_surface_submit_named(gfx_surface_t **slots, unsigned n,
      enum texture_filter_type filter, gfx_surface_path_t path, void *ud,
      bool supports_rgba);

/* Finish uploads to idle slots before returning, for first-frame icons. */
unsigned gfx_surface_submit_named_now(gfx_surface_t **slots, unsigned n,
      enum texture_filter_type filter, gfx_surface_path_t path, void *ud,
      bool supports_rgba);

/* Run work(arg) once on the caller before uploads, even on an empty
 * set or allocation failure. Workers can decode the first batch
 * concurrently. The callback must leave these slots alone. */
unsigned gfx_surface_submit_named_with_work(gfx_surface_t **slots,
      unsigned n, enum texture_filter_type filter, gfx_surface_path_t path,
      void *ud, bool supports_rgba, void (*work)(void*), void *arg);
unsigned gfx_surface_submit_named_now_with_work(gfx_surface_t **slots,
      unsigned n, enum texture_filter_type filter, gfx_surface_path_t path,
      void *ud, bool supports_rgba, void (*work)(void*), void *arg);

/* Decode the image file at @path on the task queue, then upload it
 * as gfx_surface_submit_image does. A newer path given before the
 * decode is done wins. The surface may be freed meanwhile; the decode
 * then lands nowhere. False when nothing was queued. Main thread. */
bool gfx_surface_submit_path(gfx_surface_t *s, const char *path,
      bool supports_rgba);

/* gfx_surface_submit_path for an image shown no larger than @cap on
 * its longer edge: one larger is decoded straight to that size where
 * its decoder streams rows, and reduced where not (the thumbnails'
 * task_push_image_load cap), so the full-size image is never made or
 * uploaded. 0: the image whole. */
bool gfx_surface_submit_path_capped(gfx_surface_t *s, const char *path,
      bool supports_rgba, unsigned cap);

/* Upload @src. For a surface made by gfx_surface_new_static. The
 * pixels must stay valid until the call has returned (DONE, FAILED,
 * BUSY) or, for QUEUED, until the completion: hand them over through
 * @src->payload and the surface frees them then, release() or not.
 * FAILED as well for a format the driver does not sample: the caller,
 * who owns the image and its descriptor, narrows it and submits
 * again (image_texture_narrow_10bit). Main thread. */
enum gfx_surface_submit_result gfx_surface_submit_external(gfx_surface_t *s,
      const gfx_surface_src_t *src,
      gfx_surface_release_t release, void *user);

/* Upload the GPU-native payload @img carries (img->compressed) to a
 * still, without decoding it. FAILED for a format the driver does not
 * sample: the caller decodes it (image_texture_realize_rgba) and
 * submits the pixels instead. The payload is read before the call
 * returns (DONE) or, for QUEUED, until the completion; release() then
 * says whether a texture came of it. A driver that refuses it under
 * direct video has it decoded into @img's pixels for the upload. Main
 * thread. */
enum gfx_surface_submit_result gfx_surface_submit_compressed(
      gfx_surface_t *s, struct texture_image *img,
      gfx_surface_release_t release, void *user);

/* A surface of @num_slots (1..GFX_SURFACE_MAX_SLOTS) frames of @dims
 * (one packed size word) in @pixfmt, one image_pixfmt bit, all
 * in one allocation. NULL when out of memory or the arguments are out
 * of range.
 *
 * A planar @pixfmt (I420, NV12) makes slots of IMAGE_PIXFMT_FRAME_SIZE
 * bytes, the planes one after another with no padding: luma rows of
 * width bytes, then chroma rows of (width + 1) / 2 samples - two
 * planes of them for I420, one interleaved plane for NV12. Until a
 * driver samples YCbCr the frame is converted to 8888 at submit,
 * once, from where it lies; the slot is free again as soon as the
 * submit returns. P010 is refused until there is a 10-bit
 * conversion. */
gfx_surface_t *gfx_surface_new(unsigned dims,
      unsigned num_slots, uint32_t pixfmt, enum texture_filter_type filter,
      gfx_surface_release_t release, void *user);

/* Upload the frame in slot @slot. @rgba is the channel order it was
 * written in, which is the order the driver asked for
 * (VIDEO_FLAG_USE_RGBA). Main thread. */
enum gfx_surface_submit_result gfx_surface_submit(gfx_surface_t *s,
      unsigned slot, bool rgba);

/* Upload a frame that lives outside the surface - a decoder's own
 * canvas, in the surface's pixfmt. Direct video uploads it from where
 * it is; under the wrapper, or when the format has to be narrowed,
 * it is copied into slot 0 first, since the caller's buffer will not
 * wait for the video thread and is not the surface's to rewrite.
 * Never returns QUEUED with the caller's memory still in use. FAILED
 * for a static surface, which has no slot to copy into. Main
 * thread. A slot itself is narrowed in place when the driver does not
 * sample the surface's format and the surface knows how. */
enum gfx_surface_submit_result gfx_surface_submit_pixels(gfx_surface_t *s,
      const void *pixels, bool rgba);

/* As submit_pixels, but packed pixels may remain borrowed until release()
 * after QUEUED. Keep the surface and pixel owner alive and prevent writes
 * until then. Completion releases the originating @slot. Lent upload
 * memory and narrowing retain the slot-copy path. Planar frames use the
 * corresponding held-plane submission. */
enum gfx_surface_submit_result gfx_surface_submit_pixels_held(gfx_surface_t *s, unsigned slot,
      const void *pixels, bool rgba);

/* The colour space of a planar surface's frames from now on:
 * IMAGE_YUV_FLAG_BT709, _FULL_RANGE and _VU (formats/image_yuv_blit.h);
 * BT.601 limited range by default. Ignored by any other surface. */
void gfx_surface_set_yuv(gfx_surface_t *s, unsigned flags);

/* Upload a planar frame from where it lies. The planes are the
 * caller's again when this returns, whatever the result: direct video
 * reads them in the call, and under the thread wrapper a driver that
 * converts on the GPU has them copied into slot 0 first (BUSY while
 * that slot is the GPU's). Main thread. */
enum gfx_surface_submit_result gfx_surface_submit_planes(gfx_surface_t *s,
      const gfx_surface_planes_t *p, bool rgba);

/* As submit_planes, but the caller keeps the planes and their owner
 * alive and unchanged until release() after QUEUED. Keep the surface
 * alive as well. Completion releases @slot, which identifies the retained
 * producer frame. CPU conversion uses the surface's owned RGB buffer. */
enum gfx_surface_submit_result gfx_surface_submit_planes_held(gfx_surface_t *s, unsigned slot,
      const gfx_surface_planes_t *p, bool rgba);

/* Whether slot @slot may be written now. A slot lent the driver's upload
 * memory is the GPU's until the copy of its last frame has run; the
 * answer never waits, and a producer that gets false keeps the slot
 * for a later frame. A single-slot surface answers for either of its
 * two borrowed buffers and points slots[0] at the free one. Producers
 * read slots[@slot] afresh after asking, each time they hand it to a
 * writer: a successful submit of a slot may lend it. Main thread. */
bool gfx_surface_slot_writable(gfx_surface_t *s, unsigned slot);

/* A producer that writes slot @slot off the main thread takes it with
 * _begin, which returns the memory to write - slots[@slot] as it is
 * now - and gives it back with _end once nothing writes it any longer
 * (its job settled, or released). Between the two the memory stays
 * valid even if the texture behind it is replaced: a replacement then
 * keeps the old texture, and the last _end unloads it. Main thread;
 * _end of a slot not taken is a no-op. */
uint32_t *gfx_surface_slot_begin(gfx_surface_t *s, unsigned slot);
void gfx_surface_slot_end(gfx_surface_t *s, unsigned slot);

/* Unload the texture and free the surface. A submit in flight keeps
 * the slots alive until it completes, without a release() call; its
 * payload is still freed then. A decode still queued likewise: the
 * surface goes once it is answered. A still with nothing in flight
 * may be freed from the thread that draws it. NULL is a no-op. */
void gfx_surface_free(gfx_surface_t *s);

/* gfx_surface_free() for a surface whose submit was given pixels the
 * caller owns (gfx_surface_submit_external, no payload) and is about
 * to free. With that submit still in flight the video thread has yet
 * to read them, so the surface takes @pixels as the payload and frees
 * them at the completion, with itself: true, and the caller must
 * forget the pointer. Otherwise the surface is freed as usual and the
 * pixels stay the caller's: false. @pixels must be a malloc() block. */
bool gfx_surface_free_adopt(gfx_surface_t *s, void *pixels);

/* gfx_surface_free_adopt() for anything the caller frees with
 * @payload_free, a compressed payload say. */
bool gfx_surface_free_adopt_payload(gfx_surface_t *s, void *payload,
      gfx_surface_payload_free_t payload_free);

/* A count that moves whenever a surface lets a texture go - replaced by
 * a new one, or the surface freed - so a handle taken with
 * GFX_SURFACE_HANDLE() and kept is to be taken again once it moves. */
unsigned gfx_surface_retired(void);

/* A video_player whose frames go to a gfx_surface: decoded into the
 * surface's slots and submitted from there, a dropped frame sent again
 * when the surface gives its slot back. The surface stays the
 * consumer's - it makes it, draws it and frees it - and the player
 * finds it through the consumer's pointer, so a replaced surface is
 * picked up. Main thread. */

/* gfx_surface_player_new flag, beside the video_player ones: frames
 * decoded on the GPU are taken, into a surface asked for with no slots
 * in IMAGE_PIXFMT_NV12 (gfx_surface_new_import). */
#define GFX_SURFACE_PLAYER_GPU (1u << 16)
/* The consumer retains the decoder until stop succeeds, including a
 * queued canvas upload, and forwards releases after retirement. */
#define GFX_SURFACE_PLAYER_HOLD_CANVAS (1u << 17)

typedef struct gfx_surface_player_cbs
{
   void *user;
   void *feed_user;
   /* The surface for @num_slots slots of @dims in @pixfmt, made or
    * reused; NULL: asked again on a later frame. No slots in
    * IMAGE_PIXFMT_NV12: an imported surface (GFX_SURFACE_PLAYER_GPU). */
   gfx_surface_t *(*surface)(void *user, unsigned dims,
         unsigned num_slots, uint32_t pixfmt);
   /* A frame has reached the texture. */
   void (*shown)(void *user, gfx_surface_t *s);
   /* Optional, on the decoding thread before each decode; false ends
    * the playback. */
   bool (*feed)(void *user);
} gfx_surface_player_cbs_t;

typedef struct gfx_surface_player
{
   video_player_t *vp;
   void *stream;              /* borrowed, as the player's */
   void **surface;            /* the consumer's gfx_surface_t pointer */
   gfx_surface_player_cbs_t cb;
   enum image_type_enum type;
   uint32_t hw_output_pixfmt;
   unsigned hw_slot;          /* the player's job a queued GPU frame is */
   bool hold_canvas;
   bool rgba;
   bool threaded;             /* two slots, decoded on the worker */
   bool hw_confirmed;         /* renderer accepted at least one GPU picture */
   bool hw_resent;            /* the frame in flight was sent again */
   /* gfx_surface_player_set_cap: the longest side the frames are
    * drawn at, 0 none.  With it, a larger 8-bit 4:2:0 frame is decoded
    * as its planes into downscale_yuv[] and made the drawn size - into
    * pixels through downscale_out_planes, or into planes for a driver
    * that takes them (downscale_src_dims the frame's size, 0 otherwise). */
   bool resize_pending;
   unsigned downscale_cap;
   unsigned downscale_src_dims;
   uint8_t *downscale_yuv[2];
   uint8_t *downscale_out_planes; /* the planes at the drawn size */
} gfx_surface_player_t;

/* Plays @stream (borrowed) into the surface *@surface names. Main thread;
 * snapshots the hardware-decode setting for this player's lifetime. */
gfx_surface_player_t *gfx_surface_player_new(void *stream,
      enum image_type_enum type, int loop_count, void **surface,
      const gfx_surface_player_cbs_t *cb, unsigned flags);
void gfx_surface_player_free(gfx_surface_player_t *gsp);

/* Before the first poll: the frames are never drawn larger than @cap
 * on their longest side.  An 8-bit 4:2:0 frame larger than that is
 * made that size before it goes up - into pixels where the driver
 * converts no planes itself, into planes that size where it does -
 * not uploaded at its own; the surface the frames go to is that size.
 * 0 (the default): each frame at its own size.  Main thread. */
void gfx_surface_player_set_cap(gfx_surface_player_t *gsp, unsigned cap);

/* The surface's release hook forwards here (@gsp NULL once the player
 * is gone). A frame the driver dropped is sent again, so the texture
 * is not left a frame behind; returns true then, and the slot stays
 * the surface's. A GPU frame dropped and not sent again goes back to
 * its decoder. */
bool gfx_surface_player_release(gfx_surface_player_t *gsp,
      gfx_surface_t *s, unsigned slot);

RETRO_END_DECLS

#endif
