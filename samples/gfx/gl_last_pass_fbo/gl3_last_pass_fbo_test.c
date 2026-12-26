/* gfx/drivers/gl3.c's GLSL/Cg render chain against a scripted GL and
 * shader backend (gl_last_pass_fakes.h has the cases): the last pass
 * gets an FBO only when drawing it straight to the backbuffer would give
 * a different image, and a one-pass preset that needs no FBO is drawn
 * with none. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../gfx/drivers/gl3.c"
#include "gl_last_pass_fakes.h"

/* What the chain asks of the frontend; neither changes its FBOs. */
unsigned retroarch_get_rotation(void) { return 0; }
bool video_driver_is_hw_context(void) { return false; }

/* The FBO count. */
static int run_chain(void)
{
   static shader_backend_t backend;
   static gl3_t            gl;

   backend_init(&backend);
   memset(&gl, 0, sizeof(gl));
   gl.chain.shader            = &backend;
   gl.video_info.input_scale  = 1;
   gl.video_dims              = VIDEO_SCALE_PACK(1280, 960);

   if (!gl3_create_fbo_targets(&gl))
      return -2;
   return (int)gl.chain.num_fbo_passes;
}

static GLuint pack_binding;
static unsigned map_calls, unmap_calls, context_calls;
static bool map_fails, core_bound;
static GLboolean unmap_result;
static uint32_t readback_pixels[8];
static size_t pack_capacity[32];
static unsigned oversized_reads;
static GLenum sync_status[128];
static bool sync_live[128];
static unsigned sync_created, sync_deleted;
static bool sync_ready, fence_fails;

static GLsync APIENTRY readback_fence(GLenum condition, GLbitfield flags)
{
   unsigned id;
   (void)condition; (void)flags;
   if (fence_fails)
      return NULL;
   id = ++sync_created;
   if (id >= 128)
      abort();
   sync_live[id] = true;
   sync_status[id] = sync_ready ? GL_ALREADY_SIGNALED : GL_TIMEOUT_EXPIRED;
   return (GLsync)(uintptr_t)id;
}

static GLenum APIENTRY readback_wait(GLsync sync, GLbitfield flags, GLuint64 timeout)
{
   unsigned id = (unsigned)(uintptr_t)sync;
   if (flags || timeout || !sync_live[id])
      abort();
   return sync_status[id];
}

static void APIENTRY readback_delete_sync(GLsync sync)
{
   unsigned id = (unsigned)(uintptr_t)sync;
   if (!sync_live[id])
      abort();
   sync_live[id] = false;
   sync_deleted++;
}

static void APIENTRY readback_delete_buffers(GLsizei count, const GLuint *buffers)
{
   GLsizei i;
   for (i = 0; i < count; i++)
      if (buffers[i] < 32)
         pack_capacity[buffers[i]] = 0;
}

static void APIENTRY readback_gen_buffers(GLsizei count, GLuint *buffers)
{
   static GLuint next;
   GLsizei i;
   for (i = 0; i < count; i++)
      buffers[i] = 7 + (next++ % 25);
}

static void APIENTRY readback_buffer_data(GLenum target, GLsizeiptr size,
      const void *data, GLenum usage)
{
   (void)target; (void)data; (void)usage;
   if (pack_binding < 32)
      pack_capacity[pack_binding] = size;
}

static void readback_extent(GLsizei width, GLsizei height)
{
   if (pack_binding >= 32
         || (size_t)width * height * 4 > pack_capacity[pack_binding])
      oversized_reads++;
}

static void APIENTRY readback_bind(GLenum target, GLuint buffer)
{
   (void)target;
   pack_binding = buffer;
}

static void *APIENTRY readback_map(GLenum target, GLenum access)
{
   (void)target; (void)access;
   map_calls++;
   return map_fails ? NULL : readback_pixels;
}

static GLboolean APIENTRY readback_unmap(GLenum target)
{
   (void)target;
   unmap_calls++;
   return unmap_result;
}

static void readback_context(void *data, bool enable)
{
   (void)data;
   core_bound = enable;
   context_calls++;
}

