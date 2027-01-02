/* gfx/drivers/rsx_gfx.c's RSX allocations, on the host.
 *
 * The driver is compiled in whole (its functions are static) against
 * the tree's PSL1GHT stand-ins in tools/platform_stubs/ps3, and the
 * RSX calls it makes are defined here: rsxMemalign() hands out host
 * memory and can be made to fail on its Nth call, so every allocation
 * the driver makes is failed in turn.
 *
 *  - texture_grow: a texture's buffer is kept from load to load; a
 *    frame bigger than it (a wider pitch, 16 to 32 bits, a taller
 *    frame) gets a new one, the RSX waited for first, and a smaller
 *    one reuses it.
 *  - texture_fail: rsx_load_texture_internal() with no RSX memory
 *    gives no texture.
 *  - frame_fail: a core frame whose texture gets no RSX memory is
 *    not drawn.
 *  - init_sweep: rsx_init() with each of its allocations failed in
 *    turn gives a driver with everything it draws with, or none -
 *    and then leaves only the display and depth buffers it gave the
 *    RSX.
 *  - font_sweep: rsx_font_init() likewise gives a font with its
 *    vertices and texture, or none.
 *  - overlay_sweep: rsx_overlay_load() likewise loads whole images
 *    or nothing.
 *  - menu_vertices, font_vertices, menu_frame_vertices, font_queue:
 *    vertices land where the RSX is pointed at, inside their buffer,
 *    and vertices queued for the RSX are not written over by the next
 *    draw, message or frame.
 *  - font_batches: large batches split into draws, independent font
 *    cursors and GPU fences.
 *  - native_menu_frame, menu_dupe_frame: a menu with no new core
 *    frame is presented, over the last core frame if there is one.
 *  - flip_latency: two swapchain images keep the core behind the
 *    flip, three let it run into the pending one.
 *  - dupe_keeps_image: a dupe redraws the last frame that loaded,
 *    and with none presents nothing.
 *
 * Plain C and the C library only, so it builds and runs the same with
 * mingw on Windows. */

#include <stdlib.h>
#include <malloc.h>

/* The driver's I/O buffer: alignment means nothing to the host, and
 * not every C library has memalign() */
#define memalign(alignment, size) malloc(size)

#include "../../../gfx/drivers/rsx_gfx.c"

/* ---- RSX memory --------------------------------------------------- */

#define FAKE_RSX_MAX_ALLOCS 256

static struct
{
   void *ptr;
   u32   size;
} rsx_allocs[FAKE_RSX_MAX_ALLOCS];
static unsigned rsx_alloc_calls;   /* rsxMemalign calls so far */
static unsigned rsx_fail_at;       /* the call to fail, 1-based; 0 none */
static unsigned rsx_finish_calls;
static unsigned rsx_depth_test_calls;
static u32 rsx_depth_test_enable;

static unsigned rsx_live(void)
{
   unsigned i, n = 0;
   for (i = 0; i < FAKE_RSX_MAX_ALLOCS; i++)
      if (rsx_allocs[i].ptr)
         n++;
   return n;
}

static void rsx_release_all(void)
{
   unsigned i;
   for (i = 0; i < FAKE_RSX_MAX_ALLOCS; i++)
   {
      free(rsx_allocs[i].ptr);
      rsx_allocs[i].ptr = NULL;
   }
}

void *rsxMemalign(u32 alignment, u32 size)
{
   unsigned i;
   void *p = NULL;
   if (++rsx_alloc_calls == rsx_fail_at)
      return NULL;
   if (!(p = malloc(size ? size : 1)))
      return NULL;
   for (i = 0; i < FAKE_RSX_MAX_ALLOCS; i++)
      if (!rsx_allocs[i].ptr)
      {
         rsx_allocs[i].ptr  = p;
         rsx_allocs[i].size = size;
         return p;
      }
   fprintf(stderr, "FAIL: more than %d RSX allocations live\n",
         FAKE_RSX_MAX_ALLOCS);
   exit(1);
}

void rsxFree(void *ptr)
{
   unsigned i;
   for (i = 0; i < FAKE_RSX_MAX_ALLOCS; i++)
      if (rsx_allocs[i].ptr && rsx_allocs[i].ptr == ptr)
      {
         free(ptr);
         rsx_allocs[i].ptr = NULL;
         return;
      }
   fprintf(stderr, "FAIL: rsxFree of %p, not RSX memory\n", ptr);
   exit(1);
}

s32 rsxAddressToOffset(const void *ptr, u32 *offset)
{
   unsigned i;
   for (i = 0; i < FAKE_RSX_MAX_ALLOCS; i++)
   {
      const u8 *base = (const u8*)rsx_allocs[i].ptr;
      if (     base
            && (const u8*)ptr >= base
            && (const u8*)ptr <  base + rsx_allocs[i].size)
      {
         *offset = ((i + 1) << 20) + (u32)((const u8*)ptr - base);
         return 0;
      }
   }
   /* PSL1GHT reports nothing either: it hands back a bogus offset */
   fprintf(stderr, "FAIL: rsxAddressToOffset of %p, not RSX memory\n", ptr);
   exit(1);
}

/* ---- the rest of PSL1GHT ------------------------------------------ */

static gcmContextData fake_context;
static void *fake_host_addr;
static u32 fake_labels[256];
static bool fake_defer_backend;
static u8  fake_ucode[64];
static rsxProgramConst  fake_const;
static rsxProgramAttrib fake_attrib;

const u8 modern_opaque_vpo[16], modern_opaque_fpo[16];
const u8 modern_alpha_blend_vpo[16], modern_alpha_blend_fpo[16];

s32 rsxInit(gcmContextData **context, u32 cmdSize, u32 ioSize,
      const void *ioAddress)
{
   fake_host_addr = (void*)ioAddress;
   *context       = &fake_context;
   return 0;
}

void rsxFinish(gcmContextData *context, u32 ref_value) { rsx_finish_calls++; }
void rsxSetWaitForIdle(gcmContextData *context) { }
void rsxSetWriteBackendLabel(gcmContextData *context, u8 index, u32 value)
{ if (!fake_defer_backend) fake_labels[index] = value; }
u32 *gcmGetLabelAddress(const u8 index) { return &fake_labels[index]; }
static unsigned rsx_flip_waits;
static retro_time_t fake_time;
static retro_time_t fake_flip_period;
static retro_time_t fake_flip_due;
static retro_time_t fake_gpu_time;
static unsigned fake_flip_overlap;
static unsigned fake_clear_hazards;
static unsigned fake_time_reads;
static retro_time_t fake_last_flip_due;
/* The flip status as GCM keeps it: 1 from a reset until the flip
 * queued after it has been shown, 0 from then on */
static u32 fake_flip_status;
static bool fake_flip_queued;
static unsigned fake_flip_hangs;
static void (*fake_flip_handler)(const u32 head);
/* Flips queued and not yet shown: the handler hears of each */
static unsigned fake_flips_unshown;
/* A wait for the flip: a pending flip is shown at its due time, and
 * the flip handler told; a reset with no flip behind it would wait
 * forever */
static void fake_show_flip(void)
{
   rsx_flip_waits++;
   if (fake_flip_status)
   {
      if (!fake_flip_queued)
         fake_flip_hangs++;
      else if (fake_flip_period && fake_time < fake_flip_due)
         fake_time = fake_flip_due;
      fake_flip_status = 0;
      fake_flip_due    = 0;
   }
   for (; fake_flips_unshown; fake_flips_unshown--)
      if (fake_flip_handler)
         fake_flip_handler(0);
}
u32 gcmGetFlipStatus(void)
{
   fake_show_flip();
   return 0;
}
void gcmSetFlipHandler(void (*handler)(const u32 head))
{
   fake_flip_handler = handler;
}
/* rsx_wait_flip parks on the flip handler's eventcount: one thread
 * here, so its wait is the RSX showing the flip */
bool retro_eventcount_init(retro_eventcount_t *ec) { (void)ec; return true; }
void retro_eventcount_free(retro_eventcount_t *ec) { (void)ec; }
void retro_eventcount_notify(retro_eventcount_t *ec) { (void)ec; }
int  retro_eventcount_prepare_wait(retro_eventcount_t *ec) { (void)ec; return 0; }
void retro_eventcount_cancel_wait(retro_eventcount_t *ec) { (void)ec; }
bool retro_eventcount_commit_wait_timeout(retro_eventcount_t *ec, int key,
      int64_t timeout_us)
{
   (void)ec; (void)key; (void)timeout_us;
   fake_show_flip();
   return true;
}
/* No threaded wrapper here: a texture is always released on the thread
 * that draws */
bool video_thread_is_video_thread(void) { return true; }
void frontend_ps3_sysutil_pump(void) { }
void gcmResetFlipStatus(void)
{
   fake_flip_status = 1;
   fake_flip_queued = false;
}
s32  gcmSetDisplayBuffer(const u8 bufferId, const u32 offset,
      const u32 pitch, const u32 width, const u32 height) { return 0; }
static unsigned rsx_flip_calls;
retro_time_t cpu_features_get_time_usec(void)
{
   fake_time_reads++;
   return fake_time;
}
s32  gcmSetFlip(gcmContextData *context, const u8 bufferId)
{
   rsx_flip_calls++;
   fake_flip_queued = true;
   fake_flips_unshown++;
   if (fake_flip_period)
   {
      if (fake_flip_due > fake_time)
         fake_flip_overlap++;
      if (fake_gpu_time < fake_time)
         fake_gpu_time = fake_time;
      fake_flip_due = (fake_gpu_time / fake_flip_period + 1) * fake_flip_period;
      fake_last_flip_due = fake_flip_due;
   }
   return 0;
}

/* A flip queued one period out, as a test's first frame finds it */
static void fake_flip_pending(void)
{
   fake_flip_status = 1;
   fake_flip_queued = true;
   fake_flip_due    = fake_time + fake_flip_period;
   fake_flips_unshown++;
#ifdef HAVE_THREADS
   rsx_flips_asked++;
#endif
}
void gcmSetFlipMode(const u32 mode) { }
void gcmSetWaitFlip(gcmContextData *context)
{
   if (fake_flip_period)
   {
      if (fake_gpu_time < fake_time)
         fake_gpu_time = fake_time;
      if (fake_gpu_time < fake_flip_due)
         fake_gpu_time = fake_flip_due;
   }
}

void rsxVertexProgramGetUCode(const rsxVertexProgram *vp, void **ucode,
      u32 *size) { *ucode = fake_ucode; *size = sizeof(fake_ucode); }
