/* The deko3d video driver, as gfx/drivers/deko3d.c ships, against the
 * deko3d and libnx stand-in headers and a model of the device: memory
 * blocks are host memory, command buffers record what they are asked
 * to do, and the GPU finishes a submission only when the test lets it,
 * so a frame can be held in flight.
 *
 * Lanes: init and teardown leaving nothing behind; the core's frame
 * copied once into a ring slot and read in place from a lent
 * framebuffer, blitted flipped into the viewport, and duped; textures
 * written where they are sampled, updated in place, dropped while a
 * frame in flight samples them, and lent; the menu's quads sampled
 * upright; text from an atlas that keeps its cells for frames in
 * flight; RGUI rendered into a lent slot and into the threaded
 * wrapper's menu memory, sampled from there; one wait a frame, on the
 * next slot; the threaded ring's fence; and the menu's effects - their
 * programs, blends, uniforms and meshes, and the menu drawn after them.
 *
 * Built twice: for the Switch, whose deko3d shows a lower-left origin's
 * images flipped, and for the Switch 2 (__SWITCH2__), whose drako3d shows
 * every image as it is. The device's origin is the upper left on both. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/* DkViewport has fields of these names */
#ifdef _WIN32
#include <windows.h>
#undef near
#undef far
#endif

#include "../../../gfx/drivers/deko3d.c"
#include "../matrix_reference.h"
#include "../../../menu/drivers/xmb_effects.h"

#ifdef __SWITCH2__
#define PANEL_W 1920
#define PANEL_H 1080
#else
#define PANEL_W 1280
#define PANEL_H 720
#endif

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; \
   printf("[FAIL] " __VA_ARGS__); printf("\n"); } } while (0)

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }

/* --- the device ------------------------------------------------------ */

struct DkDevice_T { int dummy; };
struct DkMemBlock_T { uint8_t *cpu; uint32_t size; uint32_t flags; unsigned flushes; };
struct DkSwapchain_T { int slot; unsigned images; };
struct DkQueue_T { int dummy; };

enum { OP_DRAW = 1, OP_BLIT, OP_CLEAR, OP_BARRIER, OP_SIGNAL };
typedef struct
{
   int      kind;
   unsigned count;
   DkResHandle handle;
   float    vtx[6 * 8];
   DkImage  src;
   DkImageRect sr, dr;
   uint32_t flags;
   DkFence *fence;
   /* A draw's pipeline: its programs' DKSH, vertex layout, blend and
    * the uniforms each stage reads */
   const void *vs, *fs;
   DkGpuAddr vbo;
   uint32_t stride, attribs, vbo_size;
   DkBlendState blend;
   bool     blend_on;
   float    ubo_v[204], ubo_f[204];
   uint32_t ubo_v_size, ubo_f_size;
   DkViewport vp;
   DkScissor  sc;
   DkVtxAttribState attr[3];
   DkGpuAddr ibo;
   int       prim;
   int       tex_stage;
} op_t;

#define MAX_OPS 512
struct DkCmdBuf_T { op_t ops[MAX_OPS]; unsigned n; DkGpuAddr vbo; uint32_t vbo_size; };

static struct DkDevice_T the_device;
static struct DkQueue_T  the_queue;
static unsigned blocks_live, blocking_waits;
static uint64_t submitted, completed;
static bool     auto_complete = true;
static unsigned presents;
static op_t     last_draw, last_blit;
static unsigned draws, blits;

static bool lower_left;

#ifdef __SWITCH2__
/* drako3d's hold on the GPU: opened by the first device, and let go of by
 * what it leaves to atexit, once there is no device; and the window's
 * layer, which holds the root session until it is released */
static unsigned lib_devices, lib_opened;
static bool lib_open, layer_open;
static void lib_at_exit(void)
{
   if (lib_open && !lib_devices)
      lib_open = false;
}
Result nwindowReleaseVi2Layer(NWindow *nw)
{
   (void)nw;
   CHECK(!lib_open, "the layer goes before drako3d's sessions");
   layer_open = false;
   return 0;
}
#endif

DkDevice dkDeviceCreate(DkDeviceMaker const *m)
{
#ifdef __SWITCH2__
   if (!lib_open)
   {
      /* one session of the service, and one registration, a root */
      CHECK(!layer_open, "the GPU opened again on the same root");
      lib_open = true;
      lib_opened++;
      atexit(lib_at_exit);
   }
   lib_devices++;
#endif
   lower_left = (m->flags & DkDeviceFlags_OriginLowerLeft) != 0;
   if (lower_left)
   {
      printf("[FAIL] the origin is the lower left: libretro_deko3d.h\n");
      failures++;
   }
   return &the_device;
}

/* Where on the panel, from its top, a span of image rows is seen */
static int seen_at(int row, int h)
{
#ifndef __SWITCH2__
   if (lower_left)
      return PANEL_H - row - h;
#endif
   return row;
}
/* Whether row 0 of what is written there is seen at its bottom */
static bool seen_flipped(void)
{
   return seen_at(0, 1) != 0;
}
void dkDeviceDestroy(DkDevice d)
{
   (void)d;
#ifdef __SWITCH2__
   lib_devices--;
#endif
}

DkMemBlock dkMemBlockCreate(DkMemBlockMaker const *m)
{
   DkMemBlock b = (DkMemBlock)calloc(1, sizeof(*b));
   if (m->size % DK_MEMBLOCK_ALIGNMENT)
      failures++;
   b->cpu   = (uint8_t*)calloc(1, m->size);
   b->size  = m->size;
   b->flags = m->flags;
   blocks_live++;
   return b;
}
void dkMemBlockDestroy(DkMemBlock b)
{
   if (!b)
      return;
   free(b->cpu);
   free(b);
   blocks_live--;
}
void     *dkMemBlockGetCpuAddr(DkMemBlock b) { return b->cpu; }
DkGpuAddr dkMemBlockGetGpuAddr(DkMemBlock b) { return (DkGpuAddr)(uintptr_t)b->cpu; }
DkResult  dkMemBlockFlushCpuCache(DkMemBlock b, uint32_t off, uint32_t size)
{
   CHECK(off + size <= b->size, "flush past its block");
   CHECK(b->flags & DkMemBlockFlags_CpuCached, "flush of an uncached block");
   b->flushes++;
   return DkResult_Success;
}

DkResult dkFenceWait(DkFence *f, int64_t timeout)
{
   if (!f->valid || f->serial <= completed)
      return DkResult_Success;
   if (!timeout)
      return DkResult_Timeout;
   blocking_waits++;
   completed = f->serial;
   return DkResult_Success;
}

DkCmdBuf dkCmdBufCreate(DkCmdBufMaker const *m) { (void)m; return (DkCmdBuf)calloc(1, sizeof(struct DkCmdBuf_T)); }
void     dkCmdBufDestroy(DkCmdBuf c) { free(c); }
void     dkCmdBufAddMemory(DkCmdBuf c, DkMemBlock m, uint32_t o, uint32_t s) { (void)c; (void)m; (void)o; (void)s; }
DkCmdList dkCmdBufFinishList(DkCmdBuf c) { return (DkCmdList)c; }
void     dkCmdBufClear(DkCmdBuf c) { c->n = 0; }
static op_t *push(DkCmdBuf c, int kind)
{
   op_t *o;
   if (c->n >= MAX_OPS)
   {
      failures++;
      c->n = 0;
   }
   o = &c->ops[c->n++];
   memset(o, 0, sizeof(*o));
   o->kind = kind;
   return o;
}
/* The fence is the 3D engine's, which waits for the 2D one at a full
 * barrier alone */