static void run_readback_cases(void)
{
   gl3_t gl;
   gfx_ctx_driver_t context;
   uint8_t out[32], canary[32];
   unsigned bgrx, mains;
   memset(&context, 0, sizeof(context));
   context.bind_hw_render = readback_context;
   __rglgen_glBindBuffer = readback_bind;
   __rglgen_glMapBuffer = readback_map;
   __rglgen_glUnmapBuffer = readback_unmap;
   __rglgen_glFenceSync = readback_fence;
   __rglgen_glClientWaitSync = readback_wait;
   __rglgen_glDeleteSync = readback_delete_sync;
   __rglgen_glDeleteBuffers = readback_delete_buffers;
   __rglgen_glGenBuffers = readback_gen_buffers;
   __rglgen_glBufferData = readback_buffer_data;
   sync_ready = true;
   memset(readback_pixels, 0x37, sizeof(readback_pixels));
   memset(canary, 0xa5, sizeof(canary));
   for (bgrx = 0; bgrx < 2; bgrx++)
      for (mains = 0; mains < 2; mains++)
      {
         memset(&gl, 0, sizeof(gl));
         gl.ctx_driver = &context;
         gl.flags = GL3_FLAG_GPU_RECORDING | GL3_FLAG_USE_SHARED_CONTEXT;
         if (mains)
            gl.flags |= GL3_FLAG_HW_RING;
         gl.vp.dims = VIDEO_SCALE_PACK(4, 2);
         gl3_record_start(&gl);
         gl3_record_readback(&gl, false);
         map_fails = true;
         map_calls = unmap_calls = context_calls = 0;
         unmap_result = GL_TRUE;
         memcpy(out, canary, sizeof(out));
         CHECK(!gl3_read_viewport_internal(&gl, out, true, bgrx),
               "failed PBO map rejects the frame");
         CHECK(!memcmp(out, canary, sizeof(out)), "failed map preserves destination");
         CHECK(map_calls == 1 && unmap_calls == 0, "failed map is never unmapped");
         CHECK(pack_binding == 0, "failed map restores pack binding");
         CHECK(!gl.record.ring.behind, "failed map retires the slot");
         CHECK(context_calls == (mains ? 1 : 2) && core_bound == !mains,
               "failed map restores the correct context ownership");
         if (bgrx)
         {
            map_fails = false;
            gl3_record_readback(&gl, false);
            CHECK(gl3_read_viewport_internal(&gl, out, true, true),
                  "successful map delivers BGRX");
            CHECK(!memcmp(out, readback_pixels, sizeof(out)), "BGRX pixels preserved");
            CHECK(unmap_calls == 1 && pack_binding == 0, "successful map unmapped once");
            unmap_result = GL_FALSE;
            gl3_record_readback(&gl, false);
            CHECK(!gl3_read_viewport_internal(&gl, out, true, true),
                  "failed unmap rejects corrupted frame");
            CHECK(unmap_calls == 2 && pack_binding == 0, "failed unmap restores binding");
         }
         gl_record_free(&gl.record);
      }
}