void rsxFragmentProgramGetUCode(const rsxFragmentProgram *fp,
      void **ucode, u32 *size) { *ucode = fake_ucode; *size = sizeof(fake_ucode); }
rsxProgramConst *rsxVertexProgramGetConst(const rsxVertexProgram *vp,
      const char *name) { return &fake_const; }
rsxProgramAttrib *rsxVertexProgramGetAttrib(const rsxVertexProgram *vp,
      const char *name) { return &fake_attrib; }
rsxProgramConst *rsxFragmentProgramGetConst(const rsxFragmentProgram *fp,
      const char *name) { return &fake_const; }
rsxProgramAttrib *rsxFragmentProgramGetAttrib(const rsxFragmentProgram *fp,
      const char *name) { return &fake_attrib; }

static unsigned vertex_stride;

void rsxBindVertexArrayAttrib(gcmContextData *c, u8 attr, u16 frequency,
      u32 offset, u8 stride, u8 elems, u8 dtype, u8 location)
{
   vertex_stride = stride;
}
void rsxClearSurface(gcmContextData *c, u32 clear_mask)
{
   if (fake_flip_period && fake_gpu_time < fake_flip_due)
      fake_clear_hazards++;
}
static unsigned rsx_draw_calls;
#define FAKE_DRAW_OSD UINT32_MAX
#define FAKE_DRAW_WIDGET (UINT32_MAX - 1)
static u32 fake_bound_texture;
static u32 fake_draw_trace[16];
static unsigned fake_draw_count;
static bool fake_trace_draws;

static void fake_record_draw(u32 source)
{
   if (fake_trace_draws && fake_draw_count < ARRAY_SIZE(fake_draw_trace))
      fake_draw_trace[fake_draw_count++] = source;
}
static unsigned rsx_vertex_invalidations;
void rsxInvalidateVertexCache(gcmContextData *context)
{ rsx_vertex_invalidations++; }
void rsxDrawVertexArray(gcmContextData *c, u32 type, u32 start, u32 count)
{ rsx_draw_calls++; fake_record_draw(fake_bound_texture); }
void rsxFlushBuffer(gcmContextData *c) { }
void rsxInvalidateTextureCache(gcmContextData *c, u32 type) { }
void rsxLoadFragmentProgramLocation(gcmContextData *c,
      const rsxFragmentProgram *program, u32 offset, u32 location) { }
void rsxLoadTexture(gcmContextData *c, u8 index, const gcmTexture *t)
{ fake_bound_texture = t->offset; }
void rsxLoadVertexProgram(gcmContextData *c,
      const rsxVertexProgram *program, const void *ucode) { }
void rsxSetAlphaFunc(gcmContextData *c, u32 alphaFunc, u32 ref) { }
void rsxSetAlphaTestEnable(gcmContextData *c, u32 enable) { }
void rsxSetBlendEnable(gcmContextData *c, u32 enable) { }
void rsxSetBlendEnableMrt(gcmContextData *c, u32 mrt1, u32 mrt2,
      u32 mrt3) { }
void rsxSetBlendEquation(gcmContextData *c, u16 color, u16 alpha) { }
void rsxSetBlendFunc(gcmContextData *c, u16 sfcolor, u16 dfcolor,
      u16 sfalpha, u16 dfalpha) { }
void rsxSetClearColor(gcmContextData *c, u32 color) { }
void rsxSetClearDepthStencil(gcmContextData *c, u32 value) { }
void rsxSetColorMask(gcmContextData *c, u32 mask) { }
void rsxSetColorMaskMrt(gcmContextData *c, u32 mask) { }
void rsxSetDepthFunc(gcmContextData *c, u32 func) { }
void rsxSetDepthTestEnable(gcmContextData *c, u32 enable)
{
   rsx_depth_test_calls++;
   rsx_depth_test_enable = enable;
}
void rsxSetDepthWriteEnable(gcmContextData *c, u32 enable) { }
void rsxSetStencilTestEnable(gcmContextData *c, u32 enable) { }
void rsxSetLogicOpEnable(gcmContextData *c, u32 enable) { }
void rsxSetCullFaceEnable(gcmContextData *c, u32 enable) { }
void rsxSetPolygonOffsetFillEnable(gcmContextData *c, u32 enable) { }
void rsxSetShadeModel(gcmContextData *c, u32 mode) { }
void rsxSetScissor(gcmContextData *c, u16 x, u16 y, u16 w, u16 h) { }
void rsxSetSurface(gcmContextData *c, const gcmSurface *surface) { }
void rsxSetUserClipPlaneControl(gcmContextData *c, u32 plane0,
      u32 plane1, u32 plane2, u32 plane3, u32 plane4, u32 plane5) { }
void rsxSetVertexProgramParameter(gcmContextData *c,
      const rsxVertexProgram *program, const rsxProgramConst *param,
      const f32 *value) { }
void rsxSetViewport(gcmContextData *c, u16 x, u16 y, u16 width,
      u16 height, f32 min, f32 max, const f32 scale[4],
      const f32 offset[4]) { }
void rsxSetViewportClip(gcmContextData *c, u8 sel, u16 width,
      u16 height) { }
void rsxSetWaitLabel(gcmContextData *c, u8 index, u32 value) { }
void rsxSetZMinMaxControl(gcmContextData *c, u8 cullNearFar,
      u8 zClampEnable, u8 cullIgnoreW) { }
void rsxTextureControl(gcmContextData *c, u8 index, u32 enable,
      u16 minlod, u16 maxlod, u8 maxaniso) { }
void rsxTextureFilter(gcmContextData *c, u8 index, u16 bias, u8 min,
      u8 mag, u8 conv) { }
void rsxTextureWrapMode(gcmContextData *c, u8 index, u8 wraps,
      u8 wrapt, u8 wrapr, u8 unsignedRemap, u8 zfunc, u8 gamma) { }

int32_t videoGetState(int32_t videoOut, int32_t deviceIndex,
      videoState *state)
{
   memset(state, 0, sizeof(*state));
   state->displayMode.resolution = VIDEO_RESOLUTION_480;
   return 0;
}
int32_t videoGetResolution(int32_t resolutionId, videoResolution *res)
{
   res->width  = 64;
   res->height = 48;
   return 0;
}
int32_t videoConfigure(int32_t videoOut, videoConfiguration *config,
      void *option, int32_t blocking) { return 0; }
unsigned ps3_display_server_resolution(unsigned system_id)
{ return system_id; }

/* ---- the rest of RetroArch ---------------------------------------- */

static settings_t fake_settings;
static struct retro_hw_render_callback fake_hwr;
static gfx_ctx_driver_t fake_ctx_driver;
static struct font_atlas fake_atlas;
static uint8_t fake_atlas_buffer[32 * 16];

void RARCH_ERR(const char *fmt, ...) { }
settings_t *config_get_ptr(void) { return &fake_settings; }
uint32_t runloop_get_flags(void) { return 0; }
struct retro_hw_render_callback *video_driver_get_hw_context(void)
{ return &fake_hwr; }
const gfx_ctx_driver_t *video_context_driver_init_first(
      void *data, const char *ident,
      enum gfx_ctx_api api, unsigned major, unsigned minor,
      bool hw_render_ctx, void **ctx_data) { return &fake_ctx_driver; }
bool video_context_driver_set(const gfx_ctx_driver_t *data) { return true; }
void video_driver_set_output_dims(unsigned dims) { }
bool video_driver_thread_wrapper_active(void) { return false; }
void video_driver_update_viewport(struct video_viewport* vp,
      bool force_full, bool keep_aspect, bool y_down) { }
void input_driver_video_window(enum input_window_kind window,
      void *window_data) { }
void menu_driver_frame(bool menu_is_alive, video_frame_info_t *video_info) { }
static bool fake_widgets_visible = true;
static unsigned fake_widget_calls;
static bool fake_widget_restored;
bool gfx_widgets_visible(void *data)
{
   video_frame_info_t *info = (video_frame_info_t*)data;
   return info->widgets_active && fake_widgets_visible
      && !info->notifications_hidden && !info->msg_queue_delay;
}
void gfx_widgets_frame(void *data)
{
   fake_widget_calls++;
   if (gfx_widgets_visible(data))
   {
      fake_widget_restored = rsx_depth_test_enable == GCM_FALSE;
      fake_record_draw(FAKE_DRAW_WIDGET);
   }
}
int32_t sysUtilCheckCallback(void) { return 0; }
uintptr_t video_thread_texture_handle(void *data,
      custom_command_method_t func) { return func(data); }
bool video_coord_array_append(video_coord_array_t *ca,
      const video_coords_t *coords, unsigned count) { return true; }
uint32_t utf8_walk(const char **string) { return *(*string)++; }
void font_driver_render_msg(void *data, const char *msg, size_t msg_len,
      const struct font_params *params, void *font_data)
{ if (msg && msg_len) fake_record_draw(FAKE_DRAW_OSD); }
/* Red of the next message drawn, to tell draws apart */
static float fake_msg_red;
void font_driver_resolve_params(const struct font_params *params,
      font_params_resolved_t *out)
{
   memset(out, 0, sizeof(*out));
   out->color[0] = fake_msg_red;
}
int font_renderer_get_message_width(
      const font_renderer_driver_t *renderer, void *renderer_data,
      const char *msg, size_t msg_len, float scale) { return 0; }

static struct font_atlas *fake_get_atlas(void *data) { return &fake_atlas; }
/* The font driver's font_atlas_place() and the release a renderer's
 * free makes: the atlas moved into the consumer's storage, and handed
 * back to it when the font goes. The fake's own buffer is static. */
bool font_atlas_place(struct font_atlas *atlas,
      void *(*storage)(void *user, size_t size),
      void (*storage_free)(void *user, void *buffer), void *user)
{
   size_t   size = (size_t)atlas->width * atlas->height;
   uint8_t *buf;
   if (!storage || !(buf = (uint8_t*)storage(user, size)))
      return false;
   memcpy(buf, atlas->buffer, size);
   atlas->buffer       = buf;
   atlas->storage      = storage;
   atlas->storage_free = storage_free;
   atlas->storage_user = user;
   return true;
}
static void fake_font_free(void *data)
{
   struct font_atlas *atlas = (struct font_atlas*)data;
   if (atlas->storage_free && atlas->buffer != fake_atlas_buffer)
      atlas->storage_free(atlas->storage_user, atlas->buffer);
   atlas->buffer       = fake_atlas_buffer;
   atlas->storage      = NULL;
   atlas->storage_free = NULL;
   atlas->storage_user = NULL;
}
static struct font_glyph fake_glyph;
static const struct font_glyph *fake_get_glyph(void *data, uint32_t code)
{ return &fake_glyph; }
static struct font_line_metrics fake_metrics;
static void fake_get_line_metrics(void *data,
      struct font_line_metrics **metrics) { *metrics = &fake_metrics; }
