/* Production preview output negotiation and import descriptor. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "configuration.h"
#include "gfx/gfx_thumbnail.h"
#include "gfx/gfx_anim_preview.h"
#include <string/stdstring.h>
#include "gfx/gfx_surface.h"
#include <formats/image_yuv_blit.h>
static unsigned formats, shown, failures;
static bool hdr_source, requirements_ok;
static bool strided_upload = true;
static gfx_surface_t surface;
static video_frame_import_t captured;
static enum gfx_surface_submit_result result = GFX_SURFACE_SUBMIT_DONE;
static unsigned submitted, abandoned, released, recovery_requested;
static video_player_t *player;
#define CHECK(c) do { if (!(c)) { failures++; fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); } } while (0)
bool gfx_surface_query_requirements(unsigned width, gfx_surface_requirements_t *req)
{
   (void)width;
   memset(req, 0, sizeof(*req)); req->formats = formats;
   req->planar_strided = strided_upload;
   return requirements_ok;
}
bool image_transfer_anim_stream_is_hdr(const void *stream, enum image_type_enum type)
{
   (void)stream; (void)type; return hdr_source;
}
static bool planar_source, slotted;
static gfx_surface_planes_t captured_planes;
static unsigned plane_submits, held_plane_submits, held_plane_slot;
static unsigned packed_submits, packed_slot;
static const void *packed_pixels;
#ifdef HAVE_THREADS
static bool wrapper_active;
bool video_driver_thread_wrapper_active(void) { return wrapper_active; }
#endif
enum gfx_surface_submit_result gfx_surface_submit_planes(gfx_surface_t *s,
      const gfx_surface_planes_t *planes, bool rgba)
{
   (void)rgba;
   CHECK(s == &surface);
   captured_planes = *planes;
   plane_submits++;
   return s->inflight ? GFX_SURFACE_SUBMIT_BUSY : GFX_SURFACE_SUBMIT_DONE;
}
static unsigned yuv_set, yuv_sets, submits, submit_slot;
bool image_transfer_anim_stream_can_planar(const void *stream, enum image_type_enum type)
{
   (void)stream; (void)type; return planar_source;
}
static gfx_surface_t *make_surface(void *user, unsigned dims, unsigned slots, uint32_t pixfmt)
{
   (void)user;
   if (slotted)
   {
      /* a software decode's surface, in the format asked for */
      memset(&surface, 0, sizeof(surface));
      CHECK(slots == 1 || slots == 2);
      surface.dims = dims; surface.num_slots = slots; surface.pixfmt = pixfmt;
      surface.pitch[0] = surface.pitch[1] = (size_t)VIDEO_SCALE_W(dims)
         * IMAGE_PIXFMT_BPP(pixfmt);
      return &surface;
   }
   CHECK(!slots && pixfmt == IMAGE_PIXFMT_NV12);
   surface.dims = dims; surface.imported = true;
   return &surface;
}
void gfx_surface_set_yuv(gfx_surface_t *s, unsigned flags)
{
   CHECK(s == &surface && GFX_SURFACE_IS_PLANAR(s));
   yuv_set = flags; yuv_sets++;
}
enum gfx_surface_submit_result gfx_surface_submit_pixels(gfx_surface_t *s,
      const void *pixels, bool rgba)
{
   (void)s; (void)pixels; (void)rgba;
   CHECK(false);
   return GFX_SURFACE_SUBMIT_FAILED;
}
static void saw(void *user, gfx_surface_t *s)
{
   (void)user; CHECK(s == &surface); shown++;
}
enum gfx_surface_submit_result gfx_surface_submit_pixels_held(gfx_surface_t *s, unsigned slot,
      const void *pixels, bool rgba)
{
   (void)rgba;
   CHECK(s == &surface && pixels);
   packed_submits++; packed_slot = slot; packed_pixels = pixels;
   return s->inflight ? GFX_SURFACE_SUBMIT_BUSY : GFX_SURFACE_SUBMIT_QUEUED;
}

enum gfx_surface_submit_result gfx_surface_submit_planes_held(gfx_surface_t *s, unsigned slot,
      const gfx_surface_planes_t *p, bool rgba)
{
   held_plane_submits++;
   held_plane_slot = slot;
   gfx_surface_submit_planes(s, p, rgba);
   return s->inflight ? GFX_SURFACE_SUBMIT_BUSY : GFX_SURFACE_SUBMIT_QUEUED;
}