static void run_fence_cases(void)
{
   gl3_t gl;
   uint8_t out[32], canary[32];
   unsigned i, created, deleted;
   bool up = false;
   memset(&gl, 0, sizeof(gl));
   gl.flags = GL3_FLAG_GPU_RECORDING;
   gl.vp.dims = VIDEO_SCALE_PACK(4, 2);
   gl3_record_start(&gl);
   sync_ready = false;
   map_fails = false;
   unmap_result = GL_TRUE;
   map_calls = 0;
   created = sync_created;
   deleted = sync_deleted;
   memset(out, 0xa5, sizeof(out));
   memcpy(canary, out, sizeof(out));
   for (i = 0; i < RECORD_RING_FULL - 1; i++)
   {
      gl3_record_readback(&gl, false);
      if (gl3_read_viewport_internal(&gl, out, true, true))
         fails++;
   }
   CHECK(sync_created == created + RECORD_RING_FULL - 1, "each frame fenced");
   CHECK(map_calls == 0 && !memcmp(out, canary, sizeof(out)), "pending frames never mapped");
   CHECK(gl.record.ring.behind == RECORD_RING_FULL - 1, "pending frames retained");
   sync_status[created + 1] = GL_CONDITION_SATISFIED;
   gl3_record_readback(&gl, false);
   CHECK(gl3_read_viewport_internal(&gl, out, true, true), "completed frame delivers pixels");
   CHECK(map_calls == 1 && !memcmp(out, readback_pixels, sizeof(out)), "completed pixels preserved");
   sync_status[created + 2] = GL_WAIT_FAILED;
   gl3_record_readback(&gl, false);
   CHECK(gl3_read_viewport_internal(&gl, out, true, true) && map_calls == 2,
         "a full ring waits for its oldest frame, and loses none");
   CHECK(sync_deleted == deleted + 2, "a read frame's fence is retired once");
   gl_record_free(&gl.record);
   CHECK(sync_deleted == sync_created, "teardown retires all remaining fences");
   gl_record_free(&gl.record);
   CHECK(sync_deleted == sync_created, "repeated teardown does not delete twice");
   /* The threaded wrapper's reader */
   gl3_record_readback(&gl, false);
   sync_status[sync_created] = GL_ALREADY_SIGNALED;
   gl3_record_read(&gl, out, true, &up);
   for (i = 0; i < 3; i++)
      gl3_record_readback(&gl, false);
   CHECK(!gl3_record_read(&gl, out, true, &up), "no frame there: none given");
   sync_status[sync_created] = GL_ALREADY_SIGNALED;
   CHECK(gl3_record_read(&gl, out, true, &up) && up && !gl.record.ring.behind,
         "the newest that is there, the older let go");
   gl_record_free(&gl.record);
   sync_ready = true;
   gl3_record_readback(&gl, false);
   gl.vp.dims = VIDEO_SCALE_PACK(2, 4);
   CHECK(!gl3_read_viewport_internal(&gl, out, true, true), "resized: no stale frame");
   gl3_record_readback(&gl, false);
   CHECK(gl3_read_viewport_internal(&gl, out, true, true), "resized: the new size is read");
   gl_record_free(&gl.record);
   fence_fails = true;
   map_calls = 0;
   for (i = 0; i < 3; i++)
   {
      gl3_record_readback(&gl, false);
      if (gl3_read_viewport_internal(&gl, out, true, true))
         fails++;
   }
   CHECK(!map_calls, "no fence to be had: the frames given time");
   gl3_record_readback(&gl, false);
   CHECK(gl3_read_viewport_internal(&gl, out, true, true), "and then read");
   fence_fails = false;
   gl.flags &= ~GL3_FLAG_GPU_RECORDING;
   gl3_record_readback(&gl, false);
   CHECK(!(gl.flags & GL3_FLAG_PBO_READBACK_ENABLE), "recording stopped: the buffers go");
   CHECK(sync_created == sync_deleted, "all recording fences retired");
}

static void run_resize_cases(void)
{
   gl3_t gl;
   memset(&gl, 0, sizeof(gl));
   gl.flags = GL3_FLAG_GPU_RECORDING;
   gl.vp.dims = VIDEO_SCALE_PACK(4, 2);
   sync_ready = false;
   gl11_read_pixels = readback_extent;
   gl3_record_start(&gl);
   gl3_record_readback(&gl, false);
   gl.vp.dims = VIDEO_SCALE_PACK(8, 4);
   gl3_record_readback(&gl, false);
   CHECK(!oversized_reads, "growth resizes PBO before issuing readback");
   gl.vp.dims = VIDEO_SCALE_PACK(2, 2);
   gl3_record_readback(&gl, false);
   CHECK(pack_capacity[gl.record.slot[gl.record.ring.newest].pbo] == 2 * 2 * 4
         && !oversized_reads, "shrink capacity matches extent");
   gl_record_free(&gl.record);
   gl11_read_pixels = NULL;
   CHECK(sync_created == sync_deleted, "resize teardown retires every recording fence");
}

static void viewer_uploaded(gl_media_shader_t *state)
{
   gl3_t *gl = (gl3_t*)calloc(1, sizeof(*gl));
   struct texture_image image;
   memset(&image, 0, sizeof(image));
   image.width = 320;
   image.height = 240;
   gl->media_legacy_shader = state;
   CHECK(gl3_update_texture_internal(gl, 999, &image) == VIDEO_TEXTURE_UPDATE_DONE,
         "managed source updated in place");
   CHECK(gl->media_last_texture == 999, "uploaded source is managed");
   free(gl);
}