static bool blit_open;
void dkCmdBufSignalFence(DkCmdBuf c, DkFence *f, bool flush)
{
   (void)flush;
   CHECK(!blit_open, "a fence behind a blit with no full barrier");
   push(c, OP_SIGNAL)->fence = f;
}
void dkCmdBufBarrier(DkCmdBuf c, DkBarrier m, uint32_t fl)
{
   if (m == DkBarrier_Full)
      blit_open = false;
   push(c, OP_BARRIER)->flags = fl;
}
/* The pipeline state draws are recorded with */
static const void *cur_vs, *cur_fs;
static uint32_t cur_stride, cur_attribs;
static DkVtxAttribState cur_attr[3];
static DkGpuAddr cur_ibo;
static int tex_stage;
static DkBlendState cur_blend;
static bool cur_blend_on;
static DkBufExtents cur_ubo[5];
void dkCmdBufBindShaders(DkCmdBuf c, uint32_t s, DkShader const *const sh[], uint32_t n)
{
   (void)c; (void)s;
   if (n == 2)
   {
      cur_vs = sh[0]->control;
      cur_fs = sh[1]->control;
   }
   else
      failures++;
}
void dkCmdBufBindUniformBuffers(DkCmdBuf c, DkStage s, uint32_t f, DkBufExtents const b[], uint32_t n)
{
   (void)c;
   if (f == 0 && n == 1 && (unsigned)s < 5)
      cur_ubo[s] = b[0];
}
static DkResHandle bound_tex;
void dkCmdBufBindTextures(DkCmdBuf c, DkStage s, uint32_t f, DkResHandle const h[], uint32_t n) { (void)c; (void)f; (void)n; bound_tex = h[0]; tex_stage = (int)s; }
void dkCmdBufBindImageDescriptorSet(DkCmdBuf c, DkGpuAddr a, uint32_t n) { (void)c; (void)a; (void)n; }
void dkCmdBufBindSamplerDescriptorSet(DkCmdBuf c, DkGpuAddr a, uint32_t n) { (void)c; (void)a; (void)n; }
void dkCmdBufBindRenderTargets(DkCmdBuf c, DkImageView const *const t[], uint32_t n, DkImageView const *d) { (void)c; (void)t; (void)n; (void)d; }
void dkCmdBufBindRasterizerState(DkCmdBuf c, DkRasterizerState const *s) { (void)c; (void)s; }
void dkCmdBufBindColorState(DkCmdBuf c, DkColorState const *s) { (void)c; cur_blend_on = (s->blendEnableMask & 1) != 0; }
void dkCmdBufBindColorWriteState(DkCmdBuf c, DkColorWriteState const *s) { (void)c; (void)s; }
void dkCmdBufBindBlendStates(DkCmdBuf c, uint32_t f, DkBlendState const s[], uint32_t n) { (void)c; (void)f; (void)n; cur_blend = s[0]; }
void dkCmdBufBindDepthStencilState(DkCmdBuf c, DkDepthStencilState const *s) { (void)c; (void)s; }
void dkCmdBufBindVtxAttribState(DkCmdBuf c, DkVtxAttribState const a[], uint32_t n) { (void)c; cur_attribs = n; memcpy(cur_attr, a, MIN(n, 3) * sizeof(*a)); }
void dkCmdBufBindVtxBufferState(DkCmdBuf c, DkVtxBufferState const b[], uint32_t n) { (void)c; (void)n; cur_stride = b[0].stride; }
void dkCmdBufBindVtxBuffers(DkCmdBuf c, uint32_t f, DkBufExtents const b[], uint32_t n) { (void)f; (void)n; c->vbo = b[0].addr; c->vbo_size = b[0].size; }
static DkViewport cur_vp;
static DkScissor  cur_sc;
void dkCmdBufSetViewports(DkCmdBuf c, uint32_t f, DkViewport const v[], uint32_t n) { (void)c; (void)f; (void)n; cur_vp = v[0]; }
void dkCmdBufSetScissors(DkCmdBuf c, uint32_t f, DkScissor const s[], uint32_t n) { (void)c; (void)f; (void)n; cur_sc = s[0]; }
void dkCmdBufClearColor(DkCmdBuf c, uint32_t t, uint32_t m, const void *d) { (void)t; (void)m; (void)d; push(c, OP_CLEAR); }
void dkCmdBufDraw(DkCmdBuf c, DkPrimitive p, uint32_t n, uint32_t i, uint32_t fv, uint32_t fi)
{
   op_t *o = push(c, OP_DRAW);
   (void)i; (void)fv; (void)fi;
   o->prim   = (int)p;
   o->count  = n;
   o->tex_stage = tex_stage;
   memcpy(o->attr, cur_attr, sizeof(o->attr));
   o->handle = bound_tex;
   memcpy(o->vtx, (const void*)(uintptr_t)c->vbo,
         MIN(sizeof(float) * 8 * (n < 6 ? n : 6), c->vbo_size));
   o->vs       = cur_vs;
   o->fs       = cur_fs;
   o->vbo      = c->vbo;
   o->vbo_size = c->vbo_size;
   o->stride   = cur_stride;
   o->attribs  = cur_attribs;
   o->blend    = cur_blend;
   o->blend_on = cur_blend_on;
   o->vp       = cur_vp;
   o->sc       = cur_sc;
   o->ubo_v_size = cur_ubo[DkStage_Vertex].size;
   o->ubo_f_size = cur_ubo[DkStage_Fragment].size;
   if (cur_ubo[DkStage_Vertex].size >= sizeof(o->ubo_v))
      memcpy(o->ubo_v, (const void*)(uintptr_t)cur_ubo[DkStage_Vertex].addr,
            sizeof(o->ubo_v));
   if (cur_ubo[DkStage_Fragment].size >= sizeof(o->ubo_f))
      memcpy(o->ubo_f, (const void*)(uintptr_t)cur_ubo[DkStage_Fragment].addr,
            sizeof(o->ubo_f));
   last_draw = *o;
   draws++;
}
void dkCmdBufBindIdxBuffer(DkCmdBuf c, DkIdxFormat f, DkGpuAddr a) { (void)c; (void)f; cur_ibo = a; }
void dkCmdBufDrawIndexed(DkCmdBuf c, DkPrimitive p, uint32_t n, uint32_t i,
      uint32_t fx, int32_t vo, uint32_t fi)
{
   (void)fx; (void)vo;
   dkCmdBufDraw(c, p, n, i, 0, fi);
   last_draw.ibo = cur_ibo;
}
/* Into the buffer, in order with the draws: the model runs them as
 * they are recorded */
void dkCmdBufPushConstants(DkCmdBuf c, DkGpuAddr a, uint32_t s, uint32_t o, uint32_t n, const void *d)
{
   (void)c;
   if (o + n > s)
      failures++;
   else
      memcpy((uint8_t*)(uintptr_t)a + o, d, n);
}
void dkCmdBufBlitImage(DkCmdBuf c, DkImageView const *sv, DkImageRect const *sr,
      DkImageView const *dv, DkImageRect const *dr, uint32_t flags, uint32_t factor)
{
   op_t *o = push(c, OP_BLIT);
   blit_open = true;
   (void)dv; (void)factor;
   o->src   = *sv->pImage;
   o->sr    = *sr;
   o->dr    = *dr;
   o->flags = flags;
   last_blit = *o;
   blits++;
}

static uint32_t warp_scratch;
DkQueue dkQueueCreate(DkQueueMaker const *m)
{
   CHECK(!(m->perWarpScratchMemorySize % 2048), "scratch memory drako3d rounds down");
   warp_scratch = m->perWarpScratchMemorySize;
   return &the_queue;
}
void    dkQueueDestroy(DkQueue q) { (void)q; }
void    dkQueueWaitFence(DkQueue q, DkFence *f) { (void)q; (void)f; }
void    dkQueueSubmitCommands(DkQueue q, DkCmdList l)
{
   DkCmdBuf c = (DkCmdBuf)l;
   unsigned i;
   (void)q;
   for (i = 0; i < c->n; i++)
      if (c->ops[i].kind == OP_SIGNAL)
      {
         c->ops[i].fence->serial = ++submitted;
         c->ops[i].fence->valid  = 1;
      }
   if (auto_complete)
      completed = submitted;
}
void dkQueueWaitIdle(DkQueue q) { (void)q; completed = submitted; }
int  dkQueueAcquireImage(DkQueue q, DkSwapchain s) { (void)q; s->slot = (s->slot + 1) % (int)s->images; return s->slot; }
void dkQueuePresentImage(DkQueue q, DkSwapchain s, int slot) { (void)q; (void)s; (void)slot; presents++; }

void dkShaderInitialize(DkShader *s, DkShaderMaker const *m)
{
   /* The header names where the program's own is, whose sixth word is the
    * scratch memory a warp of it needs */
   uint32_t at, need;
   memcpy(&at, (const uint8_t*)m->control + 16, sizeof(at));
   memcpy(&need, (const uint8_t*)m->control + at + 20, sizeof(need));
   CHECK(need <= warp_scratch, "a shader needs more scratch memory than the queue has");
   s->control = m->control;
   s->code    = m->codeMem;
   s->offset  = m->codeOffset;
}
void dkImageLayoutInitialize(DkImageLayout *l, DkImageLayoutMaker const *m)
{
   l->maker = *m;
   if ((m->flags & DkImageFlags_PitchLinear) && (m->pitchStride % DK_IMAGE_LINEAR_STRIDE_ALIGNMENT))
      failures++;
}
uint64_t dkImageLayoutGetSize(DkImageLayout const *l) { return (uint64_t)l->maker.dimensions[0] * l->maker.dimensions[1] * 4; }
void dkImageInitialize(DkImage *i, DkImageLayout const *l, DkMemBlock m, uint32_t off)
{
   i->layout = *l;
   i->mem    = m;
   i->offset = off;
   if ((l->maker.flags & DkImageFlags_PitchLinear) && (off % DK_IMAGE_LINEAR_STRIDE_ALIGNMENT))
      failures++;
}
void dkImageDescriptorInitialize(DkImageDescriptor *d, DkImageView const *v, bool a, bool b)
{
   (void)a; (void)b;
   d->image = *v->pImage;
   memcpy(d->swizzle, v->swizzle, sizeof(d->swizzle));
}
void dkSamplerDescriptorInitialize(DkSamplerDescriptor *d, DkSampler const *s) { d->sampler = *s; }