static font_renderer_driver_t fake_font_renderer;

int font_renderer_create_with_preload(const font_renderer_driver_t **drv,
      void **handle, const char *font_path, unsigned font_size,
      enum font_atlas_format fmt, bool preload_ascii)
{
   if (preload_ascii)
      return 0;
   fake_font_renderer.get_atlas = fake_get_atlas;
   fake_font_renderer.free      = fake_font_free;
   fake_font_renderer.get_glyph = fake_get_glyph;
   fake_font_renderer.get_line_metrics = fake_get_line_metrics;
   fake_atlas.buffer            = fake_atlas_buffer;
   fake_atlas.width             = 32;
   fake_atlas.height            = 16;
   *drv                         = &fake_font_renderer;
   *handle                      = &fake_atlas;
   return 1;
}

/* ---- the tests ---------------------------------------------------- */

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { \
   fprintf(stderr, "FAIL: " __VA_ARGS__); \
   fprintf(stderr, "\n"); failures++; } } while (0)

static video_info_t fake_video_info(void)
{
   video_info_t video;
   memset(&video, 0, sizeof(video));
   return video;
}

/* The frame as video_driver_frame hands it over: widget visibility
 * answered before the driver draws */
static bool frame_out(rsx_t *rsx, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   info->widgets_visible = info->widgets_active && gfx_widgets_visible(info);
   return rsx_frame(rsx, frame, dims, frame_count, pitch, msg, info);
}

/* A driver to draw with, its allocations then forgotten so each test
 * counts only its own */
static rsx_t *driver_up(void)
{
   video_info_t video = fake_video_info();
   rsx_t *rsx;
   fake_widgets_visible = true;
   rsx_fail_at        = 0;
   rsx                = (rsx_t*)rsx_init(&video);
   if (!rsx)
   {
      fprintf(stderr, "FAIL: rsx_init with all memory available\n");
      exit(1);
   }
   return rsx;
}

static void driver_down(rsx_t *rsx)
{
   free(rsx->white_texture);
   free(rsx);
   rsx_release_all();
   /* Released above with the rest: nothing is left to retire */
   rsx_retired_memory_head   = rsx_retired_memory_tail;
   rsx_retired_memory_queued = false;
}

static void test_texture_grow(void)
{
   static u8 frame16[16 * 4 * 2], frame32[16 * 4 * 4], tall[16 * 8 * 4];
   rsx_t *rsx = driver_up();
   rsx_texture_t tex;
   unsigned i, finishes, retired;

   for (i = 0; i < sizeof(frame16); i++) frame16[i] = (u8)i;
   for (i = 0; i < sizeof(frame32); i++) frame32[i] = (u8)(i * 3);
   for (i = 0; i < sizeof(tall);    i++) tall[i]    = (u8)(i * 7);

   /* Sized, as the driver sizes its frame textures, for a screen
    * height: 4 rows here */
   memset(&tex, 0, sizeof(tex));
   tex.width  = 16;
   tex.height = 4;

   rsx_load_texture_data(rsx, &tex, frame16, 16, 4, 16 * 2,
         false, false, TEXTURE_FILTER_NEAREST);
   CHECK(tex.data && !memcmp(tex.data, frame16, sizeof(frame16)),
         "texture_grow: a 16-bit frame loads");

   /* 16 to 32 bits: twice the pitch */
   finishes = rsx_finish_calls;
   retired  = rsx_retired_memory_tail;
   rsx_load_texture_data(rsx, &tex, frame32, 16, 4, 16 * 4,
         true, false, TEXTURE_FILTER_NEAREST);
   CHECK(tex.data && !memcmp(tex.data, frame32, sizeof(frame32)),
         "texture_grow: a 32-bit frame loads into the same texture");
   CHECK(rsx_finish_calls == finishes
         && rsx_retired_memory_tail == retired + 1,
         "texture_grow: the old buffer is retired, not waited for");

   /* Taller than the screen */
   rsx_load_texture_data(rsx, &tex, tall, 16, 8, 16 * 4,
         true, false, TEXTURE_FILTER_NEAREST);
   CHECK(tex.data && !memcmp(tex.data, tall, sizeof(tall)),
         "texture_grow: a frame taller than the screen loads");

   /* Back down: the buffer is kept */
   finishes = rsx_finish_calls;
   rsx_load_texture_data(rsx, &tex, frame16, 16, 4, 16 * 2,
         false, false, TEXTURE_FILTER_NEAREST);
   CHECK(tex.data && !memcmp(tex.data, frame16, sizeof(frame16)),
         "texture_grow: a smaller frame loads");
   CHECK(rsx_finish_calls == finishes,
         "texture_grow: a smaller frame keeps the buffer");

   /* A cropped window keeps its source pitch in the GPU texture. */
   memset(tex.data, 0xee, sizeof(frame32));
   CHECK(rsx_load_texture_data(rsx, &tex, frame32 + 4, 15, 4, 64,
            true, false, TEXTURE_FILTER_NEAREST),
         "texture_grow: a cropped frame loads");
   for (i = 0; i < 4; i++)
   {
      const u8 *dst = (const u8*)tex.data + i * 64;
      CHECK(!memcmp(dst, frame32 + 4 + i * 64, 60) && dst[60] == 0xee,
            "texture_grow: visible pixels follow the pitch and padding is kept");
   }

   driver_down(rsx);
   printf("texture_grow: ok\n");
}

static void test_texture_fail(void)
{
   static const uint32_t pixels[4 * 4] = { 0 };
   struct texture_image image;
   rsx_t *rsx = driver_up();
   unsigned live;
   uintptr_t id;

   memset(&image, 0, sizeof(image));
   image.pixels = (uint32_t*)pixels;
   image.width  = 4;
   image.height = 4;

   /* Every allocation from here on fails */
   live            = rsx_live();
   rsx_alloc_calls = 0;
   rsx_fail_at     = 1;
   id              = rsx_load_texture_internal(rsx, &image,
         TEXTURE_FILTER_NEAREST);
   rsx_fail_at     = 2;
   if (!id)
      id           = rsx_load_texture_internal(rsx, &image,
         TEXTURE_FILTER_NEAREST);
   rsx_fail_at     = 0;
   CHECK(!id || ((rsx_texture_t*)id)->data,
         "texture_fail: a texture with no RSX memory has no data");
   if (!id)
      CHECK(rsx_live() == live, "texture_fail: nothing is left allocated");
   else
      free((void*)id);

   driver_down(rsx);
   printf("texture_fail: ok\n");
}

static void test_frame_fail(void)
{
   static u8 frame[16 * 8 * 2];
   video_frame_info_t video_info;
   rsx_t *rsx = driver_up();
   unsigned draws;

   memset(&video_info, 0, sizeof(video_info));

   /* The frame texture's allocation fails */
   draws           = rsx_draw_calls;
   rsx_alloc_calls = 0;
   rsx_fail_at     = 1;
   frame_out(rsx, frame, VIDEO_SCALE_PACK(16, 8), 1, 16 * 2, NULL,
         &video_info);
   rsx_fail_at     = 0;
   CHECK(rsx_draw_calls == draws,
         "frame_fail: a frame with no texture memory is drawn");

   /* With memory it is */
   draws           = rsx_draw_calls;
   frame_out(rsx, frame, VIDEO_SCALE_PACK(16, 8), 2, 16 * 2, NULL,
         &video_info);
   CHECK(rsx_draw_calls > draws, "frame_fail: a frame is drawn");

   driver_down(rsx);
   printf("frame_fail: ok\n");
}

/* A core that crops the borders of the frame it drew into the texture
 * it was lent */
static void test_lent_part(void)
{
   static u8 own[320 * 240 * 4];
   video_frame_info_t video_info;
   struct retro_framebuffer fb;
   rsx_t *rsx = driver_up();
   unsigned x, y, bpp, bad = 0;
   const u8 *shown;

   memset(&video_info, 0, sizeof(video_info));
   memset(&fb, 0, sizeof(fb));
   bpp       = rsx->rgb32 ? 4 : 2;
   fb.width  = 320;
   fb.height = 240;
   for (x = 0; x < RSX_MAX_TEXTURES + 1; x++)
      frame_out(rsx, own, VIDEO_SCALE_PACK(320, 240), x, 320 * bpp, NULL,
            &video_info);
   for (x = 0; x < RSX_MAX_TEXTURES; x++)
      rsx->texture[x].fence = *(volatile u32*)
         gcmGetLabelAddress(RSX_FRAME_LABEL);
   CHECK(rsx_get_current_software_framebuffer(rsx, &fb),
         "lent_part: the texture is lent");
   if (fb.data)
   {
      for (y = 0; y < 240; y++)
         for (x = 0; x < 320 * bpp; x++)
            ((u8*)fb.data)[y * fb.pitch + x] = (u8)(y * 31 + x * 7);
      frame_out(rsx, (u8*)fb.data + 4 * fb.pitch + 8 * bpp,
            VIDEO_SCALE_PACK(304, 232), 9, (unsigned)fb.pitch, NULL,
            &video_info);
      shown = (const u8*)rsx->texture[rsx->tex_index].data;
      for (y = 0; y < 232; y++)
         for (x = 0; x < 304 * bpp; x++)
            if (shown[y * fb.pitch + x]
                  != (u8)((y + 4) * 31 + (x + 8 * bpp) * 7))
               bad++;
      CHECK(!bad, "lent_part: a part of the loan is what is drawn");
      CHECK(!rsx_get_current_software_framebuffer(rsx, &fb),
            "lent_part: that size is not lent again");
   }
   driver_down(rsx);
   printf("lent_part: ok\n");
}

/* The cached frame redrawn is drawn from the texture it is in; a new
 * one, or one of another shape, is copied */
