/* The gl2 driver's PBO readback ring against a scripted GL: fences are
 * handed out and signalled by the test, and the map is counted, so a
 * read that waits on the GPU, or maps a slot whose fence has not
 * signalled, is a failure.
 *
 * Also the raster font's atlas texture following a grown atlas: the
 * texture takes the new size only with the scratch to fill it in hand,
 * so with the allocation refused the font keeps the size it has, and a
 * region of the atlas past that size goes no further than the texture.
 * The scratch is kept: uploads after it was made allocate nothing. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Allocations gl2.c makes, the next @fail_mallocs of them refused */
static int fail_mallocs;
static void *test_malloc(size_t n)
{
   if (fail_mallocs)
   {
      fail_mallocs--;
      return NULL;
   }
   return malloc(n);
}
#define malloc test_malloc
#include "../../../gfx/drivers/gl2.c"
#undef malloc

#define W 64
#define H 32

/* The scripted GL. */
#define MAX_SYNCS 64
static int      sync_signalled[MAX_SYNCS];
static int      sync_live[MAX_SYNCS];
static unsigned syncs_created;
static unsigned syncs_deleted;
static unsigned maps;
static GLenum forced_wait_result;
static uint32_t pixels[W * H];

static GLsync fake_fence_sync(GLenum condition, GLbitfield flags)
{
   unsigned id = ++syncs_created;
   (void)condition; (void)flags;
   if (id >= MAX_SYNCS)
      abort();
   sync_live[id]      = 1;
   sync_signalled[id] = 0;
   return (GLsync)(uintptr_t)id;
}

static GLenum fake_client_wait_sync(GLsync sync, GLbitfield flags,
      GLuint64 timeout)
{
   unsigned id = (unsigned)(uintptr_t)sync;
   (void)flags;
   if (timeout != 0)
   {
      printf("  [FAIL] glClientWaitSync asked to wait\n");
      exit(1);
   }
   if (!sync_live[id])
   {
      printf("  [FAIL] glClientWaitSync on a deleted sync\n");
      exit(1);
   }
   return forced_wait_result ? forced_wait_result
      : sync_signalled[id] ? GL_ALREADY_SIGNALED : GL_TIMEOUT_EXPIRED;
}

static void fake_delete_sync(GLsync sync)
{
   unsigned id = (unsigned)(uintptr_t)sync;
   if (!sync_live[id])
   {
      printf("  [FAIL] glDeleteSync twice\n");
      exit(1);
   }
   sync_live[id] = 0;
   syncs_deleted++;
}

static void fake_gen_buffers(GLsizei n, GLuint *ids)
{
   static GLuint next = 1;
   GLsizei i;
   for (i = 0; i < n; i++)
      ids[i] = next++;
}

static void fake_delete_buffers(GLsizei n, const GLuint *ids)
{
   (void)n; (void)ids;
}

static void fake_bind_buffer(GLenum target, GLuint id)
{
   (void)target; (void)id;
}

static void fake_buffer_data(GLenum target, GLsizeiptr size,
      const void *data, GLenum usage)
{
   (void)target; (void)size; (void)data; (void)usage;
}

static void *fake_map_buffer(GLenum target, GLenum access)
{
   (void)target; (void)access;
   maps++;
   return pixels;
}

static GLboolean fake_unmap_buffer(GLenum target)
{
   (void)target;
   return GL_TRUE;
}

#include "gl11_fakes.h"

#ifdef GL2_FONT_COVERAGE_TEXTURE
static GLint    font_alloc_fmt;
static unsigned font_alloc_dims;
static void font_capture_alloc(GLuint texture, GLint fmt, GLsizei w, GLsizei h)
{
   (void)texture;
   font_alloc_fmt  = fmt;
   font_alloc_dims = VIDEO_SCALE_PACK(w, h);
}

static const void *font_upload_src;
static void font_capture_upload(GLuint texture, const void *src)
{
   (void)texture;
   font_upload_src = src;
}
#endif

static int fails;

#define CHECK(cond, what) do { \
   if (cond) printf("  [ok]   %s\n", what); \
   else { printf("  [FAIL] %s\n", what); fails++; } \
} while (0)

static bool read_next(gl2_t *gl, uint8_t *out, bool bgrx)
{
   return gl2_renderchain_read_viewport(gl, out, true, bgrx);
}