DkSwapchain dkSwapchainCreate(DkSwapchainMaker const *m)
{
   DkSwapchain s = (DkSwapchain)calloc(1, sizeof(*s));
   s->images     = m->numImages;
   s->slot       = -1;
#ifdef __SWITCH2__
   layer_open    = true;
#endif
   return s;
}
void dkSwapchainDestroy(DkSwapchain s) { free(s); }
void dkSwapchainSetSwapInterval(DkSwapchain s, uint32_t i) { (void)s; (void)i; }

/* --- the console and the frontend ------------------------------------- */

NWindow *nwindowGetDefault(void) { return (NWindow*)&the_device; }
Result nwindowSetDimensions(NWindow *nw, u32 w, u32 h) { (void)nw; (void)w; (void)h; return 0; }
AppletOperationMode appletGetOperationMode(void) { return AppletOperationMode_Handheld; }

static settings_t the_settings;
settings_t *config_get_ptr(void) { return &the_settings; }
static struct retro_hw_render_callback hwr;
struct retro_hw_render_callback *video_driver_get_hw_context(void) { return &hwr; }
bool video_context_driver_set(const gfx_ctx_driver_t *d) { (void)d; return true; }
void input_driver_video_window(enum input_window_kind w, void *d) { (void)w; (void)d; }
void video_driver_set_output_dims(unsigned dims) { (void)dims; }
void video_driver_cached_frame_retire(void) { }
/* Under the wrapper no frame is kept: its buffers are filled again */
static bool wrapper;
bool video_driver_thread_wrapper_active(void) { return wrapper; }
/* A viewport of the user's, bottom-up; the whole surface without one */
static unsigned user_vp_pos, user_vp_dims;
void video_driver_update_viewport(struct video_viewport *vp, bool f, bool k, bool y)
{
   (void)f; (void)k;
   CHECK(!y, "a top-down viewport asked for");
   vp->pos  = user_vp_dims ? user_vp_pos  : VIDEO_POS_PACK(0, 0);
   vp->dims = user_vp_dims ? user_vp_dims : vp->full_dims;
}
bool switch_ctx_get_metrics(void *data, enum display_metric_types type,
      float *value) { (void)data; (void)type; *value = 100.0f; return true; }
static void (*menu_draws)(dk3d_t *dk);
static dk3d_t *cur;
void menu_driver_frame(bool alive, video_frame_info_t *vi) { (void)alive; (void)vi; if (menu_draws) menu_draws(cur); }

/* A font of one 4x4 glyph at (8, 0) of a 16x8 atlas */
static uint8_t atlas_px[16 * 8];
static struct font_atlas atlas;
static struct font_glyph glyph;
static struct font_line_metrics metrics = { 8.0f, 6.0f, 2.0f };
static void *fake_init(uint8_t *d, size_t l, unsigned f, float s,
      enum font_atlas_format fmt) { (void)d; (void)l; (void)f; (void)s; (void)fmt; return &atlas; }
static struct font_atlas *fake_atlas(void *d) { (void)d; return &atlas; }
static const struct font_glyph *fake_glyph(void *d, uint32_t c)
{
   (void)d;
   if (c != '?' && !atlas_px[8])
   {
      unsigned x, y;
      for (y = 0; y < 4; y++)
         for (x = 0; x < 4; x++)
            atlas_px[y * 16 + 8 + x] = 200;
      atlas.dirty = true;
   }
   return &glyph;
}
static void fake_free(void *d) { (void)d; }
static void fake_metrics(void *d, struct font_line_metrics **m) { (void)d; *m = &metrics; }
static const font_renderer_driver_t fake_font = {
   fake_init, fake_atlas, fake_glyph, fake_free, NULL, "fake", fake_metrics
};
int font_renderer_create_with_preload(const font_renderer_driver_t **drv,
      void **handle, const char *path, unsigned size,
      enum font_atlas_format fmt, bool preload_ascii)
{
   if (preload_ascii)
      return 0;
   (void)path; (void)size; (void)fmt;
   memset(atlas_px, 0, sizeof(atlas_px));
   memset(&atlas, 0, sizeof(atlas));
   atlas.buffer    = atlas_px;
   atlas.width     = 16;
   atlas.height    = 8;
   atlas.dirty     = false;
   atlas.dirty_xy0 = VIDEO_SCALE_PACK(0, 0);
   atlas.dirty_xy1 = VIDEO_SCALE_PACK(16, 8);
   glyph.dims          = VIDEO_SCALE_PACK(4, 4);
   glyph.atlas_pos     = VIDEO_SCALE_PACK(8, 0);
   glyph.draw_offset_y = -4;
   glyph.advance_x     = 5;
   *drv    = &fake_font;
   *handle = &atlas;
   return 1;
}
uint32_t utf8_walk(const char **s) { return (uint32_t)(unsigned char)*(*s)++; }
static font_params_resolved_t next_rp;
void font_driver_resolve_params(const struct font_params *p, font_params_resolved_t *o) { (void)p; *o = next_rp; }
static void *the_font;
void font_driver_render_msg(void *data, const char *msg, size_t len,
      const struct font_params *params, void *font_data)
{
   (void)font_data;
   dk3d_font_render_msg(data, the_font, msg, len, params);
}

/* --- helpers ------------------------------------------------------------ */

static video_frame_info_t vfi;
static const video_poke_interface_t *poke;
static uint8_t core_frame[320 * 240 * 4];

static dk3d_t *driver_new(unsigned w, unsigned h, bool rgb32)
{
   video_info_t info;
   dk3d_t *dk;
   memset(&info, 0, sizeof(info));
   info.dims  = VIDEO_SCALE_PACK(w, h);
   info.rgb32 = rgb32;
   info.vsync = true;
   the_settings.uints.video_max_swapchain_images = 3;
   dk = (dk3d_t*)video_deko3d.init(&info);
   video_deko3d.poke_interface(dk, &poke);
   cur      = dk;
   the_font = dk3d_font_init(dk, NULL, 16.0f, false);
   return dk;
}

static void driver_free(dk3d_t *dk)
{
   dk3d_font_free(the_font, false);
   the_font = NULL;
   video_deko3d.free(dk);
}

static void frame(dk3d_t *dk, const void *data, unsigned w, unsigned h,
      unsigned pitch)
{
   video_deko3d.frame(dk, data, data ? VIDEO_SCALE_PACK(w, h) : 0, 1,
         pitch, NULL, &vfi);
}

/* The texel the blit source holds at (x, y), in its own format */
static uint32_t src_texel(const DkImage *img, unsigned x, unsigned y)
{
   const uint8_t *p = img->mem->cpu + img->offset
      + (size_t)y * img->layout.maker.pitchStride;
   return img->layout.maker.format == DkImageFormat_BGR565_Unorm
      ? ((const uint16_t*)p)[x] : ((const uint32_t*)p)[x];
}

/* --- lanes --------------------------------------------------------------- */

static void lane_init(void)
{
   dk3d_t *dk = driver_new(256, 224, true);
   CHECK(dk && dk->num_frames == 2 && dk->num_swapchain == 3,
         "%u frames over %u images", dk ? dk->num_frames : 0,
         dk ? dk->num_swapchain : 0);
   CHECK(dk->sc_images[0].layout.maker.dimensions[0] == PANEL_W
         && (dk->sc_images[0].layout.maker.flags & DkImageFlags_UsagePresent)
         && (dk->sc_images[0].layout.maker.flags & DkImageFlags_Usage2DEngine),
         "swapchain images");
   /* The generated DKSH: control sections kept, code where the shaders
    * name it */
   CHECK(dk->shaders[DK3D_SHADER_MENU_V].control == DK3D_MENU_VSH
         && dk->shaders[DK3D_SHADER_MENU_F].control == DK3D_MENU_FSH
         && !memcmp(dk->shader_mem->cpu + dk->shaders[DK3D_SHADER_MENU_V].offset,
               DK3D_MENU_VSH + 256, 512)
         && !memcmp(dk->shader_mem->cpu + dk->shaders[DK3D_SHADER_MENU_F].offset,
               DK3D_MENU_FSH + 256, 512)
         && dk->shaders[DK3D_SHADER_MENU_F].offset + 512 + DK_SHADER_CODE_UNUSABLE_SIZE
            <= dk->shader_mem->size,
         "the menu shaders not loaded from the generated DKSH");
   driver_free(dk);
   CHECK(!blocks_live, "%u memory blocks left at free", blocks_live);
   printf("[pass] init and teardown\n");
}