static void viewer_unloaded(gl_media_shader_t *state)
{
   gl3_t *gl = (gl3_t*)calloc(1, sizeof(*gl));
   gl->media_legacy_shader = state;
   gl->media_last_texture = 999;
   gl3_unload_texture(gl, false, 999);
   CHECK(!gl->media_last_texture, "deleted names cannot remain managed");
   free(gl);
}

#define VIEWER_DRAW gl3_media_shader_draw
#define VIEWER_PRESERVE gl3_media_shader_preserve
#define VIEWER_FREE gl3_media_shader_free
#include "viewer_cases.h"

/* Full driver integration: public handle resolution, accepted updates,
 * shader input selection and both levels of producer/history cleanup. */
static unsigned pool_width[1024],pool_height[1024],pool_deleted[1024];
static gl3_t *pool_driver;
static bool pool_fail;
static void pool_info(GLuint image,GLint level,GLenum name,GLint *out)
{
   CHECK(image<1024,"pool name remains bounded");
   *out=level?0:name==GL_TEXTURE_WIDTH?(GLint)pool_width[image]:name==GL_TEXTURE_HEIGHT?(GLint)pool_height[image]:GL_RGBA8;
}
static void pool_allocate(GLuint image,GLint format,GLsizei w,GLsizei h)
{(void)format;CHECK(image<1024,"new pool storage is bounded");pool_width[image]=pool_fail?0:w;pool_height[image]=pool_fail?0:h;}
static void pool_upload(GLuint image,const void *pixels)
{CHECK(image<1024 && pixels,"driver uploads once into the selected version");viewer_pixels[image]=*(const unsigned*)pixels;}
static void pool_delete(GLuint image)
{CHECK(image<1024 && !pool_deleted[image],"native texture deleted once");pool_deleted[image]++;}
static void pool_params(void *params,void *data)
{
   video_shader_ctx_params_t *p=(video_shader_ctx_params_t*)params;
   const struct video_tex_info *original=(const struct video_tex_info*)p->info;
   (void)data;CHECK(original->tex==gl_media_pool_resolve(pool_driver->media_pool,999),"shader receives resolved storage, not stale public storage");
}
static void run_pool_cases(void)
{
   gl3_t *gl=(gl3_t*)calloc(1,sizeof(*gl));shader_backend_t backend;
   struct texture_image image;unsigned frame,j,names=0,before;
   GLuint versions[GFX_MAX_FRAME_HISTORY+2];unsigned count;
   gl_fakes_install();backend_init(&backend);gl11_next_name=1;
   memset(pool_width,0,sizeof(pool_width));memset(pool_height,0,sizeof(pool_height));memset(pool_deleted,0,sizeof(pool_deleted));
   __rglgen_glActiveTexture=viewer_active_texture;__rglgen_glBindBuffer=viewer_lease_bind_buffer;
   gl11_texture_info=pool_info;gl11_allocate_texture=pool_allocate;gl11_upload_texture=pool_upload;gl11_delete_texture=pool_delete;
   gl11_copy_texture=viewer_lease_copy;viewer_raw_copies=0;viewer_pixel_state=NULL;
   backend.use=viewer_use;backend.set_params=pool_params;backend.set_coords=viewer_coords;backend.set_mvp=viewer_mvp;
   backend.get_prev_textures=viewer_history;backend.set_media_colour=viewer_colour;
   viewer_history_slots=2;num_passes=1;feedback_pass=-1;memset(scales,0,sizeof(scales));
   gl->chain.active=true;gl->chain.shader=&backend;gl->chain.shader_data=&backend;
   gl->media_shader_enabled=true;gl->media_last_texture=999;pool_driver=gl;
   pool_width[999]=320;pool_height[999]=240;viewer_pixels[999]=42;
   memset(&image,0,sizeof(image));image.width=320;image.height=240;
   for(j=0;j<3;j++)CHECK(gfx_display_gl3_media_shader_draw(gl,999,VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(800,600),0,VIDEO_SCALE_PACK(800,600)),"public source rendered");
   for(frame=1;frame<=32;frame++)
   {
      GLuint readers[2];unsigned values[2];
      for(j=0;j<2;j++){readers[j]=gl->media_legacy_shader->history[gl->media_legacy_shader->history_order[j]].source->texture;values[j]=viewer_pixels[readers[j]];}
      image.pixels=&frame;before=gl11_draws;
      if(frame==1)
      {
         pool_fail=true;
         CHECK(gl3_update_texture_internal(gl,999,&image)==VIDEO_TEXTURE_UPDATE_DROPPED,"allocation failure drops without changing the public source");
         CHECK(gl_media_pool_resolve(gl->media_pool,999)==999 && viewer_pixels[999]==42,"dropped update preserves current pixels");
         pool_fail=false;
      }
      CHECK(gl3_update_texture_internal(gl,999,&image)==VIDEO_TEXTURE_UPDATE_DONE,"pooled driver update accepted");
      CHECK(!viewer_raw_copies && gl11_draws==before,"update adds no preservation copy or draw");
      for(j=0;j<2;j++)CHECK(viewer_pixels[readers[j]]==values[j],"native history readers remain immutable");
      CHECK(viewer_pixels[gl_media_pool_resolve(gl->media_pool,999)]==frame,"stable public handle resolves the new pixels");
      CHECK(gfx_display_gl3_media_shader_draw(gl,999,VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(800,600),0,VIDEO_SCALE_PACK(800,600)),"resolved public source rendered");
      if(frame==8)names=gl->media_pool->count;
      if(frame>8)CHECK(gl->media_pool->count==names,"warm pool needs no new storage");
   }
   count=gl->media_pool->count;for(j=0;j<count;j++)versions[j]=gl->media_pool->versions[j];
   gl3_unload_texture(gl,false,999);CHECK(!gl->media_pool,"unload removes public alias registry");
   gl3_media_shader_free(&gl->media_legacy_shader);
   for(j=0;j<count;j++)CHECK(pool_deleted[versions[j]]==1,"every retired pool version deleted exactly once");
   free(gl);pool_driver=NULL;
   gl11_texture_info=NULL;gl11_allocate_texture=NULL;gl11_upload_texture=NULL;gl11_delete_texture=NULL;gl11_copy_texture=NULL;
}