static struct font_atlas *font_lane_atlas;
static struct font_atlas *font_lane_get_atlas(void *data)
{
   (void)data;
   return font_lane_atlas;
}

int main(void)
{
   gl2_t    gl;
   uint8_t *out = (uint8_t*)malloc(W * H * 4);
   unsigned i, created;
   bool     up  = false;

   __rglgen_glFenceSync      = fake_fence_sync;
   __rglgen_glClientWaitSync = fake_client_wait_sync;
   __rglgen_glDeleteSync     = fake_delete_sync;
   __rglgen_glGenBuffers     = fake_gen_buffers;
   __rglgen_glDeleteBuffers  = fake_delete_buffers;
   __rglgen_glBindBuffer     = fake_bind_buffer;
   __rglgen_glBufferData     = fake_buffer_data;
   __rglgen_glMapBuffer      = fake_map_buffer;
   __rglgen_glUnmapBuffer    = fake_unmap_buffer;

   memset(&gl, 0, sizeof(gl));
   gl.vp.dims    = VIDEO_SCALE_PACK(W, H);
   gl.video_dims = VIDEO_SCALE_PACK(W, H);
   gl.flags      = GL2_FLAG_HAVE_SYNC | GL2_FLAG_PBO_READBACK_ENABLE
                 | GL2_FLAG_GPU_RECORDING;

   printf("ring with fences:\n");
   gl_record_start(&gl.record);
   CHECK(!read_next(&gl, out, false) && maps == 0,
         "empty ring: no frame, no map");

   /* Frame by frame, each asked for as it is shown */
   for (i = 0; i < RECORD_RING_FULL - 1; i++)
   {
      gl2_record_readback(&gl, false);
      if (read_next(&gl, out, false))
         fails++;
   }
   CHECK(syncs_created == RECORD_RING_FULL - 1,
         "one fence per issued readback");
   CHECK(maps == 0, "fences pending: no frame, no map");
   CHECK(gl.record.ring.behind == RECORD_RING_FULL - 1 && !syncs_deleted,
         "every frame kept for a later read");

   sync_signalled[1] = 1;
   gl2_record_readback(&gl, false);
   CHECK(read_next(&gl, out, false) && maps == 1,
         "fence signalled: the oldest frame mapped");
   CHECK(!sync_live[1] && syncs_deleted == 1,
         "read frame's fence deleted");
   CHECK(!gl.record.ring.reads[0], "read frame let go");

   /* As far behind as it may be: the next is waited for in the map */
   gl2_record_readback(&gl, false);
   CHECK(read_next(&gl, out, false) && maps == 2 && !sync_live[2],
         "a full ring waits for its oldest frame, and loses none");

   /* Shown and never asked for: the last counts, and no buffer that the
    * GPU has yet to fill is read into again */
   created = syncs_created;
   for (i = 0; i < 3; i++)
      gl2_record_readback(&gl, false);
   CHECK(syncs_created <= created + 3
         && gl.record.ring.behind == RECORD_RING_FULL,
         "of frames shown between two reads the last one counts");
   for (i = 1; i <= syncs_created; i++)
      sync_signalled[i] = 1;
   for (i = 0; i < RECORD_RING_FULL; i++)
      if (!read_next(&gl, out, false))
         fails++;
   CHECK(maps == 2 + RECORD_RING_FULL, "the rest is there, in turn");
   created = maps;
   CHECK(read_next(&gl, out, false) && maps == created + 1,
         "a read with no frame shown since: the last one again");

   gl2_record_readback(&gl, false);
   gl_record_free(&gl.record);
   CHECK(syncs_deleted == syncs_created, "teardown deletes every fence");

   printf("ring without sync objects:\n");
   gl.flags &= ~GL2_FLAG_HAVE_SYNC;
   created = syncs_created;
   maps    = 0;
   for (i = 0; i < 3; i++)
   {
      gl2_record_readback(&gl, false);
      if (read_next(&gl, out, false))
         fails++;
   }
   CHECK(syncs_created == created && maps == 0,
         "no fences issued, the frames given time");
   gl2_record_readback(&gl, false);
   CHECK(read_next(&gl, out, false) && maps == 1,
         "the first mapped once three more were shown");
   gl_record_free(&gl.record);
   for (i = 0; i < 4; i++)
      gl2_record_readback(&gl, false);
   CHECK(!gl2_poke_interface.record_read(&gl, out, true, &up) && maps == 1,
         "the wrapper's reader does not map the frame just drawn");
   gl_record_free(&gl.record);

   /* The recording reader the threaded wrapper calls, through the poke:
    * B,G,R,X rows as the PBO holds them, or BGR24, bottom row first
    * either way, as glReadPixels leaves them. */
   printf("recording reader:\n");
   {
      unsigned x, y, bad;
      bool bottom_up = false;
      for (y = 0; y < H; y++)
         for (x = 0; x < W; x++)
            pixels[y * W + x] = 0xff000000u | (0x5au << 16)
               | ((uint32_t)y << 8) | (uint32_t)x;
      gl.flags |= GL2_FLAG_HAVE_SYNC;
      gl.flags &= ~GL2_FLAG_PBO_READBACK_ENABLE;
      CHECK(gl2_poke_interface.record_read != NULL,
            "the poke carries the reader");
      CHECK(!gl2_poke_interface.record_read(&gl, out, true, &bottom_up)
            && (gl.flags & GL2_FLAG_PBO_READBACK_ENABLE),
            "first call starts the readbacks, no frame");

      /* Every fence signalled: the newest frame is read */
      gl2_record_readback(&gl, false);
      for (i = 1; i <= syncs_created; i++)
         sync_signalled[i] = 1;
      memset(out, 0, W * H * 4);
      CHECK(gl2_poke_interface.record_read(&gl, out, true, &bottom_up)
            && bottom_up, "BGRX frame read, bottom row first");
      for (bad = 0, y = 0; y < H; y++)
         for (x = 0; x < W; x++)
         {
            const uint8_t *p = out + ((size_t)y * W + x) * 4;
            if (p[0] != x || p[1] != y || p[2] != 0x5a)
               bad++;
         }
      CHECK(!bad, "BGRX rows are the PBO's, as read");

      /* Every fence signalled: the newest frame is read */
      gl2_record_readback(&gl, false);
      for (i = 1; i <= syncs_created; i++)
         sync_signalled[i] = 1;
      memset(out, 0, W * H * 4);
      bottom_up = false;
      CHECK(gl2_poke_interface.record_read(&gl, out, false, &bottom_up)
            && bottom_up, "BGR24 frame read, bottom row first");
      for (bad = 0, y = 0; y < H; y++)
         for (x = 0; x < W; x++)
         {
            const uint8_t *p = out + ((size_t)y * W + x) * 3;
            if (p[0] != x || p[1] != y || p[2] != 0x5a)
               bad++;
         }
      CHECK(!bad, "BGR24 rows are the PBO's, converted");
      CHECK(!gl2_poke_interface.record_read(&gl, out, false, &bottom_up),
            "nothing drawn since: no frame");
      gl_record_free(&gl.record);
   }

   printf("failed completion queries:\n");
   for (i = 0; i < 2; i++)
   {
      unsigned n, bad = 0, deleted, id;
      gl2_record_readback(&gl, false);
      id      = syncs_created;
      deleted = syncs_deleted;
      maps    = 0;
      forced_wait_result = GL_WAIT_FAILED;
      memset(out, 0xa5, W * H * 4);
      CHECK(!read_next(&gl, out, i != 0), "failed wait rejects recording frame");
      for (n = 0; n < W * H * 4; n++)
         if (out[n] != 0xa5)
            bad++;
      CHECK(!maps && !bad, "failed wait neither maps nor changes destination");
      CHECK(sync_live[id] && syncs_deleted == deleted
            && gl.record.ring.behind == 1,
            "failed wait retains frame and fence ownership");
      forced_wait_result = GL_CONDITION_SATISFIED;
      CHECK(read_next(&gl, out, i != 0) && maps == 1,
            "successful retry maps the retained frame");
      CHECK(syncs_deleted == deleted + 1 && !sync_live[id],
            "successful retry retires the fence once");
      forced_wait_result = 0;
      gl_record_free(&gl.record);
   }

   printf("viewport resized:\n");
   gl2_record_readback(&gl, false);
   for (i = 1; i <= syncs_created; i++)
      sync_signalled[i] = 1;
   maps          = 0;
   gl.vp.dims    = VIDEO_SCALE_PACK(W / 2, H / 2);
   CHECK(!read_next(&gl, out, true) && !maps,
         "a frame of the old size is not given");
   gl2_record_readback(&gl, false);
   for (i = 1; i <= syncs_created; i++)
      sync_signalled[i] = 1;
   CHECK(read_next(&gl, out, true) && maps == 1, "one of the new size is");
   gl.flags     &= ~GL2_FLAG_GPU_RECORDING;
   gl2_record_readback(&gl, false);
   CHECK(!(gl.flags & GL2_FLAG_PBO_READBACK_ENABLE),
         "recording stopped: the buffers go");
   gl.vp.dims    = VIDEO_SCALE_PACK(W, H);
   CHECK(syncs_deleted == syncs_created, "failure-query teardown retires every fence");
   CHECK(!gl11_finishes, "no glFinish anywhere on the readback path");

   /* The raster font's texture and a grown atlas */
   {
      static uint8_t atlas_buf[64 * 64];
      static struct font_atlas atlas;
      static font_renderer_driver_t renderer;
      gl2_raster_t font;
      memset(&font, 0, sizeof(font));
      memset(&renderer, 0, sizeof(renderer));
      memset(&atlas, 0, sizeof(atlas));
      renderer.get_atlas = font_lane_get_atlas;
      font_lane_atlas    = &atlas;
      atlas.buffer       = atlas_buf;
      atlas.width        = 32;
      atlas.height       = 32;
      font.gl            = &gl;
      font.font_driver   = &renderer;
      font.tex_dims      = VIDEO_SCALE_PACK(32, 32);
      /* it grows, and the texels for the new size cannot be had */
      atlas.width        = 64;
      atlas.height       = 64;
      atlas.dirty        = true;
      atlas.dirty_xy0    = 0;
      atlas.dirty_xy1    = VIDEO_SCALE_PACK(64, 64);
      fail_mallocs       = 1;
      gl2_raster_font_follow_atlas(&font);
      CHECK(font.tex_dims == VIDEO_SCALE_PACK(32, 32) && !font.respecify,
            "a refused allocation leaves the texture its size");
      /* the region goes in clamped to the texture, under ASan */
      CHECK(gl2_raster_font_upload_atlas(&font, atlas.dirty_xy0,
               atlas.dirty_xy1, false),
            "a region past the texture goes in clamped to it");
      /* the next time it can be had */
      gl2_raster_font_follow_atlas(&font);
      CHECK(font.tex_dims == VIDEO_SCALE_PACK(64, 64) && font.respecify
            && font.scratch_size >= 64 * 64 * 2,
            "the texture takes the new size, its scratch made");
      /* nothing more is allocated for the respecify or the regions */
      fail_mallocs = 1000;
      CHECK(gl2_raster_font_upload_atlas(&font, 0, 0, true),
            "the respecify sends the scratch made");
      CHECK(gl2_raster_font_upload_atlas(&font, VIDEO_SCALE_PACK(8, 8),
               VIDEO_SCALE_PACK(24, 20), false),
            "a region goes through the same scratch");
      fail_mallocs = 0;
      free(font.scratch);

#ifdef GL2_FONT_COVERAGE_TEXTURE
      /* One byte per texel, specified from the atlas itself. A partial
       * update starts at the exact atlas texel, even off an alignment
       * boundary. Neither needs a staging allocation. */
      font.scratch       = NULL;
      font.scratch_size  = 0;
      font.coverage_only = true;
      atlas.width        = 48;
      atlas.height       = 48;
      memset(atlas_buf, 127, sizeof(atlas_buf));
      gl11_allocate_texture = font_capture_alloc;
      CHECK(gl2_raster_font_upload_atlas(&font, 0, 0, true)
            && font_alloc_fmt == GL_R8
            && font_alloc_dims == VIDEO_SCALE_PACK(48, 48)
            && !font.scratch && !font.scratch_size,
            "single-channel storage straight from the atlas");
      gl11_allocate_texture = NULL;
      gl11_upload_texture = font_capture_upload;
      fail_mallocs = 1;
      CHECK(gl2_raster_font_upload_atlas(&font, VIDEO_SCALE_PACK(3, 5),
               VIDEO_SCALE_PACK(13, 9), false)
            && font_upload_src == atlas_buf + 5 * 48 + 3 && fail_mallocs == 1,
            "direct upload from an unaligned atlas region");
      fail_mallocs = 0;
      gl11_upload_texture = NULL;
      free(font.scratch);
#endif
   }

   free(out);
   if (fails)
   {
      printf("%d check(s) failed\n", fails);
      return 1;
   }
   printf("all checks passed\n");
   return 0;
}