static void lane_frame(void)
{
   struct retro_framebuffer fb;
   unsigned x, y;
   dk3d_t *dk = driver_new(256, 224, true);
   for (y = 0; y < 224; y++)
      for (x = 0; x < 256; x++)
         ((uint32_t*)core_frame)[y * 256 + x] = (x << 16) | (y << 8) | 7;
   frame(dk, core_frame, 256, 224, 1024);
   CHECK(blits == 1 && last_blit.src.layout.maker.format == DkImageFormat_BGRX8_Unorm
         && (last_blit.src.layout.maker.flags & DkImageFlags_PitchLinear)
         && !(last_blit.flags & DkBlitFlag_FlipY) == !seen_flipped(),
         "the frame's blit: format %d, flags %x", last_blit.src.layout.maker.format,
         last_blit.flags);
   CHECK(src_texel(&last_blit.src, 100, 50) == ((100u << 16) | (50u << 8) | 7),
         "the ring slot holds %08x", src_texel(&last_blit.src, 100, 50));
   CHECK(last_blit.dr.width == PANEL_W && last_blit.dr.height == PANEL_H,
         "blitted into %ux%u", last_blit.dr.width, last_blit.dr.height);
   /* A dupe blits the same source again */
   frame(dk, NULL, 0, 0, 0);
   CHECK(blits == 2 && src_texel(&last_blit.src, 100, 50)
         == ((100u << 16) | (50u << 8) | 7), "a dupe lost the frame");
   /* A lent framebuffer: the blit reads it where the core wrote it */
   memset(&fb, 0, sizeof(fb));
   fb.width  = 256;
   fb.height = 224;
   CHECK(poke->get_current_software_framebuffer(dk, &fb), "nothing lent");
   CHECK(fb.memory_flags == RETRO_MEMORY_TYPE_CACHED && !(fb.pitch % 32),
         "lent with pitch %u", (unsigned)fb.pitch);
   ((uint32_t*)fb.data)[0] = 0x00abcdefu;
   frame(dk, fb.data, 256, 224, fb.pitch);
   CHECK(last_blit.src.mem->cpu + last_blit.src.offset == (uint8_t*)fb.data,
         "the lent framebuffer was copied");
   /* The cached frame redrawn: from the slot it is in, unless it is a
    * new frame or the wrapper's */
   ((uint32_t*)core_frame)[0] = 1;
   frame(dk, core_frame, 256, 224, 1024);
   ((uint32_t*)core_frame)[0] = 2;
   vfi.frame_repeat = true;
   frame(dk, core_frame, 256, 224, 1024);
   CHECK(src_texel(&last_blit.src, 0, 0) == 1, "a redraw copied the frame");
   vfi.frame_repeat = false;
   frame(dk, core_frame, 256, 224, 1024);
   CHECK(src_texel(&last_blit.src, 0, 0) == 2, "a new frame was not copied");
   wrapper = true;
   frame(dk, core_frame, 256, 224, 1024);
   ((uint32_t*)core_frame)[0] = 3;
   vfi.frame_repeat = true;
   frame(dk, core_frame, 256, 224, 1024);
   CHECK(src_texel(&last_blit.src, 0, 0) == 3, "kept under the wrapper");
   vfi.frame_repeat = false;
   wrapper = false;
   driver_free(dk);
   blits = 0;
   printf("[pass] the core's frame: copied once, lent, duped, redrawn, upright\n");
}

static void lane_textures(void)
{
   struct texture_image img, upd;
   uint32_t px[8 * 4], px2[8 * 4];
   unsigned i, blocks;
   size_t pitch = 0;
   dk3d_tex_t *t;
   uintptr_t id;
   void *lent;
   dk3d_t *dk = driver_new(256, 224, true);
   for (i = 0; i < 32; i++)
   {
      px[i]  = 0xff000000u | i;
      px2[i] = 0x80000000u | i;
   }
   memset(&img, 0, sizeof(img));
   img.pixels = px;
   img.width  = 8;
   img.height = 4;
   blocks     = blocks_live;
   id         = poke->load_texture(dk, &img, false, TEXTURE_FILTER_LINEAR);
   t          = (dk3d_tex_t*)id;
   CHECK(t && t->pitch == 32 && ((uint32_t*)(t->cpu + 3 * t->pitch))[5] == px[29],
         "texture not written where it is sampled");
   CHECK(dk->desc_cpu[t->desc].image.layout.maker.flags & DkImageFlags_PitchLinear,
         "texture's descriptor not the pitch-linear image");
   CHECK(blocks_live <= blocks + 1, "a texture load took %u blocks",
         blocks_live - blocks);

   /* Drawn by a frame the GPU has not finished: an update is dropped */
   auto_complete = false;
   menu_draws    = NULL;
   upd           = img;
   upd.pixels    = px2;
   t->use_serial = dk->serial + 1;
   frame(dk, NULL, 0, 0, 0);
   CHECK(poke->update_texture(dk, id, &upd, false) == VIDEO_TEXTURE_UPDATE_DROPPED,
         "updated under a frame in flight");
   completed     = submitted;
   auto_complete = true;
   CHECK(poke->update_texture(dk, id, &upd, false) == VIDEO_TEXTURE_UPDATE_DONE
         && ((uint32_t*)t->cpu)[0] == px2[0], "not updated in place once idle");

   /* Lent: the producer writes the texture's memory; nothing else does */
   CHECK(poke->texture_lend_ready(dk, id, 0), "lend never ready");
   lent = poke->texture_lend(dk, id, 0, 32, &pitch);
   CHECK(lent == t->cpu && pitch == t->pitch, "lent %p, not the texture", lent);
   CHECK(poke->update_texture(dk, id, &img, false) == VIDEO_TEXTURE_UPDATE_DROPPED,
         "an update from elsewhere wrote the lent slot");
   upd.pixels = lent;
   CHECK(poke->update_texture(dk, id, &upd, false) == VIDEO_TEXTURE_UPDATE_DONE,
         "an update from the lent slot refused");
   poke->unload_texture(dk, false, id);
   driver_free(dk);
   CHECK(!blocks_live, "%u blocks left", blocks_live);
   printf("[pass] textures: written in place, updated, dropped in flight, lent\n");
}

static uintptr_t quad_tex;
static void draws_quad(dk3d_t *dk)
{
   gfx_display_ctx_draw_t d;
   struct video_coords c;
   memset(&d, 0, sizeof(d));
   memset(&c, 0, sizeof(c));
   c.vertices = 4;
   d.coords   = &c;
   d.texture  = quad_tex;
   d.dims     = VIDEO_SCALE_PACK(64, 64);
   d.pos      = VIDEO_POS_PACK(10, 10);
   gfx_display_ctx_deko3d.draw(&d, dk, VIDEO_SCALE_PACK(1280, 720));
}

static void draws_scissored(dk3d_t *dk)
{
   gfx_display_ctx_deko3d.scissor_begin(dk, dk->surface_dims,
         30, 20, VIDEO_SCALE_PACK(200, 50));
   draws_quad(dk);
   gfx_display_ctx_deko3d.scissor_end(dk, dk->surface_dims);
}

/* Off-centre rectangles, seen where they were asked for and upright */
static void lane_placement(void)
{
   struct retro_deko3d_image hw;
   DkImage hw_img;
   unsigned i;
   dk3d_t *dk;
   user_vp_pos  = VIDEO_POS_PACK(40, 100);
   user_vp_dims = VIDEO_SCALE_PACK(640, 480);
   dk           = driver_new(256, 224, true);
   frame(dk, core_frame, 256, 224, 1024);
   CHECK(last_blit.dr.x == 40 && seen_at((int)last_blit.dr.y,
            (int)last_blit.dr.height) == PANEL_H - 100 - 480,
         "the frame seen %d rows down", seen_at((int)last_blit.dr.y,
            (int)last_blit.dr.height));

   /* A core's image, top row first and bottom row first */
   memset(&hw, 0, sizeof(hw));
   memset(&hw_img, 0, sizeof(hw_img));
   hw.image  = &hw_img;
   hw.width  = hw.image_width  = 256;
   hw.height = hw.image_height = 224;
   for (i = 0; i < 2; i++)
   {
      dk->hw_bottom_left = i != 0;
      dk->hw_iface.set_image(dk, &hw, NULL);
      frame(dk, RETRO_HW_FRAME_BUFFER_VALID, 256, 224, 0);
      CHECK(((last_blit.flags & DkBlitFlag_FlipY) != 0)
            == (seen_flipped() != (i != 0)),
            "a hardware frame %s row first is upside down",
            i ? "bottom" : "top");
   }

   /* The menu's quad, 10 rows up; its scissor, 20 rows down */
   vfi.menu_st_flags = MENU_ST_FLAG_ALIVE;
   menu_draws        = draws_scissored;
   frame(dk, NULL, 0, 0, 0);
   menu_draws        = NULL;
   vfi.menu_st_flags = 0;
   CHECK(last_draw.vp.x == 10.0f && seen_at((int)last_draw.vp.y,
            (int)last_draw.vp.height) == PANEL_H - 10 - 64,
         "the quad seen %d rows down", seen_at((int)last_draw.vp.y,
            (int)last_draw.vp.height));
   CHECK(last_draw.sc.x == 30 && last_draw.sc.height == 50
         && seen_at((int)last_draw.sc.y, (int)last_draw.sc.height) == 20,
         "the scissor seen %d rows down", seen_at((int)last_draw.sc.y,
            (int)last_draw.sc.height));
   driver_free(dk);
   user_vp_dims = 0;
   blits        = 0;
   printf("[pass] viewport, scissor and hardware frames placed as seen\n");
}

