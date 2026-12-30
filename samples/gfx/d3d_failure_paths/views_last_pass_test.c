/* See views_last_pass.py: API is 10, 11 or 12 */
#include <stddef.h>
#include <stdio.h>

typedef struct { int left, top, right, bottom; } rect_t;
typedef struct { float Width, Height; } viewport_t;
typedef struct { int current_subframe, shader_subframes; } video_frame_info_t;
typedef struct { unsigned MiscFlags; } desc_t;
typedef struct
{
   void *handle;
   int rt_view;
   void *view;
   desc_t desc;
} texture_t;
typedef struct
{
   texture_t rt;
   viewport_t viewport;
   rect_t scissorRect;
} pass_t;
typedef struct { unsigned passes; } preset_t;
typedef struct
{
   preset_t *shader_preset;
   pass_t pass[2];
   texture_t history[1];
   unsigned draws;
} chain_t;

struct context;
typedef struct
{
   void (*OMSetRenderTargets)();
   void (*RSSetViewports)();
   void (*RSSetScissorRects)();
   void (*Draw)();
   void (*DrawInstanced)();
   void (*GenerateMips)();
} vtbl_t;
typedef struct context { const vtbl_t *lpVtbl; } context_t;

static unsigned binds[2];
static unsigned draws;

#if API == 12
typedef chain_t d3d12_filter_chain_t;
typedef pass_t d3d12_pass_t;
typedef texture_t d3d12_texture_t;
typedef void *D3D12Resource;
typedef context_t *D3D12GraphicsCommandList;
typedef rect_t D3D12_RECT;
typedef unsigned UINT;
typedef struct
{
   d3d12_filter_chain_t filter;
   struct { D3D12GraphicsCommandList cmd; } queue;
} d3d12_video_t;
#define FALSE 0
#define D3D12_RESOURCE_TRANSITION(cmd, res, from, to) ((void)(cmd))
#define d3d12_chain_history_data(c, p) (p)
#define d3d12_generate_mipmaps(cmd, tex, drv) ((void)(cmd))
#define d3d12_chain_bind_pass(drv, c, i, res, draw) (binds[i]++)
#elif API == 11
typedef chain_t d3d11_chain_t;
typedef pass_t d3d11_pass_t;
typedef texture_t d3d11_texture_t;
typedef void *D3D11ShaderResourceView;
typedef context_t *D3D11DeviceContext;
typedef struct
{
   d3d11_chain_t chain;
   D3D11DeviceContext context;
} d3d11_video_t;
#define D3D11_RESOURCE_MISC_GENERATE_MIPS 1
#define d3d11_chain_bind_pass(drv, c, i, view) (binds[i]++)
#else
#define D3D10_RESOURCE_MISC_GENERATE_MIPS 1
typedef chain_t d3d10_chain_t;
typedef pass_t d3d10_pass_t;
typedef texture_t d3d10_texture_t;
typedef context_t *D3D10Device;
typedef struct
{
   d3d10_chain_t chain;
   D3D10Device device;
} d3d10_video_t;
typedef void *D3D10ShaderResourceView;
#define d3d10_chain_bind_pass(drv, c, i, view) (binds[i]++)
#endif

static void nothing() { }
static void drawn() { draws++; }
static const vtbl_t vtbl = { nothing, nothing, nothing, drawn, drawn, nothing };

#include "render.inc"

/* Renders the main chain or a view's; its last pass has a target when
 * @target */
static int run(int main_chain, int target)
{
   static context_t context;
   static preset_t preset;
   static int texture;
   static chain_t view;
   chain_t *c;
#if API == 12
   static d3d12_video_t drv;
   drv.queue.cmd = &context;
   c             = main_chain ? &drv.filter : &view;
#elif API == 11
   static d3d11_video_t drv;
   drv.context   = &context;
   c             = main_chain ? &drv.chain : &view;
#else
   static d3d10_video_t drv;
   drv.device    = &context;
   c             = main_chain ? &drv.chain : &view;
#endif
   context.lpVtbl       = &vtbl;
   preset.passes        = 2;
   c->shader_preset     = &preset;
   c->pass[0].rt.handle = &texture;
   c->pass[1].rt.handle = target ? &texture : NULL;
   binds[0] = binds[1] = draws = 0;
#if API == 12
   return d3d12_chain_render(&drv, c, NULL, NULL) != NULL;
#elif API == 11
   return d3d11_chain_render(&drv, c, NULL, NULL) != NULL;
#else
   return d3d10_chain_render(&drv, c, NULL, NULL) != NULL;
#endif
}

static int check(const char *what, int ok)
{
   if (!ok)
      printf("[FAIL] d3d%d: %s\n", API, what);
   return !ok;
}

int main(void)
{
   int failed = 0;
   failed += check("a view's last pass is left to its draws",
         !run(0, 0) && binds[0] == 1 && !binds[1] && draws == 1);
   failed += check("a view's last pass with a target is drawn",
         run(0, 1) && binds[0] == 1 && binds[1] == 1 && draws == 2);
   failed += check("the main chain's last pass is left bound",
         !run(1, 0) && binds[0] == 1 && binds[1] == 1 && draws == 1);
   if (!failed)
      printf("[pass] d3d%d views' last pass\n", API);
   return failed != 0;
}