enum gfx_surface_submit_result gfx_surface_submit_import(gfx_surface_t *s,
      const video_frame_import_t *frame)
{
   CHECK(s == &surface); captured = *frame; submitted++;
   return result;
}
enum gfx_surface_submit_result gfx_surface_submit(gfx_surface_t *s,
      unsigned slot, bool rgba)
{
   (void)rgba;
   CHECK(slotted && s == &surface);
   submits++; submit_slot = slot;
   return s->inflight ? GFX_SURFACE_SUBMIT_BUSY : GFX_SURFACE_SUBMIT_DONE;
}
bool gfx_surface_wants_rgba(void) { return false; }

/* the capped path: the slot it writes and the conversion it asks for */
static unsigned slot_begins, slot_ends, scales;
static bool slot_locked;
static struct
{
   uint32_t *dst;
   unsigned dst_stride, dw, dh, ys, cbs, crs, step, w, h, flags;
   const uint8_t *y, *cb, *cr;
   uint8_t *scratch;
} scaled;
static uint32_t slot_mem[2][64 * 32];
static unsigned i420_scales;
static struct
{
   uint8_t *dst;
   unsigned dw, dh, ys, cbs, crs, step, w, h;
   const uint8_t *y, *cb, *cr;
} scaled_i420;
void image_yuv_420_scale_i420(uint8_t *dst, unsigned dw, unsigned dh,
      const uint8_t *y, unsigned y_stride, const uint8_t *cb,
      unsigned cb_stride, const uint8_t *cr, unsigned cr_stride,
      unsigned chroma_step, unsigned w, unsigned h)
{
   i420_scales++;
   scaled_i420.dst = dst; scaled_i420.dw = dw; scaled_i420.dh = dh;
   scaled_i420.y = y; scaled_i420.ys = y_stride; scaled_i420.cb = cb;
   scaled_i420.cbs = cb_stride; scaled_i420.cr = cr;
   scaled_i420.crs = cr_stride; scaled_i420.step = chroma_step;
   scaled_i420.w = w; scaled_i420.h = h;
}
uint32_t *gfx_surface_slot_begin(gfx_surface_t *s, unsigned slot)
{
   CHECK(s == &surface && slot < 2);
   slot_begins++;
   return slot_mem[slot];
}
void gfx_surface_slot_end(gfx_surface_t *s, unsigned slot)
{
   CHECK(s == &surface && slot < 2);
   slot_ends++;
}
bool gfx_surface_slot_writable(gfx_surface_t *s, unsigned slot)
{
   (void)s; (void)slot;
   return !slot_locked;
}
void image_yuv_420_scale_rgb32(uint32_t *dst, unsigned dst_stride,
      unsigned dw, unsigned dh, const uint8_t *y, unsigned y_stride,
      const uint8_t *cb, unsigned cb_stride, const uint8_t *cr,
      unsigned cr_stride, unsigned chroma_step, unsigned w, unsigned h,
      unsigned flags, uint8_t *scratch)
{
   scales++;
   scaled.scratch = scratch;
   scaled.dst = dst; scaled.dst_stride = dst_stride;
   scaled.dw = dw; scaled.dh = dh; scaled.y = y; scaled.ys = y_stride;
   scaled.cb = cb; scaled.cbs = cb_stride; scaled.cr = cr;
   scaled.crs = cr_stride; scaled.step = chroma_step;
   scaled.w = w; scaled.h = h; scaled.flags = flags;
}
void video_player_slot_released(video_player_t *vp, unsigned slot)
{
   CHECK(vp == player && slot == 3);
   released++;
}
bool video_player_request_software(video_player_t *vp)
{
   CHECK(vp == player);
   recovery_requested++;
   return true;
}
static void abandon(void *owner, uint64_t done, uint64_t value)
{
   CHECK(owner == &abandoned && done == 88 && value == 7);
   abandoned++;
}
/* Constructor dependencies are inert; capture the real sink it publishes. */
static settings_t policy_settings;
static bool policy_settings_present;
static unsigned policy_reads;
static video_player_sink_t policy_sink;
settings_t *config_get_ptr(void)
{
   policy_reads++;
   return policy_settings_present ? &policy_settings : NULL;
}
video_player_t *video_player_new(void *stream, enum image_type_enum type,
      int loop_count, const video_player_sink_t *sink, unsigned flags)
{
   CHECK(stream == &policy_settings && type == IMAGE_TYPE_MP4);
   CHECK(loop_count == 1 && flags == VIDEO_PLAYER_INLINE);
   policy_sink = *sink;
   return (video_player_t*)&policy_sink;
}
static bool gfx_surface_player_feed(void *user)
{
   (void)user;
   return false;
}
static void gfx_surface_player_decoded(void *user, enum video_player_how how)
{
   (void)user; (void)how;
}
static unsigned policy_cpu_opens, policy_hw_opens;
static void gfx_thumbnail_anim_close(gfx_thumbnail_t *thumbnail)
{
   (void)thumbnail;
}
gfx_anim_preview_t *gfx_anim_preview_open(const char *path, int png_probe)
{
   CHECK(!strcmp(path, "policy.mp4") && png_probe == -1);
   policy_cpu_opens++;
   return NULL;
}
gfx_anim_preview_t *gfx_anim_preview_open_hw(const char *path, int png_probe)
{
   CHECK(!strcmp(path, "policy.mp4") && png_probe == -1);
   policy_hw_opens++;
   return NULL;
}
bool gfx_anim_preview_windowed(const gfx_anim_preview_t *preview)
{
   (void)preview;
   CHECK(false);
   return false;
}
void gfx_anim_preview_release(gfx_anim_preview_t *preview)
{
   (void)preview;
   CHECK(false);
}
static bool gfx_thumbnail_anim_install(gfx_thumbnail_t *thumbnail,
      void *stream, enum image_type_enum type, void *buf, size_t len,
      struct data_transfer *dt, int windowed, const char *path)
{
   (void)thumbnail; (void)stream; (void)type; (void)buf; (void)len;
   (void)dt; (void)windowed; (void)path;
   CHECK(false);
   return false;
}
bool image_transfer_anim_stream_stop_hw(void *stream, enum image_type_enum type)
{
   (void)stream; (void)type;
   CHECK(false);
   return false;
}
bool video_player_set_hw_fallback(video_player_t *vp,
      video_player_hw_restart_t restart, void *user)
{
   CHECK(vp == (video_player_t*)&policy_sink && restart != NULL);
   CHECK(user == policy_sink.user);
   return true;
}
#include "surface.inc"
static void policy_snapshot(void)
{
   gfx_surface_player_cbs_t cb;
   gfx_thumbnail_t thumbnail;
   unsigned mode;
   memset(&cb, 0, sizeof(cb));
   memset(&thumbnail, 0, sizeof(thumbnail));
   cb.surface = make_surface;
   cb.shown = saw;
   for (mode = 0; mode < 4; mode++)
   {
      gfx_surface_player_t *gsp;
      void *output = &surface;
      bool enabled = mode == 1 || mode == 3;
      unsigned flags = VIDEO_PLAYER_INLINE;
      policy_settings_present = mode != 3;
      policy_settings.uints.video_hw_decode = (mode == 1 || mode == 2)
         ? VIDEO_HW_DECODE_AUTO : VIDEO_HW_DECODE_OFF;
      if (mode != 2)
         flags |= GFX_SURFACE_PLAYER_GPU;
      policy_cpu_opens = policy_hw_opens = 0;
      gfx_thumbnail_anim_open_probed(&thumbnail, "policy.mp4", -1);
      CHECK(policy_hw_opens == (mode != 0 ? 1u : 0u));
      CHECK(policy_cpu_opens == (mode == 0 ? 1u : 0u));
      policy_reads = 0;
      gsp = gfx_surface_player_new(&policy_settings, IMAGE_TYPE_MP4, 1,
            &output, &cb, flags);
      CHECK(gsp != NULL && policy_reads == 1);
      CHECK((policy_sink.start_hw != NULL) == enabled);
      /* A changed setting affects the next player, not this sink. Its
       * native constructor must not query mutable frontend policy. */
      policy_settings.uints.video_hw_decode = mode == 1
         ? VIDEO_HW_DECODE_OFF : VIDEO_HW_DECODE_AUTO;
      if (policy_sink.start_hw)
         CHECK(policy_sink.start_hw(policy_sink.user, 32, 16, 2) == 0);
      CHECK((policy_sink.start_hw != NULL) == enabled && policy_reads == 1);
      free(gsp);
   }
}