static op_t mixed[4];
static void draws_mixed(dk3d_t *dk)
{
   gfx_display_ctx_deko3d.blend_begin(dk);
   draws_quad(dk);
   mixed[0] = last_draw;
   dk3d_font_render_msg(dk, the_font, "A", 1, NULL);
   mixed[1] = last_draw;
   draws_quad(dk);
   mixed[2] = last_draw;
   gfx_display_ctx_deko3d.blend_end(dk);
   draws_quad(dk);
   mixed[3] = last_draw;
}

/* Icons and labels take turns inside one blend_begin; and what a quad
 * samples is as wide as the texture, not as its padded row */
static void lane_icons_and_text(void)
{
   struct texture_image img;
   uint32_t px[5 * 2] = { 0 };
   dk3d_t *dk = driver_new(256, 224, true);
   CHECK(dk->desc_cpu[DK3D_DESC_BLANK].image.layout.maker.dimensions[0] == 1,
         "colour fills sample %u texels, one of them white",
         dk->desc_cpu[DK3D_DESC_BLANK].image.layout.maker.dimensions[0]);
   memset(&img, 0, sizeof(img));
   img.pixels = px;
   img.width  = 5;
   img.height = 2;
   quad_tex   = poke->load_texture(dk, &img, false, TEXTURE_FILTER_LINEAR);
   CHECK(dk->desc_cpu[((dk3d_tex_t*)quad_tex)->desc]
            .image.layout.maker.dimensions[0] == 5,
         "a 5 texel wide icon sampled with its row's padding");
   memset(&next_rp, 0, sizeof(next_rp));
   next_rp.scale      = 1.0f;
   next_rp.color[3]   = 1.0f;
   next_rp.text_align = TEXT_ALIGN_LEFT;
   vfi.menu_st_flags  = MENU_ST_FLAG_ALIVE;
   menu_draws         = draws_mixed;
   frame(dk, NULL, 0, 0, 0);
   menu_draws         = NULL;
   vfi.menu_st_flags  = 0;
   CHECK(mixed[0].blend_on
         && mixed[0].blend.srcColorBlendFactor == DkBlendFactor_SrcAlpha,
         "the first icon not blended by its alpha");
   CHECK(mixed[1].blend_on
         && mixed[1].blend.srcColorBlendFactor == DkBlendFactor_One,
         "text not blended premultiplied");
   CHECK(mixed[2].blend_on
         && mixed[2].blend.srcColorBlendFactor == DkBlendFactor_SrcAlpha,
         "an icon after text blended as the text is");
   CHECK(!mixed[3].blend_on, "blended past blend_end");
   poke->unload_texture(dk, false, quad_tex);
   quad_tex = 0;
   driver_free(dk);
   printf("[pass] icons between labels keep their blend; textures their width\n");
}

static void lane_menu_quad(void)
{
   struct texture_image img;
   uint32_t px[4] = { 1, 2, 3, 4 };
   dk3d_t *dk = driver_new(256, 224, true);
   memset(&img, 0, sizeof(img));
   img.pixels = px;
   img.width  = 2;
   img.height = 2;
   quad_tex   = poke->load_texture(dk, &img, false, TEXTURE_FILTER_LINEAR);
   vfi.menu_st_flags = MENU_ST_FLAG_ALIVE;
   menu_draws        = draws_quad;
   frame(dk, NULL, 0, 0, 0);
   menu_draws        = NULL;
   vfi.menu_st_flags = 0;
   /* Vertices BL BR TL TR, (x, y, u, v, ...): the top samples row 0 */
   CHECK(last_draw.count == 4 && last_draw.vtx[2 * 8 + 1] == 1.0f
         && last_draw.vtx[2 * 8 + 3] == 0.0f && last_draw.vtx[0 * 8 + 3] == 1.0f,
         "the quad's top samples v %g, its bottom v %g",
         last_draw.vtx[2 * 8 + 3], last_draw.vtx[0 * 8 + 3]);
   CHECK((last_draw.handle & 0xFFFFF) == ((dk3d_tex_t*)quad_tex)->desc,
         "drawn with descriptor %u", last_draw.handle & 0xFFFFF);
   poke->unload_texture(dk, false, quad_tex);
   quad_tex = 0;
   driver_free(dk);
   printf("[pass] the menu's quads sample textures upright\n");
}

static void lane_text(void)
{
   dk3d_t *dk = driver_new(256, 224, true);
   dk3d_font_t *f = (dk3d_font_t*)the_font;
   memset(&next_rp, 0, sizeof(next_rp));
   next_rp.x        = 0.1f;
   next_rp.y        = 0.5f;
   next_rp.scale    = 1.0f;
   next_rp.color[0] = next_rp.color[1] = next_rp.color[2] = next_rp.color[3] = 1.0f;
   next_rp.text_align = TEXT_ALIGN_LEFT;
   CHECK(atlas.inflight == dk->num_frames,
         "the atlas keeps cells for %u frames, not %u", atlas.inflight,
         dk->num_frames);
   video_deko3d.frame(dk, NULL, 0, 1, 0, "A", &vfi);
   CHECK(f->tex && f->tex->cpu[2 * f->tex->pitch + 9] == 200,
         "the glyph's cell not in the sampled image");
   CHECK(last_draw.count == 6, "text drawn as %u vertices", last_draw.count);
   /* The atlas is 16 wide and its row 32: the glyph is at 8 to 12 */
   if (f->tex)
   {
      float w = (float)dk->desc_cpu[f->tex->desc].image.layout.maker.dimensions[0];
      CHECK(last_draw.vtx[2] * w == 8.0f && last_draw.vtx[1 * 8 + 2] * w == 12.0f,
            "the glyph sampled from columns %.1f to %.1f, not its own",
            last_draw.vtx[2] * w, last_draw.vtx[1 * 8 + 2] * w);
   }
   driver_free(dk);
   printf("[pass] text: cells written where sampled, kept for frames in flight\n");
}

static void lane_rgui(void)
{
   uint16_t *menu;
   size_t pitch = 0;
   unsigned blocks, s;
   uintptr_t id;
   const DkImageDescriptor *d;
   dk3d_t *dk = driver_new(320, 240, true);

   /* Rendered into a lent ring slot: sampled there, nothing copied */
   menu = (uint16_t*)poke->get_menu_framebuffer(dk, false,
         VIDEO_SCALE_PACK(320, 240), &pitch);
   CHECK(menu && pitch == 640, "no menu loan (pitch %u)", (unsigned)pitch);
   s      = (unsigned)dk->rgui_lent;
   menu[0] = 0xf00f;
   blocks = blocks_live;
   poke->set_texture_frame(dk, menu, false, VIDEO_SCALE_PACK(320, 240), 1.0f);
   d = &dk->desc_cpu[DK3D_DESC_RGUI + s];
   CHECK(d->image.mem->cpu + d->image.offset == (uint8_t*)menu
         && d->image.layout.maker.format == DkImageFormat_RGBA4_Unorm
         && d->swizzle[0] == DkImageSwizzle_Alpha && d->swizzle[3] == DkImageSwizzle_Red,
         "RGUI's lent frame not sampled where it was rendered");
   CHECK(blocks_live == blocks, "set_texture_frame allocated");

   /* The threaded wrapper's menu memory: the same */
   menu = (uint16_t*)poke->menu_mem_alloc(dk, 640 * 240, &id);
   CHECK(menu && poke->menu_mem_pitch_align == 32, "no menu memory");
   poke->set_texture_frame(dk, menu, false, VIDEO_SCALE_PACK(320, 240), 1.0f);
   d = &dk->desc_cpu[DK3D_DESC_RGUI + dk->rgui_last];
   CHECK(d->image.mem == dk->frame_mem[id - 1].mem && d->image.offset == 0,
         "menu memory copied");
   poke->set_texture_enable(dk, true, false);
   auto_complete = false;
   frame(dk, core_frame, 320, 240, 1280);
   CHECK(!poke->frame_mem_ready(dk, id), "menu memory ready while drawn in flight");
   completed     = submitted;
   auto_complete = true;
   poke->set_texture_enable(dk, false, false);
   frame(dk, core_frame, 320, 240, 1280);
   CHECK(poke->frame_mem_ready(dk, id), "menu memory never ready");
   poke->frame_mem_free(dk, id);
   CHECK(dk->rgui_last == -1, "RGUI still names freed menu memory");
   driver_free(dk);
   CHECK(!blocks_live, "%u blocks left", blocks_live);
   printf("[pass] RGUI sampled where it rendered: a lent slot, menu memory\n");
}

