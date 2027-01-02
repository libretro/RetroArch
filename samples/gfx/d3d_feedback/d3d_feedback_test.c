/* Runs the shipping allocation, preparation and swap code against a
 * resource model. Checks feedback before the first draw, across frames
 * and after resize. No platform headers or graphics device required. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>

typedef int bool;
enum { false = 0, true = 1 };
#define FBO_SCALE_FLAG_VALID 1
#define RARCH_SCALE_INPUT 1
#define RARCH_SCALE_VIEWPORT 2
#define RARCH_SCALE_ABSOLUTE 3
#define RARCH_SCALE_ORIGINAL 4
#define D3D10_BIND_RENDER_TARGET 1
#define D3D10_RESOURCE_MISC_GENERATE_MIPS 2
#define D3D11_BIND_RENDER_TARGET 1
#define D3D11_RESOURCE_MISC_GENERATE_MIPS 2
#define D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET 1
#define D3D11_ST_FLAG_RESIZE_RTS 1
#define D3D12_ST_FLAG_RESIZE_RTS 1
#define D3D12_RESOURCE_STATE_RENDER_TARGET 1
#define D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE 2
#define VIDEO_SCALE_W(d) ((d) & 65535)
#define VIDEO_SCALE_H(d) ((d) >> 16)
#define VIDEO_POS_X(p) ((p) & 65535)
#define VIDEO_POS_Y(p) ((p) >> 16)
#define RARCH_DBG(a, b, c) ((void)0)
#define RARCH_LOG(a, b, c) ((void)0)
#define GFX_MAX_SHADERS 64

static unsigned failures;
#define CHECK(x) do { if (!(x)) { \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); failures++; \
} } while (0)

struct resource { int state; unsigned pixel, mip_levels; };
struct descriptor
{
   unsigned Width, Height, Format, Flags, BindFlags, MiscFlags, MipLevels;
};
typedef struct texture
{
   struct descriptor desc;
   struct resource *handle, *rt_view;
   void *view;     /* the shader resource view a semantic binds */
   void *srv_heap;
   struct { float x, y, z, w; } size_data;
   bool box_mips;
} d3d11_texture_t;
typedef d3d11_texture_t d3d12_texture_t;

struct video_shader_pass
{
   struct
   {
      unsigned flags, abs_x, abs_y;
      int type_x, type_y;
      float scale_x, scale_y;
   } fbo;
   int feedback, mipmap, filter, wrap;
};
struct video_shader { unsigned passes; struct video_shader_pass pass[3]; };
typedef struct resource *D3D12_CPU_DESCRIPTOR_HANDLE;
typedef struct { unsigned stage_mask; const void *texture_data; } texture_sem_t;
typedef struct
{
   unsigned format;
   texture_sem_t *textures;
} pass_semantics_t;
typedef struct slang_lent { bool feedback[3]; } slang_lent_t;
typedef struct pass_data
{
   d3d11_texture_t rt, feedback;
   D3D12_CPU_DESCRIPTOR_HANDLE rt_view_own;
   unsigned rt_owner;
   pass_semantics_t semantics, viewer_semantics;
   struct { float TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth; } viewport;
   struct { unsigned left, top, right, bottom; } scissorRect;
   int sampler;
} d3d11_pass_t;
typedef d3d11_pass_t d3d12_pass_t;
typedef struct chain
{
   struct video_shader *shader_preset;
   slang_lent_t *lent;
   d3d11_pass_t pass[3];
   int mvp_last_pass;
   bool rt_banded, rt_shared;
   uint8_t rot, rt_rot;
} d3d11_chain_t;
typedef d3d11_chain_t d3d12_filter_chain_t;
typedef d3d11_chain_t d3d10_chain_t;
struct video_viewport { unsigned dims, pos; };
struct context;
struct context_vtable
{
   void (*ClearRenderTargetView)(struct context *, struct resource *, const float *, ...);
};
struct context { struct context_vtable *lpVtbl; };
typedef struct context *D3D12GraphicsCommandList;
typedef struct video
{
   struct { int srv_heap; } desc;
   struct { int mvp; } ubo_values;
   struct { D3D12GraphicsCommandList cmd; } queue;
   int mvp, unit_mvp, samplers[3][3];
   d3d11_chain_t filter, chain;
   unsigned flags;
   struct context *device;
   struct context *context;
} d3d11_video_t;
typedef d3d11_video_t d3d12_video_t;
typedef d3d11_video_t d3d10_video_t;
typedef struct context *D3D10Device;