static void test_redraw(void)
{
   static u8 frame[32 * 16 * 4];
   video_frame_info_t video_info;
   rsx_t *rsx = driver_up();
   unsigned pitch, draws, at;

   memset(&video_info, 0, sizeof(video_info));
   pitch    = 32 * (rsx->rgb32 ? 4 : 2);
   frame[0] = 1;
   frame_out(rsx, frame, VIDEO_SCALE_PACK(32, 16), 1, pitch, NULL,
         &video_info);
   at       = rsx->tex_index;
   frame[0] = 2;
   video_info.frame_repeat = true;
   draws    = rsx_draw_calls;
   frame_out(rsx, frame, VIDEO_SCALE_PACK(32, 16), 1, pitch, NULL,
         &video_info);
   CHECK(rsx_draw_calls > draws, "redraw: the frame is drawn");
   CHECK((unsigned)rsx->tex_index == at
         && *(const u8*)rsx->texture[at].data == 1,
         "redraw: it is not copied again");
   frame_out(rsx, frame, VIDEO_SCALE_PACK(32, 8), 1, pitch, NULL,
         &video_info);
   CHECK(*(const u8*)rsx->texture[rsx->tex_index].data == 2,
         "redraw: a frame of another size is copied");
   frame[0] = 3;
   video_info.frame_repeat = false;
   frame_out(rsx, frame, VIDEO_SCALE_PACK(32, 8), 2, pitch, NULL,
         &video_info);
   CHECK(*(const u8*)rsx->texture[rsx->tex_index].data == 3,
         "redraw: a new frame is copied");
   driver_down(rsx);
   printf("redraw: ok\n");
}

static bool driver_whole(const rsx_t *rsx)
{
   unsigned i;
   for (i = 0; i < RSX_MAX_SHADERS; i++)
      if (!rsx->fp_buffer[i])
         return false;
   for (i = 0; i < RSX_MAX_BUFFERS; i++)
      if (!rsx->buffers[i].ptr)
         return false;
   return rsx->context && rsx->depth_buffer && rsx->vertices
#if RSX_MAX_TEXTURE_VERTICES > 0
      && rsx->texture_vertices
#endif
      && rsx->white_texture && rsx->white_texture->data;
}

static void test_init_sweep(void)
{
   video_info_t video = fake_video_info();
   unsigned allocs, k;
   rsx_t *rsx;

   /* How many allocations rsx_init makes */
   rsx_alloc_calls = 0;
   rsx_fail_at     = 0;
   rsx             = (rsx_t*)rsx_init(&video);
   allocs          = rsx_alloc_calls;
   CHECK(rsx && driver_whole(rsx), "init_sweep: rsx_init with memory");
   if (rsx)
      driver_down(rsx);

   for (k = 1; k <= allocs; k++)
   {
      unsigned i;
      rsx_alloc_calls = 0;
      rsx_fail_at     = k;
      rsx             = (rsx_t*)rsx_init(&video);
      rsx_fail_at     = 0;
      if (rsx)
      {
         CHECK(driver_whole(rsx),
               "init_sweep: allocation %u of %u failed, and rsx_init "
               "gave a driver missing what it draws with", k, allocs);
         driver_down(rsx);
         continue;
      }
      /* What is left is the display and depth buffers, each a
       * screen of 32-bit pixels */
      for (i = 0; i < FAKE_RSX_MAX_ALLOCS; i++)
         CHECK(!rsx_allocs[i].ptr || rsx_allocs[i].size == 64 * 48 * 4,
               "init_sweep: allocation %u of %u failed, and rsx_init "
               "left a %u-byte one behind", k, allocs,
               (unsigned)rsx_allocs[i].size);
      rsx_release_all();
   }
   printf("init_sweep: ok (%u allocations)\n", allocs);
}

static void test_font_sweep(void)
{
   rsx_t *rsx = driver_up();
   unsigned allocs, k, live = rsx_live();
   rsx_font_t *font;

   rsx_alloc_calls = 0;
   font            = (rsx_font_t*)rsx_font_init(rsx, NULL, 12.0f, false);
   allocs          = rsx_alloc_calls;
   CHECK(font && font->vertices && font->texture.data,
         "font_sweep: rsx_font_init with memory");
   if (font)
      rsx_font_free(font, false);

   for (k = 1; k <= allocs; k++)
   {
      rsx_alloc_calls = 0;
      rsx_fail_at     = k;
      font            = (rsx_font_t*)rsx_font_init(rsx, NULL, 12.0f, false);
      rsx_fail_at     = 0;
      if (font)
      {
         CHECK(font->vertices && font->texture.data,
               "font_sweep: allocation %u of %u failed, and "
               "rsx_font_init gave a font missing its vertices or "
               "texture", k, allocs);
         rsx_font_free(font, false);
      }
      CHECK(rsx_live() == live,
            "font_sweep: allocation %u of %u failed, and RSX memory "
            "was left behind", k, allocs);
   }

   driver_down(rsx);
   printf("font_sweep: ok (%u allocations)\n", allocs);
}

static void test_overlay_sweep(void)
{
   static const uint32_t pixels[4 * 4] = { 0 };
   struct texture_image images[2];
   rsx_t *rsx = driver_up();
   unsigned allocs, k, i, live = rsx_live();

   memset(images, 0, sizeof(images));
   for (i = 0; i < 2; i++)
   {
      images[i].pixels = (uint32_t*)pixels;
      images[i].width  = 4;
      images[i].height = 4;
   }

   rsx_alloc_calls = 0;
   CHECK(rsx_overlay_load(rsx, images, 2), "overlay_sweep: with memory");
   allocs          = rsx_alloc_calls;
   rsx_free_overlay(rsx);

   for (k = 1; k <= allocs; k++)
   {
      bool ok;
      rsx_alloc_calls = 0;
      rsx_fail_at     = k;
      ok              = rsx_overlay_load(rsx, images, 2);
      rsx_fail_at     = 0;
      if (ok)
      {
         for (i = 0; i < rsx->overlays; i++)
            CHECK(rsx->overlay[i].vertices && rsx->overlay[i].texture.data,
                  "overlay_sweep: allocation %u of %u failed, and "
                  "rsx_overlay_load kept an image missing its vertices "
                  "or texture", k, allocs);
         rsx_free_overlay(rsx);
      }
      else
         CHECK(!rsx->overlay && rsx_live() == live,
               "overlay_sweep: allocation %u of %u failed, and "
               "rsx_overlay_load left images behind", k, allocs);
   }

   driver_down(rsx);
   printf("overlay_sweep: ok (%u allocations)\n", allocs);
}

static void test_native_menu_frame(void)
{
   rsx_t *rsx = driver_up();
   video_frame_info_t info;
   unsigned flips;

   memset(&info, 0, sizeof(info));
   info.menu_st_flags = MENU_ST_FLAG_ALIVE;
   rsx->menu_frame_enable = true;
   flips = rsx_flip_calls;
   CHECK(frame_out(rsx, NULL, 0, 0, 0, NULL, &info),
         "native_menu_frame: frame callback");
   CHECK(rsx_flip_calls == flips + 1,
         "native_menu_frame: menu without a core frame was not presented");
   rsx->menu_frame_enable = false;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 1, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips + 1,
         "native_menu_frame: disabled menu left on screen");
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 1, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips,
         "native_menu_frame: disabled menu was presented");
   rsx->menu_frame_enable = true;
   info.menu_st_flags = 0;
   frame_out(rsx, NULL, 0, 2, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips,
         "native_menu_frame: inactive menu was presented");
   driver_down(rsx);
   printf("native_menu_frame: ok\n");
}

static void check_vertices(const rsx_vertex_t *vertices, unsigned start,
      const video_coords_t *coords)
{
   unsigned i;
   for (i = 0; i < coords->vertices; i++)
   {
      const rsx_vertex_t *v = &vertices[start + i];
      CHECK(v->x == coords->vertex[2 * i] &&
            v->y == coords->vertex[2 * i + 1] &&
            v->u == coords->tex_coord[2 * i] &&
            v->v == coords->tex_coord[2 * i + 1] &&
            v->r == coords->color[4 * i] &&
            v->g == coords->color[4 * i + 1] &&
            v->b == coords->color[4 * i + 2] &&
            v->a == coords->color[4 * i + 3],
            "vertices: wrong data at vertex %u", start + i);
   }
}