static void retry_ownership(void)
{
   static const enum gfx_surface_submit_result results[] = {
      GFX_SURFACE_SUBMIT_DONE, GFX_SURFACE_SUBMIT_QUEUED,
      GFX_SURFACE_SUBMIT_BUSY, GFX_SURFACE_SUBMIT_DROPPED,
      GFX_SURFACE_SUBMIT_FAILED
   };
   gfx_surface_player_t gsp;
   unsigned i, mode, transient;
   for (transient = 0; transient < 2; transient++)
      for (mode = 0; mode < 4; mode++)
         for (i = 0; i < sizeof(results) / sizeof(results[0]); i++)
         {
            bool queued;
            bool refused = true;
            bool retry = mode == 0 || mode == 3;
            memset(&gsp, 0, sizeof(gsp));
            memset(&surface, 0, sizeof(surface));
            player = (video_player_t*)&gsp;
            gsp.vp = player;
            gsp.hw_slot = 3;
            gsp.hw_resent = mode == 1;
            gsp.hw_confirmed = mode == 3;
            surface.imported = surface.dropped = true;
#ifdef HAVE_THREADS
            surface.node.kind = VIDEO_THREAD_ASYNC_IMPORT;
            surface.node.dropped = transient != 0;
            refused = !transient;
#else
            (void)transient;
#endif
            if (retry && results[i] == GFX_SURFACE_SUBMIT_FAILED)
               refused = true;
            else if (retry && results[i] == GFX_SURFACE_SUBMIT_DROPPED)
               refused = false;
            surface.import.owner = &abandoned;
            surface.import.abandon = abandon;
            surface.import.done = 88;
            surface.import.done_value = 7;
            result = results[i];
            submitted = abandoned = released = recovery_requested = 0;
            queued = gfx_surface_player_release(mode == 2 ? NULL : &gsp,
                  &surface, 0);
            CHECK(submitted == (retry ? 1u : 0u));
            CHECK(queued == (retry && result == GFX_SURFACE_SUBMIT_QUEUED));
            CHECK(abandoned == ((!retry || (result != GFX_SURFACE_SUBMIT_DONE
                        && result != GFX_SURFACE_SUBMIT_QUEUED)) ? 1u : 0u));
            CHECK(released == (mode != 2 && !queued ? 1u : 0u));
            CHECK(recovery_requested == ((mode != 2 && !queued && surface.dropped
                     && refused && !gsp.hw_confirmed) ? 1u : 0u));
            if (retry && result == GFX_SURFACE_SUBMIT_DONE)
               CHECK(!surface.dropped);
            if (queued)
            {
               CHECK(gsp.hw_resent);
               /* The accepted retry is still pending; the first release
                * must not return its decoder slot or signal abandonment. */
               surface.dropped = false;
               CHECK(!gfx_surface_player_release(&gsp, &surface, 0));
               CHECK(!abandoned && released == 1 && submitted == 1);
            }
         }
}