static void lane_sync(void)
{
   unsigned i, w0;
   DkFence f, *pf = NULL;
   dk3d_t *dk = driver_new(256, 224, true);
   auto_complete = false;
   w0 = blocking_waits;
   for (i = 0; i < 10; i++)
      frame(dk, core_frame, 256, 224, 1024);
   CHECK(blocking_waits - w0 <= 10, "%u waits in 10 frames", blocking_waits - w0);
   CHECK(submitted - completed <= dk->num_frames,
         "%u frames in flight over %u slots", (unsigned)(submitted - completed),
         dk->num_frames);
   auto_complete = true;
   completed     = submitted;
   poke->hw_ring_fence_new(dk, (void**)&pf);
   poke->hw_ring_fence_signal(dk, pf);
   f = *pf;
   CHECK(f.valid && f.serial == dk->last_done.serial,
         "the ring's fence is not the last frame's");
   poke->hw_ring_fence_free(dk, pf);
   driver_free(dk);
   printf("[pass] one wait a frame, frames in flight bounded; the ring's fence\n");
}

/* The image on screen is never one the core is told to write, however
 * often it is repeated, and repeating it costs no wait more */
static void lane_core_repeats(void)
{
   struct retro_deko3d_image hw;
   DkImage img[DK3D_MAX_FRAMES];
   uint64_t read[DK3D_MAX_FRAMES];
   unsigned i, w0;
   unsigned shown = 0;
   dk3d_t *dk     = driver_new(256, 224, true);
   memset(&hw, 0, sizeof(hw));
   memset(img, 0, sizeof(img));
   memset(read, 0, sizeof(read));
   hw.width      = hw.image_width  = 256;
   hw.height     = hw.image_height = 224;
   auto_complete = false;
   w0            = blocking_waits;
   for (i = 0; i < 60; i++)
   {
      unsigned index = dk->hw_iface.get_sync_index(dk);
      /* A new image, then none to eight repeats of it */
      bool fresh     = i < 10 || !(i % 9);
      CHECK(read[index] <= completed, "frame %u: image %u is read still",
            i, index);
      CHECK(!i || index != shown, "frame %u: image %u is on screen",
            i, index);
      if (fresh)
      {
         hw.image = &img[index];
         shown    = index;
         dk->hw_iface.set_image(dk, &hw, NULL);
      }
      frame(dk, fresh ? RETRO_HW_FRAME_BUFFER_VALID : NULL, 256, 224, 0);
      read[shown] = submitted;
   }
   CHECK(blocking_waits - w0 <= 60, "%u waits in 60 frames",
         blocking_waits - w0);
   auto_complete = true;
   completed     = submitted;
   driver_free(dk);
   printf("[pass] an image that is repeated is not given back to the core\n");
}

/* The core frees its images once this returns */
static void lane_core_teardown(void)
{
   struct retro_deko3d_image hw;
   DkImage hw_img;
   unsigned i;
   dk3d_t *dk    = driver_new(256, 224, true);
   memset(&hw, 0, sizeof(hw));
   memset(&hw_img, 0, sizeof(hw_img));
   hw.image      = &hw_img;
   hw.width      = hw.image_width  = 256;
   hw.height     = hw.image_height = 224;
   auto_complete = false;
   for (i = 0; i < 4; i++)
   {
      dk->hw_iface.set_image(dk, &hw, NULL);
      frame(dk, RETRO_HW_FRAME_BUFFER_VALID, 256, 224, 0);
   }
   CHECK(submitted != completed, "no frame in flight to wait for");
   CHECK(poke->hw_context_destroying != NULL, "no hw_context_destroying");
   if (poke->hw_context_destroying)
      poke->hw_context_destroying(dk);
   CHECK(submitted == completed, "%u frames read the core's images still",
         (unsigned)(submitted - completed));
   /* The driver may go on presenting */
   memset(&last_blit, 0, sizeof(last_blit));
   frame(dk, NULL, 256, 224, 0);
   CHECK(!last_blit.dr.width, "a repeated frame shows the core's image");
   auto_complete = true;
   completed     = submitted;
   driver_free(dk);
   printf("[pass] nothing reads a core's image once its context goes\n");
}

/* --- another driver's turn --------------------------------------------- */

#ifdef __SWITCH2__
static void lane_release(void)
{
   unsigned i;
   dk3d_t *dk = driver_new(256, 224, true);
   unsigned opened = lib_opened;
   /* Nothing goes while there is a device */
   deko3d_library_release();
   CHECK(lib_open && layer_open, "the GPU was let go of under a device");
   driver_free(dk);
   /* The driver restarts without opening the GPU anew */
   dk = driver_new(256, 224, true);
   driver_free(dk);
   CHECK(lib_opened == opened, "a restart opened the GPU anew");
   for (i = 0; i < 3; i++)
   {
      deko3d_library_release();
      CHECK(!lib_open, "drako3d still has the GPU: no other driver starts");
      CHECK(!layer_open, "the window's layer still holds the root");
      deko3d_library_release();
      dk = driver_new(256, 224, true);
      CHECK(lib_open, "drako3d did not open the GPU again");
      frame(dk, NULL, 256, 224, 0);
      driver_free(dk);
   }
   CHECK(lib_opened == opened + 3, "opened %u times", lib_opened - opened);
   printf("[pass] drako3d lets go of the GPU for another driver, and opens it again\n");
}
#endif

/* --- the menu's effects ------------------------------------------------ */

/* The ribbon's uniforms, a pattern; the y flip the driver asks for */
static float ribbon_pat[204];
static float ribbon_yflip_asked;
const float *gfx_display_ribbon_ubo(gfx_display_t *p_disp, float yflip)
{
   unsigned i;
   (void)p_disp;
   for (i = 0; i < 204; i++)
      ribbon_pat[i] = (float)i * 0.5f;
   ribbon_pat[1]      = yflip;
   ribbon_yflip_asked = yflip;
   return ribbon_pat;
}

static const gfx_display_effect_desc_t *fxd = xmb_effect_descs;
static void *fxh[6];
static gfx_display_t fx_disp;
static gfx_display_mesh_t fx_ribbon, fx_tail, fx_quad;
static float fx_ribbon_pos[24];
static float fx_quad_pos[8] = { -1, -1, 1, -1, -1, 1, 1, 1 };
static float fx_color[16];
static op_t fx_ops[8];
static unsigned fx_nops;

static void draws_fx(dk3d_t *dk)
{
   gfx_display_ctx_draw_t d;
   struct video_coords c;
   unsigned e, d0;
   memset(&c, 0, sizeof(c));
   memset(&d, 0, sizeof(d));
   c.vertices     = 4;
   c.color        = fx_color;
   d.coords       = &c;
   d.scale_factor = 1.0f;
   d.color        = fx_color;
   d.dims         = VIDEO_SCALE_PACK(1280, 720);
   fx_nops        = 0;
   for (e = 0; e < 6; e++)
   {
      fx_disp.effect_parent   = e == 0 ? &fx_ribbon : NULL;
      fx_disp.effect_mesh     = e == 0 ? &fx_tail : e == 1 ? &fx_ribbon : &fx_quad;
      fx_disp.effect_vertices = e < 2 ? 10 : 4;
      d.effect                = fxh[e];
      d0                      = draws;
      gfx_display_ctx_deko3d.draw_pipeline(&d, &fx_disp, dk,
            VIDEO_SCALE_PACK(1280, 720));
      /* and the draw after it, which an effect leaves to the pipeline */
      gfx_display_ctx_deko3d.draw(&d, dk, VIDEO_SCALE_PACK(1280, 720));
      if (draws - d0 == 1)
         fx_ops[fx_nops++] = last_draw;
   }
   /* a menu quad after them */
   d.effect = NULL;
   d.pos    = VIDEO_POS_PACK(10, 10);
   d.dims   = VIDEO_SCALE_PACK(16, 16);
   gfx_display_ctx_deko3d.draw(&d, dk, VIDEO_SCALE_PACK(1280, 720));
   fx_ops[fx_nops++] = last_draw;
}