static void test_menu_vertices(void)
{
   static const float vertex[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
   static const float texcoord[] = { 0, 1, 1, 1, 0, 0, 1, 0 };
   static const float color[] = {
      1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 1, 1, 1, 1
   };
   video_coords_t coords;
   gfx_display_ctx_draw_t draw;
   rsx_t *rsx = driver_up();
   unsigned i, start, finishes = rsx_finish_calls;
   u32 expected;

   memset(&coords, 0, sizeof(coords));
   memset(&draw, 0, sizeof(draw));
   memset(rsx->texture_vertices, 0,
         sizeof(rsx_vertex_t) * RSX_MAX_TEXTURE_VERTICES);
   coords.vertices = 4;
   coords.vertex = vertex;
   coords.tex_coord = texcoord;
   coords.color = color;
   draw.coords = &coords;
   draw.dims = VIDEO_SCALE_PACK(64, 48);
   for (i = 0; i < RSX_MAX_TEXTURE_VERTICES / 4 + 2; i++)
   {
      start = (i * 4) % RSX_MAX_TEXTURE_VERTICES;
      gfx_display_rsx_draw(&draw, rsx, draw.dims);
      check_vertices(rsx->texture_vertices, start, &coords);
      rsxAddressToOffset(&rsx->texture_vertices[start].x, &expected);
      CHECK(rsx->pos_offset[RSX_SHADER_STOCK_BLEND] == expected,
            "menu_vertices: wrong GPU offset at vertex %u", start);
   }
   CHECK(rsx_finish_calls == finishes, "menu_vertices: waits for the GPU");
   driver_down(rsx);
   printf("menu_vertices: ok\n");
}

static void test_font_vertices(void)
{
   static const float vertex[] = { 0, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 1 };
   static const float color[] = {
      1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1,
      1, 1, 0, 1, 0, 1, 1, 1, 1, 0, 1, 1
   };
   video_coords_t coords;
   rsx_t *rsx = driver_up();
   rsx_font_t *font = (rsx_font_t*)rsx_font_init(rsx, NULL, 12.0f, false);
   unsigned i, start = 0, finishes = rsx_finish_calls;
   u32 expected;

   CHECK(font != NULL, "font_vertices: font initialization");
   if (!font)
   {
      driver_down(rsx);
      return;
   }
   memset(&coords, 0, sizeof(coords));
   memset(font->vertices, 0, sizeof(rsx_vertex_t) * RSX_MAX_FONT_VERTICES);
   coords.vertices = 6;
   coords.vertex = vertex;
   coords.tex_coord = vertex;
   coords.color = color;
   for (i = 0; i < RSX_MAX_FONT_VERTICES / 6 + 2; i++)
   {
      if (start + 6 > RSX_MAX_FONT_VERTICES)
         start = 0;
      rsx_font_draw_vertices(rsx, font, &coords);
      check_vertices(font->vertices, start, &coords);
      rsxAddressToOffset(&font->vertices[start].x, &expected);
      CHECK(font->pos_offset == expected,
            "font_vertices: wrong GPU offset at vertex %u", start);
      start += 6;
   }
   CHECK(sizeof(rsx_vertex_t) == 8 * sizeof(float)
         && vertex_stride == sizeof(rsx_vertex_t),
         "font_vertices: expected tightly packed position, UV and color");
   CHECK(rsx_finish_calls == finishes, "font_vertices: waits for the GPU");
   rsx_font_free(font, false);
   driver_down(rsx);
   printf("font_vertices: ok\n");
}

static void test_menu_frame_vertices(void)
{
   static const float vertex[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
   static const float texcoord[] = { 0, 1, 1, 1, 0, 0, 1, 0 };
   float color[16];
   video_coords_t coords;
   gfx_display_ctx_draw_t draw;
   video_frame_info_t info;
   rsx_t *rsx = driver_up();
   rsx_vertex_t *previous = NULL;
   float previous_color = 0;
   unsigned i, j, start, finishes = rsx_finish_calls;

   memset(&coords, 0, sizeof(coords));
   memset(&draw, 0, sizeof(draw));
   memset(&info, 0, sizeof(info));
   info.menu_st_flags = MENU_ST_FLAG_ALIVE;
   rsx->menu_frame_enable = true;
   coords.vertices = 4;
   coords.vertex = vertex;
   coords.tex_coord = texcoord;
   coords.color = color;
   draw.coords = &coords;
   draw.dims = VIDEO_SCALE_PACK(64, 48);
   for (i = 0; i < RSX_MAX_TEXTURE_VERTICES / 4 + 2; i++)
   {
      for (j = 0; j < 16; j++)
         color[j] = (float)i;
      start = (i * 4) % RSX_MAX_TEXTURE_VERTICES;
      gfx_display_rsx_draw(&draw, rsx, draw.dims);
      if (previous)
         CHECK(previous[0].r == previous_color,
               "menu_frame_vertices: queued frame overwritten at frame %u", i);
      check_vertices(rsx->texture_vertices, start, &coords);
      previous = &rsx->texture_vertices[start];
      previous_color = color[0];
      frame_out(rsx, NULL, 0, i, 0, NULL, &info);
   }
   CHECK(rsx_finish_calls == finishes, "menu_frame_vertices: waits for the GPU");
   driver_down(rsx);
   printf("menu_frame_vertices: ok\n");
}

/* Text queued for the RSX is not written over by the next message,
 * raster block or frame */
static void test_font_queue(void)
{
   static float vertex[2 * 6];
   float color[4 * 6];
   video_font_raster_block_t block;
   video_frame_info_t info;
   rsx_t *rsx             = driver_up();
   rsx_font_t *font       = (rsx_font_t*)rsx_font_init(rsx, NULL, 12.0f,
         false);
   rsx_vertex_t *previous = NULL;
   float previous_red     = 0;
   unsigned i, j, start   = 0;
   u32 expected;

   CHECK(font != NULL, "font_queue: font initialization");
   if (!font)
   {
      driver_down(rsx);
      return;
   }
   memset(&block, 0, sizeof(block));
   memset(&info, 0, sizeof(info));
   block.carr.coords.vertex    = vertex;
   block.carr.coords.tex_coord = vertex;
   block.carr.coords.color     = color;
   block.carr.coords.vertices  = 6;
   for (i = 0; i < RSX_MAX_FONT_VERTICES / 6 + 2; i++)
   {
      float red = (float)(i + 1);
      if (start + 6 > RSX_MAX_FONT_VERTICES)
         start = 0;
      if (i & 1)
      {
         fake_msg_red = red;
         rsx_font_render_msg(rsx, font, "a", 1, NULL);
      }
      else
      {
         for (j = 0; j < 6; j++)
         {
            color[4 * j + 0] = red;
            color[4 * j + 1] = 1.0f;
            color[4 * j + 2] = 1.0f;
            color[4 * j + 3] = 1.0f;
         }
         font->block = &block;
         rsx_font_flush_block(VIDEO_SCALE_PACK(64, 48), font);
         font->block = NULL;
      }
      if (previous)
         CHECK(previous->r == previous_red,
               "font_queue: queued text overwritten at draw %u", i);
      CHECK(font->vertices[start].r == red,
            "font_queue: wrong data at vertex %u", start);
      rsxAddressToOffset(&font->vertices[start].x, &expected);
      CHECK(font->pos_offset == expected,
            "font_queue: wrong GPU offset at vertex %u", start);
      previous     = &font->vertices[start];
      previous_red = red;
      start       += 6;
      if (i % 3 == 2)
         frame_out(rsx, NULL, 0, i, 0, NULL, &info);
   }
   fake_msg_red = 0;
   rsx_font_free(font, false);
   driver_down(rsx);
   printf("font_queue: ok\n");
}

/* Ozone batches may exceed a font page: they are split into page-sized
 * draws, nothing is allocated and nothing still on the GPU is reused. */
static void test_font_batches(void)
{
   video_coords_t coords;
   rsx_t *rsx        = driver_up();
   rsx_font_t *font  = (rsx_font_t*)rsx_font_init(rsx, NULL, 12.0f, false);
   rsx_font_t *other = (rsx_font_t*)rsx_font_init(rsx, NULL, 12.0f, false);
   unsigned count    = 9384;
   float *data       = (float*)malloc(count * 8 * sizeof(float));
   float first[RSX_FONT_VERTEX_PAGES];
   unsigned i, draws, allocations, finishes = rsx_finish_calls;
   unsigned first_draw    = rsx_draw_calls;
   unsigned invalidations = rsx_vertex_invalidations;
   CHECK(font && other && data, "font_batches: allocation");
   if (!font || !other || !data)
      exit(1);
   for (i = 0; i < count * 8; i++)
      data[i] = 1.0f;
   memset(&coords, 0, sizeof(coords));
   coords.vertex    = data;
   coords.tex_coord = data + count * 2;
   coords.color     = data + count * 4;
   coords.vertices  = 6;
   rsx_font_draw_vertices(rsx, font, &coords);
   rsx_font_draw_vertices(rsx, other, &coords);
   CHECK(other->vertex_pages[0].used == 6,
         "font_batches: font cursors shared");
   rsx_font_draw_vertices(rsx, font, &coords);
   CHECK(font->vertex_pages[0].used == 12,
         "font_batches: other font moved cursor");

   fake_defer_backend = true;
   coords.vertices    = count;
   allocations        = rsx_alloc_calls;
   draws              = rsx_draw_calls;
   rsx_font_draw_vertices(rsx, font, &coords);
   CHECK(rsx_draw_calls == draws + 2,
         "font_batches: oversized batch not split into page-sized draws");
   CHECK(font->vertex_pages[font->vertex_page].used
         == count - RSX_FONT_VERTEX_CHUNK
         && font->vertices[count - RSX_FONT_VERTEX_CHUNK - 1].a == 1.0f,
         "font_batches: oversized batch truncated");

   /* Fill pages until every one is waiting on the GPU */
   for (i = 0; i < RSX_FONT_VERTEX_PAGES * 2; i++)
   {
      data[count * 4] = (float)(i + 2);
      draws = rsx_draw_calls;
      rsx_font_draw_vertices(rsx, font, &coords);
      if (rsx_draw_calls != draws + 2)
         break;
   }
   CHECK(i < RSX_FONT_VERTEX_PAGES * 2,
         "font_batches: pages never ran out with the GPU stalled");
   for (i = 0; i < RSX_FONT_VERTEX_PAGES; i++)
      first[i] = font->vertex_pages[i].vertices[0].r;
   draws = rsx_draw_calls;
   data[count * 4] = -1.0f;
   rsx_font_draw_vertices(rsx, font, &coords);
   CHECK(rsx_draw_calls == draws,
         "font_batches: reused a buffer still on the GPU");
   for (i = 0; i < RSX_FONT_VERTEX_PAGES; i++)
      CHECK(font->vertex_pages[i].vertices[0].r == first[i],
            "font_batches: pending page %u overwritten", i);
   fake_labels[RSX_FONT_VERTEX_LABEL] = rsx_font_vertex_serial;
   rsx_font_draw_vertices(rsx, font, &coords);
   CHECK(rsx_draw_calls == draws + 2,
         "font_batches: completed pages not reused");
   CHECK(rsx_alloc_calls == allocations,
         "font_batches: allocated while drawing");
   CHECK(rsx_finish_calls == finishes, "font_batches: waits for the GPU");
   CHECK(rsx_vertex_invalidations - invalidations
         == rsx_draw_calls - first_draw,
         "font_batches: vertex cache not invalidated between batches");
   fake_defer_backend = false;
   fake_labels[RSX_FONT_VERTEX_LABEL] = rsx_font_vertex_serial;
   free(data);
   rsx_font_free(other, false);
   rsx_font_free(font, false);
   driver_down(rsx);
   printf("font_batches: ok\n");
}

/* A duped core frame is drawn again behind the menu, as the surface
 * it was drawn to has been cleared */
static void test_menu_dupe_frame(void)
{
   static u8 frame[16 * 8 * 2];
   video_frame_info_t info;
   rsx_t *rsx = driver_up();
   unsigned draws, flips;

   memset(&info, 0, sizeof(info));
   info.menu_st_flags     = MENU_ST_FLAG_ALIVE;
   rsx->menu_frame_enable = true;

   draws = rsx_draw_calls;
   frame_out(rsx, NULL, 0, 0, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws,
         "menu_dupe_frame: drawn with no core frame yet");

   frame_out(rsx, frame, VIDEO_SCALE_PACK(16, 8), 1, 16 * 2, NULL, &info);
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 2, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1,
         "menu_dupe_frame: duped core frame not drawn behind the menu");
   CHECK(rsx_flip_calls == flips + 1,
         "menu_dupe_frame: menu over a duped frame not presented");

   info.menu_st_flags = 0;
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 3, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1 && rsx_flip_calls == flips + 1,
         "menu_dupe_frame: closed menu left on screen over a dupe");
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 4, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws && rsx_flip_calls == flips,
         "menu_dupe_frame: a dupe without the menu was redrawn");

   driver_down(rsx);
   printf("menu_dupe_frame: ok\n");
}