/* A software decode's surface format by what the driver samples and
 * what the source is: planes where the driver converts them and the
 * source can hand them out, half floats ahead of them for an HDR
 * source, 8888 otherwise; a planar frame's colour flags reach the
 * surface ahead of the submit that reads them, and not while an
 * earlier frame is still in flight. */
static void planar_start(void)
{
   gfx_surface_player_t gsp;
   video_player_frame_t frame;
   void *current = NULL;
   unsigned i;
   slotted = true;
   requirements_ok = true;
   for (i = 0; i < 8; i++)
   {
      int flags;
      bool driver_planar = (i & 1) != 0;
      uint32_t expected;
      planar_source = (i & 2) != 0;
      hdr_source    = (i & 4) != 0;
      formats       = IMAGE_PIXFMT_8888 | IMAGE_PIXFMT_FP16
         | (driver_planar ? (IMAGE_PIXFMT_I420 | IMAGE_PIXFMT_NV12) : 0);
      expected      = hdr_source ? IMAGE_PIXFMT_FP16
         : (driver_planar && planar_source) ? IMAGE_PIXFMT_I420
         : IMAGE_PIXFMT_8888;
      memset(&gsp, 0, sizeof(gsp));
      gsp.cb.surface = make_surface; gsp.cb.shown = saw;
      gsp.surface    = &current;
      flags = gfx_surface_player_start(&gsp, 32, 16, 2);
      CHECK(flags >= 0 && surface.pixfmt == expected);
      CHECK(!(flags & VIDEO_PLAYER_BORROW_PLANES));
      CHECK(((flags & VIDEO_PLAYER_I420) != 0)
            == (expected == IMAGE_PIXFMT_I420));
      CHECK(((flags & VIDEO_PLAYER_FP16) != 0)
            == (expected == IMAGE_PIXFMT_FP16));
      /* a planar slot is a packed I420 frame: rows of luma bytes */
      current = &surface;
      if (expected == IMAGE_PIXFMT_I420)
         CHECK(gfx_surface_player_slot_stride(&gsp, 1) == 32);
      current = NULL;
   }

   /* planar_source and driver_planar, SDR: the last start above made an
    * I420 surface only if i == 3 came last; make it again */
   planar_source = true; hdr_source = false;
   formats = IMAGE_PIXFMT_8888 | IMAGE_PIXFMT_I420 | IMAGE_PIXFMT_NV12;
   memset(&gsp, 0, sizeof(gsp));
   gsp.cb.surface = make_surface; gsp.cb.shown = saw;
   gsp.surface    = &current;
   CHECK(gfx_surface_player_start(&gsp, 32, 16, 2) & VIDEO_PLAYER_I420);
   current = &surface;
   memset(&frame, 0, sizeof(frame));
   frame.slot = 1; frame.yuv = 6; frame.how = VIDEO_PLAYER_DIRECT;
   yuv_sets = submits = 0;
   CHECK(gfx_surface_player_present(&gsp, &frame) == VIDEO_PLAYER_PRESENT_DONE);
   CHECK(yuv_sets == 1 && yuv_set == 6 && submits == 1 && submit_slot == 1);
   surface.inflight = 1;
   frame.slot = 0; frame.yuv = 4;
   CHECK(gfx_surface_player_present(&gsp, &frame) == VIDEO_PLAYER_PRESENT_BUSY);
   CHECK(yuv_sets == 1 && yuv_set == 6 && submits == 2);
   surface.inflight = 0;
   CHECK(gfx_surface_player_present(&gsp, &frame) == VIDEO_PLAYER_PRESENT_DONE);
   CHECK(yuv_sets == 2 && yuv_set == 4 && submit_slot == 0);
   /* A row-at-a-time backend keeps its efficient packed upload. */
   strided_upload = false;
   CHECK(gfx_surface_player_start(&gsp, 32, 16, 1) & VIDEO_PLAYER_BORROW_PLANES);
   CHECK(!(gfx_surface_player_start(&gsp, 32, 16, 1)
            & VIDEO_PLAYER_BORROW_STRIDED));
   strided_upload = true;
   /* Only inline, direct video negotiates a decoder-plane borrow. */
   CHECK(gfx_surface_player_start(&gsp, 32, 16, 1)
         & VIDEO_PLAYER_BORROW_PLANES);
   CHECK(gfx_surface_player_start(&gsp, 32, 16, 1)
         & VIDEO_PLAYER_BORROW_STRIDED);
   {
      struct texture_planar view;
      uint8_t y[32 * 16], u[16 * 8], v[16 * 8];
      memset(&view, 0, sizeof(view));
      view.planes[0] = y; view.planes[1] = u; view.planes[2] = v;
      view.strides[0] = 32; view.strides[1] = view.strides[2] = 16;
      view.chroma_step = 1;
      frame.planar = &view;
      plane_submits = 0;
      CHECK(gfx_surface_player_present(&gsp, &frame) == VIDEO_PLAYER_PRESENT_DONE);
      CHECK(plane_submits == 1 && captured_planes.planes[0] == y
            && captured_planes.planes[1] == u && captured_planes.planes[2] == v
            && captured_planes.strides[0] == 32 && captured_planes.strides[1] == 16
            && captured_planes.chroma_step == 1);
      surface.inflight = 1;
      CHECK(gfx_surface_player_present(&gsp, &frame) == VIDEO_PLAYER_PRESENT_BUSY);
      surface.inflight = 0;
      frame.planar = NULL;
   }
#ifdef HAVE_THREADS
   wrapper_active = true;
   CHECK(!(gfx_surface_player_start(&gsp, 32, 16, 1)
            & VIDEO_PLAYER_BORROW_PLANES));
   gsp.hold_canvas = true;
   {
      struct texture_planar view;
      uint8_t bytes[3] = {0};
      unsigned flags = gfx_surface_player_start(&gsp, 32, 16, 1);
      CHECK((flags & (VIDEO_PLAYER_HOLD_CANVAS | VIDEO_PLAYER_BORROW_PLANES
                  | VIDEO_PLAYER_BORROW_STRIDED))
            == (VIDEO_PLAYER_HOLD_CANVAS | VIDEO_PLAYER_BORROW_PLANES
                  | VIDEO_PLAYER_BORROW_STRIDED));
      flags = gfx_surface_player_start(&gsp, 32, 16, 2);
      CHECK((flags & VIDEO_PLAYER_BORROW_PLANES) && !(flags & VIDEO_PLAYER_HOLD_CANVAS));
      memset(&view, 0, sizeof(view));
      view.planes[0] = bytes; view.planes[1] = bytes + 1; view.planes[2] = bytes + 2;
      view.strides[0] = 64; view.strides[1] = view.strides[2] = 32; view.chroma_step = 1;
      frame.planar = &view; frame.slot = 1; held_plane_submits = 0;
      CHECK(gfx_surface_player_present(&gsp, &frame) == VIDEO_PLAYER_PRESENT_QUEUED);
      CHECK(held_plane_submits == 1 && held_plane_slot == 1
            && captured_planes.planes[0] == bytes
            && captured_planes.strides[0] == 64);
      surface.inflight = 1;
      CHECK(gfx_surface_player_present(&gsp, &frame) == VIDEO_PLAYER_PRESENT_BUSY);
      surface.inflight = 0;
      /* A refused upload retries retained decoder planes, not unwritten slots. */
      surface.planar = view;
      surface.planar.yuv = 2;
      surface.img.planar = &surface.planar;
      surface.dropped = 1;
      held_plane_submits = 0;
      CHECK(gfx_surface_player_release(&gsp, &surface, 1));
      CHECK(held_plane_submits == 1 && held_plane_slot == 1
            && captured_planes.planes[0] == bytes
            && captured_planes.strides[0] == 64 && yuv_set == 2);
      surface.dropped = 0;
      frame.planar = NULL;
      planar_source = false;
      flags = gfx_surface_player_start(&gsp, 32, 16, 2);
      CHECK(flags & VIDEO_PLAYER_BORROW_PIXELS);
      frame.pixels = (const uint32_t*)bytes;
      packed_submits = 0;
      CHECK(gfx_surface_player_present(&gsp, &frame) == VIDEO_PLAYER_PRESENT_QUEUED);
      CHECK(packed_submits == 1 && packed_slot == 1 && packed_pixels == bytes);
      surface.img.pixels = (uint32_t*)bytes;
      surface.dropped = 1;
      packed_submits = 0;
      CHECK(gfx_surface_player_release(&gsp, &surface, 1));
      CHECK(packed_submits == 1 && packed_slot == 1 && packed_pixels == bytes);
      surface.dropped = 0;
      frame.pixels = NULL;
   }
   wrapper_active = false;
#endif
   slotted = false;
   memset(&surface, 0, sizeof(surface));
}