static void lane_effects(void)
{
   static const DkBlendFactor blend[6][4] = {
      { DkBlendFactor_One, DkBlendFactor_One, DkBlendFactor_One, DkBlendFactor_One },
      { DkBlendFactor_DstColor, DkBlendFactor_One, DkBlendFactor_Zero, DkBlendFactor_One },
      { DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha, DkBlendFactor_One, DkBlendFactor_InvSrcAlpha },
      { DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha, DkBlendFactor_One, DkBlendFactor_InvSrcAlpha },
      { DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha, DkBlendFactor_One, DkBlendFactor_InvSrcAlpha },
      { DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha, DkBlendFactor_One, DkBlendFactor_InvSrcAlpha }
   };
   unsigned e, i;
   DkGpuAddr ribbon_vbo;
   dk3d_t *dk = driver_new(1280, 720, true);
   xmb_effects_describe();
   for (i = 0; i < 12; i++)
   {
      fx_ribbon_pos[2 * i]     = (float)i * 0.1f;
      fx_ribbon_pos[2 * i + 1] = 1.0f - (float)i * 0.05f;
   }
   fx_ribbon.positions    = fx_ribbon_pos;
   fx_ribbon.vertex_count = 12;
   fx_ribbon.id           = 77;
   fx_tail.positions      = fx_ribbon_pos + 4;
   fx_tail.vertex_count   = 10;
   fx_tail.id             = 78;
   fx_quad.positions      = fx_quad_pos;
   fx_quad.vertex_count   = 4;
   fx_quad.id             = 1;
   fx_disp.effect_time    = 1.5f;
   for (i = 0; i < 16; i++)
      fx_color[i] = (i & 3) == 3 ? 0.75f : 1.0f;
   for (e = 0; e < 6; e++)
   {
      fxh[e] = gfx_display_ctx_deko3d.effect_install(dk, &fxd[e]);
      CHECK(fxh[e], "effect %u not installed", e);
      if (!fxh[e])
      {
         driver_free(dk);
         return;
      }
   }
   /* the programs' code in the effects' block, where the shaders say */
   for (e = 0; e < 6 && fxh[e]; e++)
   {
      const dk3d_fx_t *fx = (const dk3d_fx_t*)fxh[e];
      CHECK(fx->vsh.control == fxd[e].dksh_vertex
            && fx->fsh.control == fxd[e].dksh_fragment
            && !memcmp(dk->fx_mem->cpu + fx->fsh.offset,
               fxd[e].dksh_fragment + dk3d_le32(fxd[e].dksh_fragment + 8),
               dk3d_le32(fxd[e].dksh_fragment + 12))
            && fx->fsh.offset % DK_SHADER_CODE_ALIGNMENT == 0,
            "effect %u's programs", e);
   }
   CHECK(dk->fx_used + DK_SHADER_CODE_UNUSABLE_SIZE <= dk->fx_mem->size,
         "the effects' code reaches the unusable tail");
   vfi.menu_st_flags = MENU_ST_FLAG_ALIVE;
   menu_draws        = draws_fx;
   frame(dk, NULL, 0, 0, 0);
   CHECK(fx_nops == 7, "%u draws, not 6 effects and a quad", fx_nops);
   for (e = 0; e < 6 && fx_nops == 7; e++)
   {
      const op_t *o = &fx_ops[e];
      unsigned n    = e < 2 ? 10 : 4;
      const float *pos = e == 0 ? fx_tail.positions : e == 1 ? fx_ribbon_pos : fx_quad_pos;
      CHECK(o->vs == fxd[e].dksh_vertex && o->fs == fxd[e].dksh_fragment,
            "effect %u drawn with other programs", e);
      CHECK(o->stride == 8 && o->attribs == 1 && o->count == n
            && o->vbo_size == n * 8
            && !memcmp((const void*)(uintptr_t)o->vbo, pos, n * 8),
            "effect %u: vertices", e);
      CHECK(o->blend_on && o->blend.srcColorBlendFactor == blend[e][0]
            && o->blend.dstColorBlendFactor == blend[e][1]
            && o->blend.srcAlphaBlendFactor == blend[e][2]
            && o->blend.dstAlphaBlendFactor == blend[e][3],
            "effect %u: blend", e);
      CHECK(o->ubo_v_size >= 0x400 && o->ubo_f_size >= 0x400
            && !memcmp(o->ubo_v, o->ubo_f, sizeof(o->ubo_v)),
            "effect %u: uniforms not bound to both stages", e);
      if (e == 0)
         CHECK(!memcmp(o->ubo_v, ribbon_pat, sizeof(ribbon_pat))
               && ribbon_yflip_asked == 1.0f, "ribbon uniforms");
      else if (e == 1)
         CHECK(o->ubo_v[0] == 1.5f && o->ubo_v[1] == 1.0f
               && o->ubo_v[2] == 0.75f, "ribbon simple uniforms");
      else
         CHECK(o->ubo_v[16] == 1280.0f && o->ubo_v[17] == 720.0f
               && o->ubo_v[18] == 1.5f
               && o->ubo_v[19] == (seen_flipped()
                  ? (e >= 4 ? 1.0f : 0.0f) : (e >= 4 ? -1.0f : 1.0f)),
               "effect %u uniforms %g %g %g %g", e, o->ubo_v[16],
               o->ubo_v[17], o->ubo_v[18], o->ubo_v[19]);
   }
   /* the menu's quad after them: its own pipeline, and its matrix sent
    * again over the ribbon's uniforms */
   if (fx_nops == 7)
   {
      const op_t *o = &fx_ops[6];
      CHECK(o->vs == DK3D_MENU_VSH && o->fs == DK3D_MENU_FSH
            && o->stride == 32 && o->attribs == 3
            && !memcmp(o->ubo_v, dk->mvp_default.data, 64),
            "the menu's quad after the effects");
   }
   /* the next frame: the mesh where it was */
   CHECK(fx_ops[0].vbo == fx_ops[1].vbo + 16, "ribbon tail shares the sheet buffer");
   ribbon_vbo = fx_ops[0].vbo;
   frame(dk, NULL, 0, 0, 0);
   CHECK(fx_nops == 7 && fx_ops[0].vbo == ribbon_vbo,
         "the ribbon's positions made again");
   menu_draws        = NULL;
   vfi.menu_st_flags = 0;
   for (i = 0; i < 32; i++)
      if (!gfx_display_ctx_deko3d.effect_install(dk, &fxd[5]))
         break;
   CHECK(i < 32 && dk->fx_count <= DK3D_FX_MAX
         && dk->fx_used <= DK3D_FX_CODE, "installs past the code block");
   driver_free(dk);
   CHECK(!blocks_live, "%u memory blocks left at free", blocks_live);
   printf("[pass] effects: programs, blends, uniforms and meshes, the menu after them\n");
}

/* --- meshes ------------------------------------------------------------- */

static gfx_display_mesh_vertex_t mesh_v[4];
static uint16_t mesh_i[6] = { 0, 1, 2, 2, 1, 3 };
static float mesh_m[16];
static const float mesh_tint[4] = { 0.5f, 0.25f, 1.0f, 0.75f };
static float music_params[8] = { 100, 180, 0.5f, 1, 0.5625f, 1, 1, 0 };
static gfx_display_mesh_t mesh_kept, mesh_streamed;
static gfx_display_mesh_stream_t mesh_stream;
static uintptr_t mesh_spectrum;
static op_t mesh_ops[4];
static bool mesh_ok[3];
static unsigned mesh_batches;

static unsigned mesh_write(void *user, gfx_display_mesh_vertex_t *v)
{
   unsigned i, n = *(unsigned*)user;
   for (i = 0; i < n; i++)
   {
      v[i]   = mesh_v[i & 3];
      v[i].x = (float)i;
   }
   return n;
}

static void draws_meshes(dk3d_t *dk)
{
   unsigned dims = VIDEO_SCALE_PACK(PANEL_W, PANEL_H);
   gfx_display_mesh_t music = mesh_kept;
   gfx_display_ctx_deko3d.blend_begin(dk);
   mesh_ok[0]  = gfx_display_ctx_deko3d.mesh_draw(dk, dims, &mesh_kept,
         mesh_m, 0, mesh_tint);
   mesh_ops[0] = last_draw;
   mesh_ok[1]  = gfx_display_ctx_deko3d.mesh_draw(dk, dims, &mesh_streamed,
         mesh_m, 0, mesh_tint);
   mesh_ops[1] = last_draw;
   music.music = music_params;
   mesh_ok[2]  = gfx_display_ctx_deko3d.mesh_draw(dk, dims, &music,
         mesh_m, mesh_spectrum, mesh_tint);
   mesh_ops[2] = last_draw;
   draws_quad(dk);
   mesh_ops[3] = last_draw;
   gfx_display_ctx_deko3d.blend_end(dk);
}