static void test_widget_dupe_frame(void)
{
   static u8 pixels[4 * 4 * 2];
   struct retro_rsx_image image;
   video_frame_info_t info;
   rsx_t *rsx;
   unsigned draws, flips, allocations, finishes;

   memset(&info, 0, sizeof(info));
   fake_hwr.context_type = RETRO_HW_CONTEXT_RSX;
   rsx = driver_up();
   image.offset = 0x10000;
   image.pitch  = 512 * 4;
   image.width  = 512;
   image.height = 240;
   rsx_set_hw_image(rsx, &image);
   frame_out(rsx, RETRO_HW_FRAME_BUFFER_VALID, 0, 0, 0, NULL, &info);

   info.widgets_active = true;
   draws       = rsx_draw_calls;
   flips       = rsx_flip_calls;
   allocations = rsx_alloc_calls;
   finishes    = rsx_finish_calls;
   frame_out(rsx, NULL, 0, 1, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1 && rsx_flip_calls == flips + 1,
         "widget_dupe_frame: hardware image and widgets not presented");
   CHECK(rsx_alloc_calls == allocations && rsx_finish_calls == finishes,
         "widget_dupe_frame: hardware replay allocates or waits");

   info.menu_st_flags     = MENU_ST_FLAG_ALIVE;
   rsx->menu_frame_enable = true;
   draws = rsx_draw_calls;
   frame_out(rsx, NULL, 0, 2, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1,
         "widget_dupe_frame: image drawn twice behind menu and widgets");
   info.menu_st_flags     = 0;
   rsx->menu_frame_enable = false;

   rsx_set_hw_image(rsx, NULL);
   frame_out(rsx, pixels, VIDEO_SCALE_PACK(4, 4), 3, 8, NULL, &info);
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 4, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1 && rsx_flip_calls == flips + 1,
         "widget_dupe_frame: CPU fallback and widgets not presented");

   info.widgets_active = false;
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 5, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1 && rsx_flip_calls == flips + 1,
         "widget_dupe_frame: disabling widgets leaves old pixels");
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 6, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws && rsx_flip_calls == flips,
         "widget_dupe_frame: inactive widgets keep redrawing duplicates");
   driver_down(rsx);

   fake_hwr.context_type = RETRO_HW_CONTEXT_NONE;
   rsx = driver_up();
   info.widgets_active = true;
   frame_out(rsx, pixels, VIDEO_SCALE_PACK(4, 4), 0, 8, NULL, &info);
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 1, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1 && rsx_flip_calls == flips + 1,
         "widget_dupe_frame: software image and widgets not presented");
   driver_down(rsx);
   printf("widget_dupe_frame: ok\n");
}

static void test_widget_visibility(void)
{
   struct retro_rsx_image image;
   video_frame_info_t info;
   rsx_t *rsx;
   unsigned draws, flips, restores, calls;

   memset(&info, 0, sizeof(info));
   fake_hwr.context_type = RETRO_HW_CONTEXT_RSX;
   rsx = driver_up();
   image.offset = 0x10000;
   image.pitch  = 512 * 4;
   image.width  = 512;
   image.height = 240;
   rsx_set_hw_image(rsx, &image);
   frame_out(rsx, RETRO_HW_FRAME_BUFFER_VALID, 0, 0, 0, NULL, &info);

   info.widgets_active  = true;
   fake_widgets_visible = false;
   draws    = rsx_draw_calls;
   flips    = rsx_flip_calls;
   restores = rsx_depth_test_calls;
   calls    = fake_widget_calls;
   frame_out(rsx, NULL, 0, 1, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws && rsx_flip_calls == flips
         && rsx_depth_test_calls == restores,
         "widget_visibility: empty widgets redraw or restore a duplicate");
   CHECK(fake_widget_calls == calls + 1,
         "widget_visibility: invisible widgets skip frame housekeeping");
   frame_out(rsx, NULL, 0, 1, 0, "", &info);
   CHECK(rsx_draw_calls == draws && rsx_flip_calls == flips
         && rsx_depth_test_calls == restores,
         "widget_visibility: empty OSD message redraws an idle duplicate");

   fake_widgets_visible = true;
   frame_out(rsx, NULL, 0, 2, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1 && rsx_flip_calls == flips + 1,
         "widget_visibility: newly visible widgets not presented");
   info.notifications_hidden = true;
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 3, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1 && rsx_flip_calls == flips + 1,
         "widget_visibility: hidden notification leaves old pixels");
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   restores = rsx_depth_test_calls;
   frame_out(rsx, NULL, 0, 4, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws && rsx_flip_calls == flips
         && rsx_depth_test_calls == restores,
         "widget_visibility: hidden widgets keep presenting duplicates");
   frame_out(rsx, NULL, 0, 4, 0, "", &info);
   CHECK(rsx_draw_calls == draws && rsx_flip_calls == flips
         && rsx_depth_test_calls == restores,
         "widget_visibility: empty OSD message redraws hidden widgets");

   info.notifications_hidden = false;
   frame_out(rsx, NULL, 0, 5, 0, NULL, &info);
   fake_widgets_visible = false;
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 6, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1 && rsx_flip_calls == flips + 1,
         "widget_visibility: expired notification leaves old pixels");
   draws = rsx_draw_calls;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 7, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws && rsx_flip_calls == flips,
         "widget_visibility: expired notification needs repeated cleanup");

   fake_widgets_visible = true;
   frame_out(rsx, NULL, 0, 8, 0, NULL, &info);
   fake_widgets_visible = false;
   frame_out(rsx, RETRO_HW_FRAME_BUFFER_VALID, 0, 9, 0, NULL, &info);
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 10, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips,
         "widget_visibility: real frame did not consume pending cleanup");
   driver_down(rsx);
   fake_hwr.context_type = RETRO_HW_CONTEXT_NONE;
   printf("widget_visibility: ok\n");
}

static void test_ui_dupe_pacing(void)
{
   static uint16_t pixels[4 * 4];
   video_frame_info_t info;
   rsx_t *rsx;
   unsigned mode, i, flips, waits, calls, reads, overlaps, hazards;
   retro_time_t start;

   memset(&info, 0, sizeof(info));
   fake_hwr.context_type = RETRO_HW_CONTEXT_RSX;
   rsx = driver_up();
   info.refresh_rate = 60.0f;
   info.max_swapchain_images = 3;
   info.widgets_active = true;
   rsx_set_nonblock_state(rsx, false, false, 1);
   fake_flip_period = 16667;
   for (mode = 0; mode < 5; mode++)
   {
      flips = rsx_flip_calls;
      waits = rsx_flip_waits;
      calls = fake_widget_calls;
      reads = fake_time_reads;
      overlaps = fake_flip_overlap;
      hazards = fake_clear_hazards;
      fake_time = start = 10 * fake_flip_period;
      fake_gpu_time = fake_time;
      fake_flip_pending();
      for (i = 0; i < 120; i++)
      {
         const void *frame = mode == 0 || mode >= 3 ? (i & 1 ? NULL : pixels)
            : mode == 1 ? (i & 1 ? NULL : RETRO_HW_FRAME_BUFFER_VALID)
            : NULL;
         fake_time += mode == 3 && !(i & 1) ? 20000 : 1000;
         if (mode == 4)
         {
            if (fake_gpu_time < fake_time)
               fake_gpu_time = fake_time;
            fake_gpu_time += (i & 1) ? 1000 : 20000;
         }
         rsx_depth_test_enable = GCM_TRUE;
         fake_widget_restored = false;
         frame_out(rsx, frame, VIDEO_SCALE_PACK(4, 4), i, 8, NULL, &info);
         CHECK(fake_widget_restored,
               "ui_dupe_pacing: visible widgets missing or drawn without state restore");
      }
      CHECK(rsx_flip_calls == flips + 120 && rsx_flip_waits == waits + 120,
            "ui_dupe_pacing: core duplicates lost synchronized presents");
      CHECK(fake_time - start == 120 * fake_flip_period,
            "ui_dupe_pacing: lost display cadence (%ld us, expected %ld us)",
            (long)(fake_time - start), (long)(120 * fake_flip_period));
      CHECK(fake_widget_calls == calls + 120 && !info.notifications_hidden,
            "ui_dupe_pacing: widget frames suppressed");
      CHECK(fake_time_reads == reads,
            "ui_dupe_pacing: frame path reads wall clock");
      CHECK(fake_flip_overlap == overlaps,
            "ui_dupe_pacing: new flip submitted before previous one completes");
      CHECK(fake_clear_hazards == hazards,
            "ui_dupe_pacing: framebuffer cleared before previous flip completes");
   }

   flips = rsx_flip_calls;
   waits = rsx_flip_waits;
   rsx->menu_frame_enable = true;
   info.menu_st_flags = MENU_ST_FLAG_ALIVE;
   frame_out(rsx, NULL, 0, 120, 0, NULL, &info);
   frame_out(rsx, NULL, 0, 121, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips + 2 && !fake_flip_due,
         "ui_dupe_pacing: menu returned with uploads still in use");
   rsx->menu_frame_enable = false;
   info.menu_st_flags = 0;
   rsx->should_resize = true;
   frame_out(rsx, NULL, 0, 122, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips + 3 && !rsx->should_resize,
         "ui_dupe_pacing: viewport resize deferred");

   info.widgets_active = false;
   frame_out(rsx, NULL, 0, 123, 0, NULL, &info);
   frame_out(rsx, NULL, 0, 124, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips + 5 && !rsx->ui_presented,
         "ui_dupe_pacing: cleanup lost display cadence or stayed pending");

   info.widgets_active = true;
   flips = rsx_flip_calls;
   waits = rsx_flip_waits;
   rsx_set_nonblock_state(rsx, true, false, 1);
   frame_out(rsx, NULL, 0, 125, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips + 1 && rsx_flip_waits == waits,
         "ui_dupe_pacing: nonblocking frame waited or deferred");
   rsx_set_nonblock_state(rsx, false, false, 1);
   info.frame_repeat = true;
   frame_out(rsx, NULL, 0, 126, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips + 2 && rsx_flip_waits == waits + 1,
         "ui_dupe_pacing: cached replay deferred");
   rsx->overlay_enable = true;
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 127, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips + 1 && !fake_flip_due,
         "ui_dupe_pacing: overlay returned with vertices still in use");
   fake_flip_period = 0;
   fake_flip_due = 0;
   driver_down(rsx);
   fake_hwr.context_type = RETRO_HW_CONTEXT_NONE;
   printf("ui_dupe_pacing: ok\n");
}