static const int *video_views_turn_mvp(const int *base, unsigned turn)
{
   (void)turn;
   return base;
}

static struct resource resources[256];
static unsigned created;

static void clear(struct context *ctx, struct resource *r, const float *color, ...)
{
   unsigned i;
   (void)ctx;
   CHECK(r != NULL);
   if (!r)
      return;
   CHECK(r->state == D3D12_RESOURCE_STATE_RENDER_TARGET);
   for (i = 0; i < 4; i++)
      CHECK(color[i] == 0.0f);
   r->pixel = 0;
}

static void transition(struct context *ctx, struct resource *r, int before, int after)
{
   (void)ctx;
   CHECK(r != NULL);
   if (!r)
      return;
   CHECK(r->state == before);
   r->state = after;
}
#define D3D12_RESOURCE_TRANSITION(c, r, b, a) transition(c, r, b, a)

static void init_texture(void *device, d3d11_texture_t *t)
{
   (void)device;
   if (created == sizeof(resources) / sizeof(resources[0]))
      abort();
   t->handle = &resources[created++];
   t->rt_view = t->handle;
   t->handle->state = D3D12_RESOURCE_STATE_RENDER_TARGET;
   t->handle->pixel = 0xdead;
   t->handle->mip_levels = t->desc.MipLevels;
   t->size_data.x = (float)t->desc.Width;
   t->size_data.y = (float)t->desc.Height;
}
static void release_texture(d3d11_texture_t *t)
{
   if (t->handle)
      CHECK(t->desc.MipLevels == t->handle->mip_levels);
   t->handle = t->rt_view = NULL;
}
#define d3d10_init_texture init_texture
#define d3d11_init_texture init_texture
#define d3d12_init_texture init_texture
#define d3d10_release_texture release_texture
#define d3d11_release_texture release_texture
/* D3D12's takes the driver too, to wait for frames in flight */
#define d3d12_release_texture(d, t) ((void)(d), release_texture(t))
static unsigned glslang_format_to_dxgi(unsigned format) { return format; }