/* A context driver that cannot set its video mode, and lets its data go
 * then, as the X11, DRM, Wayland and EGL ones do */
extern const gfx_ctx_driver_t *stub_ctx_driver;
extern void *stub_ctx_data;
static unsigned failed_modes, late_binds;
static bool context_gone;

static bool failing_mode(void *data, unsigned dims, bool fullscreen)
{
   (void)dims; (void)fullscreen;
   free(data);
   context_gone = true;
   failed_modes++;
   return false;
}

static void failing_bind(void *data, bool enable)
{
   (void)data; (void)enable;
   if (context_gone)
      late_binds++;
}

static gfx_ctx_proc_t failing_proc(const char *name)
{
   (void)name;
   return NULL;
}

static void run_failed_mode_cases(void)
{
   video_info_t video;
   gfx_ctx_driver_t context;
   struct retro_hw_render_callback *hwr = video_driver_get_hw_context();
   enum retro_hw_context_type type      = hwr->context_type;

   memset(&video, 0, sizeof(video));
   memset(&context, 0, sizeof(context));
   context.ident            = "failing";
   context.has_windowed     = true;
   context.set_video_mode   = failing_mode;
   context.bind_hw_render   = failing_bind;
   context.get_proc_address = failing_proc;
   stub_ctx_driver          = &context;

   stub_ctx_data            = malloc(16);
   CHECK(!gl3_init(&video) && failed_modes == 1,
         "no video mode, no driver");
   context_gone             = false;
   hwr->context_type        = RETRO_HW_CONTEXT_OPENGL_CORE;
   stub_ctx_data            = malloc(16);
   CHECK(!gl3_init(&video) && failed_modes == 2,
         "nor one for a hardware core");
   CHECK(!late_binds, "a context that let its data go is asked for nothing");

   stub_ctx_driver          = NULL;
   stub_ctx_data            = NULL;
   CHECK(!gl3_init(&video), "no context, no driver");
   hwr->context_type        = type;
}

int main(void)
{
   int result = viewer_cases() || viewer_borrow_cases();
   run_pool_cases();
   result |= run_cases(run_chain, 0);
   run_readback_cases();
   run_fence_cases();
   run_resize_cases();
   run_failed_mode_cases();
   return result || fails;
}