static void test_bare_dupe_pacing(void)
{
   static uint16_t pixels[4 * 4];
   video_frame_info_t info;
   struct retro_rsx_image image;
   rsx_t *rsx;
   unsigned mode, i, flips, waits, calls, draws, restores, index, allocations;
   retro_time_t start;

   for (mode = 0; mode < 4; mode++)
   {
      const void *source = mode & 1 ? RETRO_HW_FRAME_BUFFER_VALID : pixels;
      memset(&info, 0, sizeof(info));
      info.widgets_active = true;
      info.max_swapchain_images = 3;
      fake_hwr.context_type = mode & 1 ? RETRO_HW_CONTEXT_RSX : RETRO_HW_CONTEXT_NONE;
      rsx = driver_up();
      fake_widgets_visible = false;
      image.offset = 0x10000;
      image.pitch  = 4 * 4;
      image.width  = image.height = 4;
      if (mode & 1)
         CHECK(rsx_set_hw_image(rsx, &image), "bare_dupe_pacing: cached image");
      frame_out(rsx, source, VIDEO_SCALE_PACK(4, 4), 0, 8, NULL, &info);
      rsx_set_nonblock_state(rsx, false, false, 1);
      flips = rsx_flip_calls;
      waits = rsx_flip_waits;
      calls = fake_widget_calls;
      draws = rsx_draw_calls;
      restores = rsx_depth_test_calls;
      index = rsx->tex_index;
      allocations = rsx_alloc_calls;
      fake_flip_period = 16667;
      fake_time = start = 10 * fake_flip_period;
      fake_gpu_time = fake_time;
      fake_flip_pending();
      for (i = 0; i < 120; i++)
      {
         fake_time += 1000;
         frame_out(rsx, mode >= 2 || (i & 1) ? NULL : source,
               VIDEO_SCALE_PACK(4, 4), i + 1, 8, NULL, &info);
      }
      CHECK(rsx_flip_calls == flips + 120 && rsx_flip_waits == waits + 120,
            "bare_dupe_pacing: core duplicates lost synchronized presents (mode %u)", mode);
      CHECK(fake_time - start == 120 * fake_flip_period,
            "bare_dupe_pacing: lost display cadence (mode %u, %ld us)",
            mode, (long)(fake_time - start));
      CHECK(rsx_draw_calls == draws + 120 && !rsx->ui_presented,
            "bare_dupe_pacing: cached background missing or marked as UI");
      CHECK(!(mode & 1) || rsx_depth_test_calls == restores + 120,
            "bare_dupe_pacing: cached hardware draw missing state restore");
      CHECK(fake_widget_calls == calls + 120 && !info.widgets_visible,
            "bare_dupe_pacing: invisible widget housekeeping suppressed");
      CHECK(mode < 2 || (rsx->tex_index == index && rsx_alloc_calls == allocations),
            "bare_dupe_pacing: duplicate uploaded or allocated a texture");
      flips = rsx_flip_calls;
      waits = rsx_flip_waits;
      draws = rsx_draw_calls;
      rsx_set_nonblock_state(rsx, true, false, 1);
      frame_out(rsx, NULL, 0, 121, 0, NULL, &info);
      CHECK(rsx_flip_calls == flips && rsx_flip_waits == waits && rsx_draw_calls == draws,
            "bare_dupe_pacing: nonblocking duplicate presented or waited");
      fake_flip_period = fake_flip_due = 0;
      driver_down(rsx);
   }
   fake_hwr.context_type = RETRO_HW_CONTEXT_NONE;
   printf("bare_dupe_pacing: ok\n");
}

/* Input is polled as retro_run starts, when the last frame call has
 * returned; the frame is seen at the vblank its flip lands on */
static void test_flip_latency(void)
{
   static uint16_t pixels[4 * 4];
   video_frame_info_t info;
   rsx_t *rsx;
   unsigned images, i, hangs;
   retro_time_t poll, worst;

   for (images = 2; images <= 3; images++)
   {
      memset(&info, 0, sizeof(info));
      info.max_swapchain_images = images;
      rsx = driver_up();
      rsx_set_nonblock_state(rsx, false, false, 1);
      fake_flip_period = 16667;
      fake_time        = 10 * fake_flip_period;
      fake_gpu_time    = fake_time;
      fake_flip_pending();
      hangs            = fake_flip_hangs;
      worst            = 0;
      for (i = 0; i < 120; i++)
      {
         poll       = fake_time;
         fake_time += 1000;
         frame_out(rsx, pixels, VIDEO_SCALE_PACK(4, 4), i, 8, NULL, &info);
         if (i && fake_last_flip_due - poll > worst)
            worst = fake_last_flip_due - poll;
      }
      CHECK(fake_flip_hangs == hangs,
            "flip_latency: waited on a flip never queued (%u images)", images);
      if (images == 2)
         CHECK(worst <= fake_flip_period + 1000,
               "flip_latency: two images ran the core into the pending flip"
               " (%ld us to display)", (long)worst);
      else
         CHECK(worst > fake_flip_period + 1000,
               "flip_latency: three images kept the core behind the flip");
      fake_flip_period = fake_flip_due = 0;
      driver_down(rsx);
   }
   printf("flip_latency: ok\n");
}

/* A dupe redraws the last frame that loaded, and with nothing loaded
 * leaves the screen as it is */
static void test_dupe_keeps_image(void)
{
   static uint16_t pixels[4 * 4];
   video_frame_info_t info;
   rsx_t *rsx;
   unsigned flips, draws, index;

   memset(&info, 0, sizeof(info));
   rsx = driver_up();
   rsx_set_nonblock_state(rsx, false, false, 1);

   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 0, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips,
         "dupe_keeps_image: a dupe with nothing cached presented a cleared buffer");

   frame_out(rsx, pixels, VIDEO_SCALE_PACK(4, 4), 1, 8, NULL, &info);
   index           = rsx->tex_index;
   rsx_alloc_calls = 0;
   rsx_fail_at     = 1;
   frame_out(rsx, pixels, VIDEO_SCALE_PACK(4, 4), 2, 8, NULL, &info);
   rsx_fail_at     = 0;
   CHECK(rsx->tex_index == index && rsx->texture[index].data,
         "dupe_keeps_image: a failed upload became the cached frame");

   flips = rsx_flip_calls;
   draws = rsx_draw_calls;
   frame_out(rsx, NULL, 0, 3, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips + 1 && rsx_draw_calls == draws + 1,
         "dupe_keeps_image: the last loaded frame was not presented");

   driver_down(rsx);
   printf("dupe_keeps_image: ok\n");
}

static void test_widget_layer_order(void)
{
   uint32_t pixels[4] = { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };
   struct texture_image overlay;
   struct retro_rsx_image image;
   video_frame_info_t info;
   rsx_t *rsx;
   u32 overlay_offset, core_offset;
   unsigned i, flips;

   memset(&info, 0, sizeof(info));
   memset(&overlay, 0, sizeof(overlay));
   overlay.pixels = pixels;
   overlay.width = overlay.height = 2;
   fake_hwr.context_type = RETRO_HW_CONTEXT_RSX;
   rsx = driver_up();
   image.offset = 0x10000;
   image.pitch  = 512 * 4;
   image.width  = 512;
   image.height = 240;
   rsx_set_hw_image(rsx, &image);
   frame_out(rsx, RETRO_HW_FRAME_BUFFER_VALID, 0, 0, 0, NULL, &info);
   CHECK(rsx_overlay_load(rsx, &overlay, 1), "widget_layer_order: overlay load");
   overlay_offset = rsx->overlay[0].texture.tex.offset;

   for (i = 0; i < 2; i++)
   {
      if (i)
      {
         rsx_set_hw_image(rsx, NULL);
         frame_out(rsx, pixels, VIDEO_SCALE_PACK(2, 2), 1, 4, NULL, &info);
      }
      core_offset = i ? rsx->texture[rsx->tex_index].tex.offset : image.offset;
      rsx->overlay_enable  = true;
      info.widgets_active = true;
      info.statistics_show = true;
      info.stat_text       = "statistics";
      info.stat_text_len   = strlen(info.stat_text);
      fake_trace_draws = true;
      fake_draw_count = 0;
      frame_out(rsx, NULL, 0, 2, 0, NULL, &info);
      CHECK(fake_draw_count == 4 && fake_draw_trace[0] == core_offset
            && fake_draw_trace[1] == FAKE_DRAW_OSD
            && fake_draw_trace[2] == overlay_offset
            && fake_draw_trace[3] == FAKE_DRAW_WIDGET,
            "widget_layer_order: core/statistics/overlay/widgets order (%u)", i);
      fake_trace_draws = false;
      rsx->overlay_enable  = false;
      info.widgets_active = false;
      info.statistics_show = false;
      frame_out(rsx, NULL, 0, 3, 0, NULL, &info);
   }

   for (i = 0; i < 3; i++)
   {
      const char *msg = i == 2 ? "message" : NULL;
      rsx->overlay_enable  = i == 0;
      info.statistics_show = i == 1;
      fake_trace_draws = true;
      fake_draw_count = 0;
      flips = rsx_flip_calls;
      frame_out(rsx, NULL, 0, 4, 0, msg, &info);
      CHECK(fake_draw_count == 2 && fake_draw_trace[0] == core_offset
            && fake_draw_trace[1] == (i == 0 ? overlay_offset : FAKE_DRAW_OSD)
            && rsx_flip_calls == flips + 1,
            "widget_layer_order: standalone frontend layer not composed (%u)", i);
      fake_trace_draws = false;
   }

   rsx_free_overlay(rsx);
   driver_down(rsx);
   fake_hwr.context_type = RETRO_HW_CONTEXT_NONE;
   printf("widget_layer_order: ok\n");
}

/* Any frontend layer that goes away over duped frames is taken off by
 * one more present of the bare core image, then dupes skip again. */
static void test_ui_cleanup(void)
{
   static u8 pixels[4 * 4 * 2];
   video_frame_info_t info;
   rsx_t *rsx;
   unsigned i, draws, flips;

   memset(&info, 0, sizeof(info));
   rsx = driver_up();
   frame_out(rsx, pixels, VIDEO_SCALE_PACK(4, 4), 0, 8, NULL, &info);

   for (i = 0; i < 3; i++)
   {
      const char *msg = i == 0 ? "message" : NULL;
      rsx->overlay_enable  = i == 1;
      info.statistics_show = i == 2;
      frame_out(rsx, NULL, 0, 1, 0, msg, &info);
      rsx->overlay_enable  = false;
      info.statistics_show = false;

      draws = rsx_draw_calls;
      flips = rsx_flip_calls;
      frame_out(rsx, NULL, 0, 2, 0, NULL, &info);
      CHECK(rsx_draw_calls == draws + 1 && rsx_flip_calls == flips + 1,
            "ui_cleanup: removed layer left on screen (%u)", i);
      draws = rsx_draw_calls;
      flips = rsx_flip_calls;
      frame_out(rsx, NULL, 0, 3, 0, "", &info);
      CHECK(rsx_draw_calls == draws && rsx_flip_calls == flips,
            "ui_cleanup: cleanup presented more than once (%u)", i);
   }

   /* A real frame without layers clears the pending cleanup */
   frame_out(rsx, NULL, 0, 4, 0, "message", &info);
   frame_out(rsx, pixels, VIDEO_SCALE_PACK(4, 4), 5, 8, NULL, &info);
   flips = rsx_flip_calls;
   frame_out(rsx, NULL, 0, 6, 0, NULL, &info);
   CHECK(rsx_flip_calls == flips,
         "ui_cleanup: real frame did not consume pending cleanup");

   driver_down(rsx);
   printf("ui_cleanup: ok\n");
}