static void d3d12_generate_mipmaps(struct context *cmd,
      d3d12_texture_t *texture, d3d12_video_t *video)
{
   (void)cmd;
   (void)video;
   CHECK(texture->handle->state == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

static bool dxgi_format_is_integer(unsigned format) { (void)format; return false; }
/* Metal's main view, as far as sizing its chain's targets reads it */
typedef int BOOL;
typedef unsigned long NSUInteger;
#define YES 1
#define NO 0
typedef struct { uint8_t rot; struct
{
   struct { double originX, originY, width, height, znear, zfar; } viewport;
   struct { float x, y, z, w; } output_size;
} frame; } engine_t;
typedef struct metal_main_view
{
   engine_t engine;
   struct { double width, height; } size;
   struct video_shader *shader;
   const struct video_viewport *viewport;
   struct { unsigned rotation; } *context;
   bool resize_render_targets, hdr_enabled;
   uint8_t rt_rot;
} metal_main_view_t;

static void metal_main_view_update_render_targets(metal_main_view_t *view);

static unsigned metal_sized, metal_sized_rot;
static void metal_main_view_chain_targets(metal_main_view_t *view,
      engine_t *e, NSUInteger width, NSUInteger height, unsigned vp_dims,
      BOOL hdr)
{
   (void)view; (void)width; (void)height; (void)vp_dims; (void)hdr;
   metal_sized++;
   metal_sized_rot = e->rot;
}

#include "driver_code.inc"

static void run_case(int api, unsigned passes, unsigned feedback_pass,
      bool lent)
{
   struct context_vtable vtable = { clear };
   struct context context;
   struct video_shader preset;
   slang_lent_t lent_state;
   struct video v;
   struct video_viewport vp;
   d3d11_chain_t c;
   unsigned resize, frame, i, width, height;
   memset(&preset, 0, sizeof(preset));
   memset(&lent_state, 0, sizeof(lent_state));
   memset(&v, 0, sizeof(v));
   memset(&c, 0, sizeof(c));
   context.lpVtbl = &vtable;
   preset.passes = passes;
   if (feedback_pass < passes)
   {
      if (lent)
         lent_state.feedback[feedback_pass] = 1;
      else
         preset.pass[feedback_pass].feedback = 1;
   }
   c.shader_preset = &preset;
   if (lent)
      c.lent = &lent_state;
   v.context = &context;
   v.queue.cmd = &context;

   for (resize = 0; resize < 2; resize++)
   {
      width = 80 + 40 * resize;
      height = 60 + 30 * resize;
      vp.dims = width | (height << 16);
      vp.pos = 7 | (9 << 16);
      v.flags = 1;
      if (passes > 1)
         preset.pass[1].mipmap = !resize;
      if (api == 11)
      {
         d3d11_chain_init_render_targets(&v, &c, width, height, vp.dims);
         CHECK(!v.flags);
      }
      else
         d3d12_chain_init_render_targets(&v, &c, width, height, &vp);
      for (i = 0; i < passes; i++)
      {
         CHECK((c.pass[i].rt.handle != NULL)
               == (i + 1 < passes || i == feedback_pass));
         CHECK((c.pass[i].feedback.handle != NULL) == (i == feedback_pass));
         if (api == 12 && c.pass[i].rt.handle)
         {
            unsigned requested = i + 1 < passes && preset.pass[i + 1].mipmap
               ? UINT16_MAX : 1;
            CHECK(c.pass[i].rt.desc.MipLevels == requested);
            if (c.pass[i].feedback.handle)
               CHECK(c.pass[i].feedback.desc.MipLevels == requested);
         }
      }
      if (feedback_pass >= passes)
         continue;
      CHECK(c.pass[feedback_pass].feedback.desc.Width == width);
      CHECK(c.pass[feedback_pass].feedback.desc.Height == height);
      if (api == 12)
      {
         CHECK(c.pass[feedback_pass].viewport.TopLeftX == 0.0f);
         CHECK(c.pass[feedback_pass].viewport.TopLeftY == 0.0f);
         CHECK(c.pass[feedback_pass].scissorRect.left == 0);
         CHECK(c.pass[feedback_pass].scissorRect.top == 0);
         CHECK(c.pass[feedback_pass].scissorRect.right == width);
         CHECK(c.pass[feedback_pass].scissorRect.bottom == height);
      }
      if (!c.pass[feedback_pass].feedback.handle || !c.pass[feedback_pass].rt.handle)
         continue;
      CHECK(c.pass[feedback_pass].rt.handle->pixel == 0);
      CHECK(c.pass[feedback_pass].feedback.handle->pixel == 0);
      if (api == 12)
      {
         CHECK(c.pass[feedback_pass].rt.handle->state
               == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
         CHECK(c.pass[feedback_pass].feedback.handle->state
               == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      }

      for (frame = 0; frame < 3; frame++)
      {
         struct resource *feedback;
         if (api == 11)
            swap_d3d11(&c);
         else
            swap_d3d12(&c);
         feedback = c.pass[feedback_pass].feedback.handle;
         /* Sample before any pass is drawn, including a future pass. */
         CHECK(feedback->pixel == frame);
         if (api == 12)
         {
            CHECK(feedback->state == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            transition(&context, c.pass[feedback_pass].rt.handle,
                  D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                  D3D12_RESOURCE_STATE_RENDER_TARGET);
         }
         c.pass[feedback_pass].rt.handle->pixel = frame + 1;
         if (api == 12)
            transition(&context, c.pass[feedback_pass].rt.handle,
                  D3D12_RESOURCE_STATE_RENDER_TARGET,
                  D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      }
   }
}

static void init_targets(int api, struct video *v, d3d11_chain_t *c,
      struct video_viewport *vp)
{
   if (api == 10)
      d3d10_chain_init_render_targets(v, c, 40, 30, vp->dims);
   else if (api == 11)
      d3d11_chain_init_render_targets(v, c, 40, 30, vp->dims);
   else
      d3d12_chain_init_render_targets(v, c, 40, 30, vp);
}

/* A last pass the size of the viewport draws into each placement in every
 * turn, its OutputSize the turned one; one of another size takes a render
 * target, which goes once a later turn needs none */
static void check_turns(int api)
{
   struct context_vtable vtable = { clear };
   struct context context;
   struct video_shader preset;
   struct video_viewport vp;
   struct video v;
   d3d11_chain_t c;
   unsigned rot;
   memset(&preset, 0, sizeof(preset));
   memset(&v, 0, sizeof(v));
   context.lpVtbl  = &vtable;
   v.context       = &context;
   v.device        = &context;
   v.queue.cmd     = &context;
   preset.passes   = 1;
   vp.dims         = 80 | (60 << 16);
   vp.pos          = 7 | (9 << 16);
   for (rot = 0; rot < 4; rot++)
   {
      float w = (rot & 1u) ? 60.0f : 80.0f;
      float h = (rot & 1u) ? 80.0f : 60.0f;
      memset(&c, 0, sizeof(c));
      c.shader_preset = &preset;
      c.rot           = (uint8_t)rot;
      init_targets(api, &v, &c, &vp);
      CHECK(!c.pass[0].rt.handle);
      CHECK(c.pass[0].rt.size_data.x == w && c.pass[0].rt.size_data.y == h);
      CHECK(c.rt_rot == rot);
      if (api == 12)
      {
         CHECK(c.pass[0].viewport.Width == 80.0f);
         CHECK(c.pass[0].viewport.Height == 60.0f);
         CHECK(c.pass[0].scissorRect.right == 87);
         CHECK(c.pass[0].scissorRect.bottom == 69);
      }
   }

   preset.pass[0].fbo.flags  = FBO_SCALE_FLAG_VALID;
   preset.pass[0].fbo.type_x = preset.pass[0].fbo.type_y
      = RARCH_SCALE_ABSOLUTE;
   preset.pass[0].fbo.abs_x  = 80;
   preset.pass[0].fbo.abs_y  = 60;
   memset(&c, 0, sizeof(c));
   c.shader_preset = &preset;
   c.rot           = 1;
   init_targets(api, &v, &c, &vp);
   CHECK(c.pass[0].rt.handle && c.pass[0].rt.desc.Width == 80
         && c.pass[0].rt.desc.Height == 60);
   c.rot           = 0;
   init_targets(api, &v, &c, &vp);
   CHECK(!c.pass[0].rt.handle);
}

/* A viewport of the same size in each turn: the targets are sized again
 * when the turn's axes change, also after a frame drawn again moved the
 * chain's rotation on, and not otherwise */
static void check_metal_turns(void)
{
   static const unsigned turns[] = { 0, 1, 1, 3, 2, 0, 3, 0 };
   static const unsigned sized[] = { 1, 2, 2, 2, 3, 3, 4, 5 };
   metal_main_view_t view;
   struct video_shader preset;
   struct video_viewport vp;
   struct { unsigned rotation; } context;
   unsigned i;

   memset(&view, 0, sizeof(view));
   memset(&preset, 0, sizeof(preset));
   memset(&vp, 0, sizeof(vp));
   preset.passes    = 1;
   vp.dims          = 80 | (60 << 16);
   view.size.width  = 80;
   view.size.height = 60;
   view.shader      = &preset;
   view.viewport    = &vp;
   view.context     = (void*)&context;
   metal_sized      = 0;
   for (i = 0; i < sizeof(turns) / sizeof(turns[0]); i++)
   {
      context.rotation = turns[i];
      view.engine.rot  = (uint8_t)turns[i];
      metal_main_view_sync_viewport(&view);
      CHECK(metal_sized == sized[i]);
      CHECK((metal_sized_rot & 1u) == (turns[i] & 1u));
   }
}

int main(void)
{
   int api;
   for (api = 11; api <= 12; api++)
   {
      run_case(api, 1, 0, false); /* Final pass reads itself. */
      run_case(api, 3, 2, false); /* First pass reads final-pass feedback. */
      run_case(api, 3, 1, false); /* Feedback from an intermediate pass. */
      run_case(api, 3, 3, false); /* No feedback: final pass draws directly. */
   }
   /* A screen's own preset, its flags in the lent state */
   run_case(11, 1, 0, true);
   run_case(11, 3, 2, true);
   run_case(12, 1, 0, true);
   run_case(12, 3, 2, true);
   for (api = 10; api <= 12; api++)
      check_turns(api);
   check_metal_turns();
   if (!failures)
      puts("ok: D3D11/12 feedback allocation, initial contents, states, swaps and"
            " resize; D3D10/11/12 last pass in each turn; Metal targets"
            " follow the turn");
   return failures ? 1 : 0;
}