/* A cap on the frames' size: a planar source's frame larger than the
 * cap has its planes decoded into the player's own buffers and made
 * the capped size in the slot, keeping the frame's shape - into pixels
 * on a driver that takes no planes, into planes on one that does - and
 * the surface is that size; at or under the cap, or from a source that
 * gives none, nothing changes. */
static void capped_start(void)
{
   gfx_surface_player_t gsp;
   video_player_frame_t frame;
   void *current = NULL;
   unsigned slots;
   slotted = true; requirements_ok = true; hdr_source = false;
   planar_source = true;
   formats = IMAGE_PIXFMT_8888;
   for (slots = 1; slots <= 2; slots++)
   {
      int flags;
      uint8_t *y;
      memset(&gsp, 0, sizeof(gsp));
      gsp.cb.surface = make_surface; gsp.cb.shown = saw;
      gsp.surface    = &current;
      gsp.downscale_cap        = 64;
      gsp.hold_canvas = true;
      /* 256 x 96 to 64 across: 64 x 24 */
      flags = gfx_surface_player_start(&gsp, 256, 96, slots);
      CHECK(flags >= 0 && (flags & VIDEO_PLAYER_I420));
      CHECK(!(flags & (VIDEO_PLAYER_HOLD_CANVAS | VIDEO_PLAYER_BORROW_PIXELS
                  | VIDEO_PLAYER_FP16)));
      /* in line, the decoder's planes are read in place, strided or
       * not; from the worker, packed into the player's buffers */
      CHECK(((flags & VIDEO_PLAYER_BORROW_PLANES) != 0) == (slots == 1)
            && ((flags & VIDEO_PLAYER_BORROW_STRIDED) != 0) == (slots == 1));
      CHECK(surface.pixfmt == IMAGE_PIXFMT_8888
            && surface.dims == VIDEO_SCALE_PACK(64, 24)
            && surface.num_slots == slots);
      CHECK(gsp.downscale_src_dims == VIDEO_SCALE_PACK(256, 96) && gsp.downscale_yuv[0]
            && (slots == 1 || gsp.downscale_yuv[1]));
      current = &surface;
      /* the planes go to the player's buffer, tight */
      CHECK(gfx_surface_player_slot_begin(&gsp, slots - 1)
            == (uint32_t*)gsp.downscale_yuv[slots - 1]);
      CHECK(gfx_surface_player_slot_stride(&gsp, slots - 1) == 256);
      slot_ends = 0;
      gfx_surface_player_slot_end(&gsp, slots - 1);
      CHECK(slot_ends == 0);
      /* present: made into pixels in the slot at 64 x 24, submitted */
      memset(&frame, 0, sizeof(frame));
      frame.slot = slots - 1; frame.yuv = IMAGE_YUV_FLAG_BT709;
      frame.how  = VIDEO_PLAYER_DIRECT;
      surface.pitch[0] = surface.pitch[1] = 64 * 4 + 32;  /* padded */
      scales = submits = slot_begins = slot_ends = 0;
      CHECK(gfx_surface_player_present(&gsp, &frame)
            == VIDEO_PLAYER_PRESENT_DONE);
      y = gsp.downscale_yuv[slots - 1];
      CHECK(scales == 1 && submits == 1 && submit_slot == slots - 1);
      CHECK(slot_begins == 1 && slot_ends == 1);
      CHECK(scaled.dst == slot_mem[slots - 1]
            && scaled.dst_stride == 64 + 8
            && scaled.dw == 64 && scaled.dh == 24
            && scaled.w == 256 && scaled.h == 96 && scaled.step == 1
            && scaled.y == y && scaled.ys == 256
            && scaled.cb == y + 256 * 96 && scaled.cbs == 128
            && scaled.cr == y + 256 * 96 + 128 * 48 && scaled.crs == 128
            && scaled.flags == IMAGE_YUV_FLAG_BT709
            && gsp.downscale_out_planes && scaled.scratch == gsp.downscale_out_planes);
      /* a slot not to be written yet: offered again, nothing written */
      slot_locked = true;
      CHECK(gfx_surface_player_present(&gsp, &frame)
            == VIDEO_PLAYER_PRESENT_BUSY);
      slot_locked = false;
      CHECK(scales == 1 && submits == 1);
      if (slots == 1)
      {
         struct texture_planar view;
         static uint8_t py[1], pu[1], pv[1];
         /* in line, the one slot is not written while it is in flight */
         surface.inflight = 1;
         CHECK(gfx_surface_player_present(&gsp, &frame)
               == VIDEO_PLAYER_PRESENT_BUSY && scales == 1);
         surface.inflight = 0;
         /* lent planes are read where they lie, with their strides */
         memset(&view, 0, sizeof(view));
         view.planes[0] = py; view.planes[1] = pu; view.planes[2] = pv;
         view.strides[0] = 320; view.strides[1] = 176;
         view.strides[2] = 160; view.chroma_step = 1;
         frame.planar = &view;
         CHECK(gfx_surface_player_present(&gsp, &frame)
               == VIDEO_PLAYER_PRESENT_DONE && scales == 2);
         CHECK(scaled.y == py && scaled.ys == 320 && scaled.cb == pu
               && scaled.cbs == 176 && scaled.cr == pv && scaled.crs == 160
               && scaled.w == 256 && scaled.h == 96);
         frame.planar = NULL;
      }
      current = NULL;
      free(gsp.downscale_yuv[0]);
      free(gsp.downscale_yuv[1]);
      free(gsp.downscale_out_planes);
   }
   /* tall: 96 x 256 to 64 high: 24 x 64 */
   memset(&gsp, 0, sizeof(gsp));
   gsp.cb.surface = make_surface; gsp.cb.shown = saw;
   gsp.surface    = &current;
   gsp.downscale_cap        = 64;
   CHECK(gfx_surface_player_start(&gsp, 96, 256, 2) & VIDEO_PLAYER_I420);
   CHECK(surface.dims == VIDEO_SCALE_PACK(24, 64));
   free(gsp.downscale_yuv[0]); free(gsp.downscale_yuv[1]); free(gsp.downscale_out_planes);
   /* A driver that converts planes: the planes made the capped size,
    * into the I420 surface's packed slot, with the frame's colours */
   {
      memset(&gsp, 0, sizeof(gsp));
      gsp.cb.surface = make_surface; gsp.cb.shown = saw;
      gsp.surface    = &current;
      gsp.downscale_cap        = 64;
      planar_source  = true;
      formats        = IMAGE_PIXFMT_8888 | IMAGE_PIXFMT_I420
         | IMAGE_PIXFMT_NV12;
      CHECK(gfx_surface_player_start(&gsp, 256, 96, 2) == VIDEO_PLAYER_I420);
      CHECK(surface.pixfmt == IMAGE_PIXFMT_I420
            && surface.dims == VIDEO_SCALE_PACK(64, 24)
            && gsp.downscale_src_dims == VIDEO_SCALE_PACK(256, 96)
            && gsp.downscale_yuv[0] && gsp.downscale_yuv[1] && !gsp.downscale_out_planes);
      current = &surface;
      CHECK(gfx_surface_player_slot_begin(&gsp, 1) == (uint32_t*)gsp.downscale_yuv[1]);
      memset(&frame, 0, sizeof(frame));
      frame.slot = 1; frame.yuv = 6; frame.how = VIDEO_PLAYER_DIRECT;
      i420_scales = scales = submits = yuv_sets = 0;
      CHECK(gfx_surface_player_present(&gsp, &frame)
            == VIDEO_PLAYER_PRESENT_DONE);
      CHECK(i420_scales == 1 && scales == 0 && submits == 1
            && submit_slot == 1 && yuv_sets == 1 && yuv_set == 6);
      CHECK(scaled_i420.dst == (uint8_t*)slot_mem[1]
            && scaled_i420.dw == 64 && scaled_i420.dh == 24
            && scaled_i420.w == 256 && scaled_i420.h == 96
            && scaled_i420.y == gsp.downscale_yuv[1] && scaled_i420.ys == 256
            && scaled_i420.cb == gsp.downscale_yuv[1] + 256 * 96
            && scaled_i420.cbs == 128 && scaled_i420.step == 1);
      /* one in flight keeps its colours: offered again, nothing made */
      surface.inflight = 1;
      CHECK(gfx_surface_player_present(&gsp, &frame)
            == VIDEO_PLAYER_PRESENT_BUSY);
      CHECK(i420_scales == 1 && yuv_sets == 1);
      surface.inflight = 0;
      current = NULL;
      free(gsp.downscale_yuv[0]); free(gsp.downscale_yuv[1]);
   }
   /* none of it: at the cap, or a source that gives no planes */
   {
      unsigned k;
      for (k = 0; k < 2; k++)
      {
         int flags;
         memset(&gsp, 0, sizeof(gsp));
         gsp.cb.surface = make_surface; gsp.cb.shown = saw;
         gsp.surface    = &current;
         gsp.downscale_cap        = k == 0 ? 256 : 64;
         planar_source  = k == 0;
         formats        = IMAGE_PIXFMT_8888;
         flags = gfx_surface_player_start(&gsp, 256, 96, 2);
         CHECK(flags >= 0 && !gsp.downscale_src_dims && !gsp.downscale_yuv[0] && !gsp.downscale_out_planes
               && surface.dims == VIDEO_SCALE_PACK(256, 96));
         CHECK(!(flags & VIDEO_PLAYER_I420));
      }
   }
   planar_source = false;
}