static void test_hw_interface(void)
{
   const struct retro_hw_render_interface *base = NULL;
   const struct retro_hw_render_interface_rsx *iface;
   struct retro_rsx_image image;
   video_frame_info_t info;
   rsx_t *rsx;
   unsigned draws, allocations, finishes;
   memset(&info, 0, sizeof(info));
   CHECK(!rsx_get_hw_render_interface(NULL, &base),
         "hw_interface: no interface without a driver");
   fake_hwr.context_type = RETRO_HW_CONTEXT_NONE;
   rsx = driver_up();
   CHECK(!rsx_get_hw_render_interface(rsx, &base),
         "hw_interface: software cores keep the software path");
   driver_down(rsx);
   fake_hwr.context_type = RETRO_HW_CONTEXT_RSX;
   rsx = driver_up();
   CHECK(rsx_get_hw_render_interface(rsx, &base),
         "hw_interface: negotiated RSX interface available");
   iface = (const struct retro_hw_render_interface_rsx*)base;
   CHECK(iface->interface_type == RETRO_HW_RENDER_INTERFACE_RSX
         && iface->interface_version == RETRO_HW_RENDER_INTERFACE_RSX_VERSION,
         "hw_interface: type and version advertised");
   CHECK(iface->context == rsx->context && iface->io_address == fake_host_addr,
         "hw_interface: frontend owns context and mapping");
   CHECK(iface->io_size == HOST_SIZE && iface->io_used >= CB_SIZE
         && iface->io_used < iface->io_size,
         "hw_interface: host mapping excludes command buffer");
   rsx->video_info.is_threaded = true;
   CHECK(!rsx_get_hw_render_interface(rsx, &base),
         "hw_interface: threaded access refused");
   image.offset = 0x10000;
   image.pitch = 512 * 4;
   image.width = 480;
   image.height = 272;
   CHECK(!iface->set_image(iface->handle, &image),
         "hw_interface: threaded image submission refused");
   rsx->video_info.is_threaded = false;
   CHECK(iface->set_image(iface->handle, &image),
         "hw_interface: core-owned texture accepted");
   allocations = rsx_alloc_calls;
   finishes = rsx_finish_calls;
   draws = rsx_draw_calls;
   frame_out(rsx, RETRO_HW_FRAME_BUFFER_VALID, VIDEO_SCALE_PACK(480, 272),
         0, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1 && rsx_alloc_calls == allocations,
         "hw_interface: GPU image displayed without allocation or CPU upload");
   CHECK(rsx_finish_calls == finishes,
         "hw_interface: handoff does not wait for the GPU");
   info.menu_st_flags     = MENU_ST_FLAG_ALIVE;
   rsx->menu_frame_enable = true;
   draws = rsx_draw_calls;
   frame_out(rsx, NULL, 0, 1, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws + 1,
         "hw_interface: core image not drawn again behind the menu");
   info.menu_st_flags     = 0;
   rsx->menu_frame_enable = false;
   image.pitch = 1;
   CHECK(!iface->set_image(iface->handle, &image),
         "hw_interface: invalid pitch rejected");
   draws = rsx_draw_calls;
   frame_out(rsx, RETRO_HW_FRAME_BUFFER_VALID, VIDEO_SCALE_PACK(480, 272),
         1, 0, NULL, &info);
   CHECK(rsx_draw_calls == draws, "hw_interface: rejected image not reused");
   image.pitch = 512 * 4;
   image.offset = UINT32_MAX - 128;
   CHECK(!iface->set_image(iface->handle, &image),
         "hw_interface: overflowing local-memory range rejected");
   CHECK(iface->set_image(iface->handle, NULL),
         "hw_interface: cached image released");
   driver_down(rsx);
   fake_hwr.context_type = RETRO_HW_CONTEXT_NONE;
   printf("hw_interface: ok\n");
}

static void test_hw_frame_state(void)
{
   uint16_t pixels[4] = { 0, 0, 0, 0 };
   video_frame_info_t info;
   rsx_t *rsx;
   unsigned calls, draws;
   memset(&info, 0, sizeof(info));
   fake_hwr.context_type = RETRO_HW_CONTEXT_RSX;
   rsx = driver_up();

   rsx_depth_test_enable = GCM_TRUE;
   calls = rsx_depth_test_calls;
   frame_out(rsx, RETRO_HW_FRAME_BUFFER_VALID, 0, 0, 0, NULL, &info);
   CHECK(rsx_depth_test_calls == calls + 1
         && rsx_depth_test_enable == GCM_FALSE,
         "hw_frame_state: hardware frame restores frontend state");

   rsx_depth_test_enable = GCM_TRUE;
   calls = rsx_depth_test_calls;
   draws = rsx_draw_calls;
   frame_out(rsx, pixels, VIDEO_SCALE_PACK(2, 2), 1, 4, NULL, &info);
   CHECK(rsx_depth_test_calls == calls + 1
         && rsx_depth_test_enable == GCM_FALSE
         && rsx_draw_calls == draws + 1,
         "hw_frame_state: software fallback restores frontend state");

   rsx_depth_test_enable = GCM_TRUE;
   calls = rsx_depth_test_calls;
   frame_out(rsx, NULL, 0, 2, 0, NULL, &info);
   CHECK(rsx_depth_test_calls == calls
         && rsx_depth_test_enable == GCM_TRUE,
         "hw_frame_state: duplicate frame does not reset state");

   /* A dupe with the menu on top draws, so it must not inherit the
    * core's state either. */
   info.menu_st_flags     = MENU_ST_FLAG_ALIVE;
   rsx->menu_frame_enable = true;
   rsx_depth_test_enable  = GCM_TRUE;
   calls = rsx_depth_test_calls;
   frame_out(rsx, NULL, 0, 3, 0, NULL, &info);
   CHECK(rsx_depth_test_calls == calls + 1
         && rsx_depth_test_enable == GCM_FALSE,
         "hw_frame_state: duplicate frame under the menu restores frontend state");
   rsx->menu_frame_enable = false;
   info.menu_st_flags     = 0;

   driver_down(rsx);
   fake_hwr.context_type = RETRO_HW_CONTEXT_NONE;
   printf("hw_frame_state: ok\n");
}

/* Retired memory is fenced once at the next frame and freed when the
 * GPU passes it, never waited for. */
static void test_hw_retirement(void)
{
   const struct retro_hw_render_interface *base = NULL;
   const struct retro_hw_render_interface_rsx *iface;
   video_frame_info_t info;
   rsx_t *rsx;
   void *memory;
   unsigned live, finishes;
   memset(&info, 0, sizeof(info));
   fake_hwr.context_type = RETRO_HW_CONTEXT_RSX;
   rsx = driver_up();
   CHECK(rsx_get_hw_render_interface(rsx, &base),
         "hw_retirement: interface available");
   iface = (const struct retro_hw_render_interface_rsx*)base;
   CHECK(iface->retire_memory != NULL,
         "hw_retirement: retirement callback advertised");
   memory   = rsxMemalign(128, 128);
   live     = rsx_live();
   finishes = rsx_finish_calls;
   fake_defer_backend = true;
   CHECK(iface->retire_memory(iface->handle, memory),
         "hw_retirement: allocation ownership transferred");
   frame_out(rsx, NULL, 0, 0, 0, NULL, &info);
   rsx_collect_retired_memory();
   CHECK(rsx_live() == live && rsx_finish_calls == finishes,
         "hw_retirement: pending GPU memory preserved without waiting");
   free(rsx->white_texture);
   free(rsx);
   CHECK(rsx_retired_memory_tail - rsx_retired_memory_head == 1,
         "hw_retirement: survives driver teardown");
   fake_labels[RSX_RETIRED_MEMORY_LABEL] = rsx_retired_memory_serial;
   rsx_collect_retired_memory();
   CHECK(rsx_retired_memory_tail == rsx_retired_memory_head,
         "hw_retirement: completed allocation freed");
   rsx_release_all();
   fake_defer_backend = false;
   fake_hwr.context_type = RETRO_HW_CONTEXT_NONE;
   printf("hw_retirement: ok\n");
}

int main(int argc, char **argv)
{
   static const struct
   {
      const char *name;
      void (*run)(void);
   } tests[] = {
      { "widget_dupe_frame", test_widget_dupe_frame },
      { "widget_visibility", test_widget_visibility },
      { "ui_dupe_pacing", test_ui_dupe_pacing },
      { "bare_dupe_pacing", test_bare_dupe_pacing },
      { "flip_latency", test_flip_latency },
      { "dupe_keeps_image", test_dupe_keeps_image },
      { "widget_layer_order", test_widget_layer_order },
      { "ui_cleanup", test_ui_cleanup },
      { "hw_interface", test_hw_interface },
      { "hw_frame_state", test_hw_frame_state },
      { "hw_retirement", test_hw_retirement },
      { "texture_grow",  test_texture_grow  },
      { "texture_fail",  test_texture_fail  },
      { "frame_fail",    test_frame_fail    },
      { "lent_part",     test_lent_part     },
      { "redraw",        test_redraw        },
      { "init_sweep",    test_init_sweep    },
      { "font_sweep",    test_font_sweep    },
      { "overlay_sweep", test_overlay_sweep },
      { "menu_vertices", test_menu_vertices },
      { "font_vertices", test_font_vertices },
      { "native_menu_frame", test_native_menu_frame },
      { "menu_frame_vertices", test_menu_frame_vertices },
      { "font_queue", test_font_queue },
      { "font_batches", test_font_batches },
      { "menu_dupe_frame", test_menu_dupe_frame },
   };
   unsigned i;

   /* One test by name, or all of them */
   for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
      if (argc < 2 || !strcmp(argv[1], tests[i].name))
         tests[i].run();
   free(fake_host_addr);
   if (failures)
   {
      fprintf(stderr, "%d failure(s)\n", failures);
      return 1;
   }
   printf("rsx_alloc: all passed\n");
   return 0;
}