/* What the shared fallback sends for a driver without meshes */
static void draws_strips(dk3d_t *dk)
{
   static float xy[8000 * 2], col[8000 * 4];
   gfx_display_ctx_draw_t d;
   struct video_coords c;
   unsigned i, d0 = draws;
   memset(&c, 0, sizeof(c));
   memset(&d, 0, sizeof(d));
   c.vertices  = 8000;
   c.vertex    = xy;
   c.tex_coord = xy;
   c.color     = col;
   d.coords    = &c;
   d.dims      = dk->surface_dims;
   for (i = 0; i < 24; i++)
      gfx_display_ctx_deko3d.draw(&d, dk, dk->surface_dims);
   mesh_batches = draws - d0;
}

static void lane_meshes(void)
{
   struct texture_image img;
   uint8_t row[484 * 4];
   uint32_t *px   = (uint32_t*)calloc(484 * 256, 4);
   unsigned n     = 150000, live, i;
   float want[16];
   dk3d_tex_t *t;
   DkGpuAddr kept;
   dk3d_t *dk     = driver_new(256, 224, true);
   for (i = 0; i < 4; i++)
   {
      mesh_v[i].x       = (float)(i & 1);
      mesh_v[i].y       = (float)(i >> 1);
      mesh_v[i].z       = 0.25f;
      mesh_v[i].rgba[i] = 200;
   }
   for (i = 0; i < 16; i++)
      mesh_m[i] = 0.1f * (float)(i + 1);
   memset(&mesh_kept, 0, sizeof(mesh_kept));
   mesh_kept.vertices        = mesh_v;
   mesh_kept.indices         = mesh_i;
   mesh_kept.vertex_count    = 4;
   mesh_kept.index_count     = 6;
   mesh_kept.id              = 9;
   memset(&mesh_streamed, 0, sizeof(mesh_streamed));
   mesh_stream.write         = mesh_write;
   mesh_stream.user          = &n;
   mesh_stream.vertex_count  = n;
   mesh_streamed.vertices    = (gfx_display_mesh_vertex_t*)&mesh_stream;
   mesh_streamed.vertex_count = n;
   memset(&img, 0, sizeof(img));
   img.pixels    = px;
   img.width     = 484;
   img.height    = 256;
   mesh_spectrum = poke->load_texture(dk, &img, false, TEXTURE_FILTER_LINEAR);
   t             = (dk3d_tex_t*)mesh_spectrum;

   vfi.menu_st_flags = MENU_ST_FLAG_ALIVE;
   menu_draws        = draws_meshes;
   frame(dk, NULL, 0, 0, 0);
   test_matrix_product(want, dk->mvp_default.data, mesh_m);
   CHECK(mesh_ok[0] && mesh_ok[1] && mesh_ok[2], "a mesh refused");
   CHECK(mesh_ops[0].vs == DK3D_MESH_VSH && mesh_ops[0].fs == DK3D_MENU_FSH
         && mesh_ops[0].stride == sizeof(gfx_display_mesh_vertex_t)
         && mesh_ops[0].attribs == 3
         && mesh_ops[0].attr[0].size == DkVtxAttribSize_3x32
         && mesh_ops[0].attr[1].offset == offsetof(gfx_display_mesh_vertex_t, u)
         && mesh_ops[0].attr[2].offset == offsetof(gfx_display_mesh_vertex_t, rgba)
         && mesh_ops[0].attr[2].type == DkVtxAttribType_Unorm,
         "a mesh drawn with other programs or vertices");
   CHECK(mesh_ops[0].count == 6 && mesh_ops[0].prim == DkPrimitive_Triangles
         && mesh_ops[0].ibo == mesh_ops[0].vbo + sizeof(mesh_v)
         && !memcmp((const void*)(uintptr_t)mesh_ops[0].vbo, mesh_v, sizeof(mesh_v))
         && !memcmp((const void*)(uintptr_t)mesh_ops[0].ibo, mesh_i, sizeof(mesh_i)),
         "a kept mesh's vertices and indices");
   CHECK(!memcmp(mesh_ops[0].ubo_v, want, 64)
         && !memcmp(mesh_ops[0].ubo_v + 16, mesh_tint, 16),
         "a mesh's matrix and tint");
   CHECK(mesh_ops[0].blend_on && mesh_ops[0].blend.srcColorBlendFactor
         == DkBlendFactor_SrcAlpha && (mesh_ops[0].handle & 0xfffff) == DK3D_DESC_BLANK,
         "a mesh's blend and white texture");
   CHECK(mesh_ops[1].count == n && mesh_ops[1].vbo_size == n * 20
         && ((const gfx_display_mesh_vertex_t*)(uintptr_t)mesh_ops[1].vbo)[n - 1].x
         == (float)(n - 1), "a streamed mesh past the vertex memory");
   CHECK(mesh_ops[2].vs == DK3D_MUSIC_VSH && mesh_ops[2].fs == DK3D_MUSIC_FSH
         && mesh_ops[2].tex_stage == DkStage_Vertex
         && (mesh_ops[2].handle & 0xfffff) == t->desc
         && mesh_ops[2].ubo_v[20] == 100.0f && mesh_ops[2].ubo_v[27] == 1.0f,
         "the visualizer's grid, spectra and channel order");
   CHECK(mesh_ops[3].vs == DK3D_MENU_VSH && mesh_ops[3].attribs == 3
         && mesh_ops[3].stride == 32 && mesh_ops[3].blend_on
         && !memcmp(mesh_ops[3].ubo_v, dk->mvp_default.data, 64),
         "the menu's quad after meshes");

   /* Kept where it is, and nothing more allocated, frame after frame */
   kept = mesh_ops[0].vbo;
   for (i = 0; i < 4; i++)
      frame(dk, NULL, 0, 0, 0);
   live = blocks_live;
   for (i = 0; i < 4; i++)
      frame(dk, NULL, 0, 0, 0);
   CHECK(mesh_ops[0].vbo == kept && blocks_live == live,
         "a mesh made again, or memory each frame");

   /* Spectrum rows: ahead of what frames in flight read, or not at all */
   memset(row, 0x5a, sizeof(row));
   auto_complete = false;
   frame(dk, NULL, 0, 0, 0);
   CHECK(gfx_display_ctx_deko3d.music_upload_row(dk, mesh_spectrum, 108, row)
         == VIDEO_TEXTURE_UPDATE_DONE && t->cpu[108 * t->pitch + 1935] == 0x5a,
         "a new row not written where it is sampled");
   CHECK(gfx_display_ctx_deko3d.music_upload_row(dk, mesh_spectrum, 101, row)
         == VIDEO_TEXTURE_UPDATE_DROPPED
         && gfx_display_ctx_deko3d.music_upload_row(dk, mesh_spectrum, 60, row)
         == VIDEO_TEXTURE_UPDATE_DROPPED && !t->cpu[60 * t->pitch],
         "a row written under a frame that reads it");
   completed     = submitted;
   auto_complete = true;
   CHECK(gfx_display_ctx_deko3d.music_upload_row(dk, mesh_spectrum, 60, row)
         == VIDEO_TEXTURE_UPDATE_DONE, "a row refused once idle");
   CHECK(gfx_display_ctx_deko3d.music_upload_row(dk, mesh_spectrum, 256, row)
         == VIDEO_TEXTURE_UPDATE_REFUSED, "a row past the ring");

   menu_draws        = draws_strips;
   frame(dk, NULL, 0, 0, 0);
   CHECK(mesh_batches == 24, "%u of 24 batches drawn", mesh_batches);
   menu_draws        = NULL;
   vfi.menu_st_flags = 0;
   poke->unload_texture(dk, false, mesh_spectrum);
   driver_free(dk);
   free(px);
   CHECK(!blocks_live, "%u memory blocks left at free", blocks_live);
   printf("[pass] meshes: kept, streamed, the visualizer's, none dropped\n");
}

int main(void)
{
   lane_init();
   lane_frame();
   lane_textures();
   lane_menu_quad();
   lane_placement();
   lane_icons_and_text();
   lane_text();
   lane_rgui();
   lane_sync();
   lane_core_repeats();
   lane_core_teardown();
#ifdef __SWITCH2__
   lane_release();
#endif
   lane_effects();
   lane_meshes();
   if (failures)
   {
      printf("FAIL deko3d_test (%d)\n", failures);
      return 1;
   }
   printf("PASS deko3d_test\n");
   return 0;
}