int main(void)
{
   gfx_surface_player_t gsp;
   video_player_frame_t frame;
   video_hw_frame_t hw;
   unsigned i;
   memset(&gsp, 0, sizeof(gsp)); memset(&frame, 0, sizeof(frame));
   memset(&hw, 0, sizeof(hw));
   gsp.cb.surface = make_surface; gsp.cb.shown = saw;
   hw.pixfmt = IMAGE_PIXFMT_P010; hw.width = 32; hw.height = 16;
   hw.image = 17; hw.color.primaries = hw.color.matrix = 9; hw.color.transfer = 16;
   frame.hw = &hw;
   for (i = 0; i < 8; i++)
   {
      uint32_t expected;
      requirements_ok = (i & 1) != 0; hdr_source = (i & 2) != 0;
      formats = IMAGE_PIXFMT_8888 | ((i & 4) ? IMAGE_PIXFMT_FP16 : 0);
      expected = i == 7 ? IMAGE_PIXFMT_FP16 : IMAGE_PIXFMT_8888;
      CHECK(gfx_surface_player_start_hw(&gsp, 32, 16, 2) == 0);
      CHECK(gfx_surface_player_present_hw(&gsp, &surface, &frame) == VIDEO_PLAYER_PRESENT_DONE);
      CHECK(captured.output_pixfmt == expected && captured.pixfmt == IMAGE_PIXFMT_P010);
      CHECK(captured.image == 17 && captured.color.transfer == 16);
   }
   CHECK(!VIDEO_FRAME_IMPORT_IS_CPU(&captured));
   CHECK(shown == 8);
   result = GFX_SURFACE_SUBMIT_DROPPED;
   gsp.threaded = false;
   CHECK(gfx_surface_player_present_hw(&gsp, &surface, &frame) == VIDEO_PLAYER_PRESENT_BUSY);
   CHECK(!VIDEO_FRAME_IMPORT_IS_CPU(&captured));
   CHECK(shown == 8);
   result = GFX_SURFACE_SUBMIT_DONE;
   hw.width = 16; hw.height = 8;
   surface.inflight = 1;
   CHECK(gfx_surface_player_present_hw(&gsp, &surface, &frame) == VIDEO_PLAYER_PRESENT_BUSY);
   CHECK(surface.dims == VIDEO_SCALE_PACK(32, 16));
   surface.inflight = 0;
   CHECK(gfx_surface_player_present_hw(&gsp, &surface, &frame) == VIDEO_PLAYER_PRESENT_DONE);
   CHECK(surface.dims == VIDEO_SCALE_PACK(16, 8) && captured.dims == surface.dims);
   CHECK(captured.image == hw.image && captured.owner == hw.owner);
   hw.width = 32; hw.height = 16;
   CHECK(gfx_surface_player_present_hw(&gsp, &surface, &frame) == VIDEO_PLAYER_PRESENT_DONE);
   CHECK(surface.dims == VIDEO_SCALE_PACK(32, 16));
   retry_ownership();
   policy_snapshot();
   planar_start();
   capped_start();
   puts(failures ? "Surface import output: FAIL" : "Surface import output: PASS");
   return failures ? 1 : 0;
}
