/* See frame_upload_d3d10.py */
#include <stdio.h>
#include <string.h>
#include <boolean.h>
#include "gfx/video_defines.h"

static bool threaded;
static bool video_driver_thread_wrapper_active(void) { return threaded; }
#define GFX_INSTR_INC(x) ((void)0)
/* The drivers' shared check, over a frame info of what it reads */
#define RARCH_VIDEO_DRIVER_H__
#define __GFX_INSTRUMENT_H
#include <stdint.h>
typedef struct { bool frame_repeat; uint32_t frame_pixels_id; } video_frame_info_t;
#include "gfx/video_frame_held.h"

typedef int DXGI_FORMAT;
typedef const char *D3D10ShaderResourceView;
typedef const char *D3D10SamplerState;
struct video_shader { unsigned history_size; };
typedef struct { D3D10ShaderResourceView view; void *staging; } texture_t;
typedef struct
{
   struct video_shader *shader_preset;
   texture_t history[2];
   unsigned unspec;
} d3d10_chain_t;
typedef struct
{
   d3d10_chain_t chain;
   void *device;
   DXGI_FORMAT format;
   struct { texture_t texture; bool active; } sw_direct;
   struct
   {
      video_frame_held_t held;
      const void *preset;
      DXGI_FORMAT format;
      bool direct;
   } upload;
   D3D10SamplerState samplers[2][1];
} d3d10_video_t;
typedef struct
{
   void *texture_data;
   int stage_mask;
   int binding;
   unsigned filter;
   unsigned wrap;
} texture_sem_t;
#define RARCH_FILTER_UNSPEC 0

static bool lend, direct_fails;
static unsigned lends, directs, stagings;

static int d3d10_sw_lend_find(d3d10_video_t *d3d10, const void *frame,
      unsigned w, unsigned h, unsigned pitch, unsigned *x, unsigned *y)
{
   (void)d3d10; (void)frame; (void)w; (void)h; (void)pitch;
   *x = *y = 0;
   return 0;
}
static bool d3d10_frame_mem_push(d3d10_video_t *d3d10, const void *frame,
      unsigned w, unsigned h, unsigned pitch)
{
   (void)d3d10; (void)frame; (void)w; (void)h; (void)pitch;
   return false;
}
static bool d3d10_sw_lend_push(d3d10_video_t *d3d10, int slot, unsigned x,
      unsigned y, unsigned w, unsigned h)
{
   (void)d3d10; (void)slot; (void)x; (void)y; (void)w; (void)h;
   lends += lend;
   return lend;
}
static bool d3d10_sw_direct_upload(d3d10_video_t *d3d10, unsigned w,
      unsigned h, unsigned pitch, const void *frame)
{
   (void)d3d10; (void)w; (void)h; (void)pitch; (void)frame;
   directs += !direct_fails;
   return !direct_fails;
}
static void d3d10_update_texture(void *device, int w, int h, int pitch,
      DXGI_FORMAT format, const void *frame, texture_t *texture)
{
   (void)device; (void)w; (void)h; (void)pitch; (void)format; (void)frame;
   (void)texture;
   stagings++;
}

#include "upload.inc"

/* What a pass that reads Original, OriginalHistory1 and a LUT has bound */
static void bind(d3d10_video_t *d3d10, D3D10ShaderResourceView frame_view,
      D3D10ShaderResourceView *textures)
{
   static D3D10ShaderResourceView lut = "lut";
   struct { struct { texture_sem_t *textures; } semantics; } holder, *pass;
   texture_sem_t sems[4];
   texture_sem_t *texture_sem;
   D3D10SamplerState samplers[3];
   d3d10_chain_t *c = &d3d10->chain;
   memset(sems, 0, sizeof(sems));
   sems[0].texture_data = &c->history[0].view;
   sems[1].texture_data = &c->history[1].view;
   sems[2].texture_data = &lut;
   sems[0].stage_mask   = sems[1].stage_mask = sems[2].stage_mask = 1;
   sems[1].binding      = 1;
   sems[2].binding      = 2;
   pass                     = &holder;
   pass->semantics.textures = sems;
#include "textures.inc"
   (void)samplers;
}

static unsigned failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL %u: %s\n", \
   (unsigned)__LINE__, #x); failures++; } } while (0)

static char frame_a[4], frame_b[4];

static uint32_t pixels_id;

static void push(d3d10_video_t *d3d10, const void *frame, bool views,
      bool repeat)
{
   video_frame_info_t info;
   info.frame_repeat    = repeat;
   info.frame_pixels_id = pixels_id;
   lends = directs = stagings = 0;
   d3d10_frame_upload(d3d10, frame, 256, 224, 1024, views, &info);
}

int main(void)
{
   static d3d10_video_t v;
   static struct video_shader plain, other, keeps;
   D3D10ShaderResourceView textures[3];
   keeps.history_size          = 1;
   v.chain.history[0].view     = "history0";
   v.chain.history[1].view     = "history1";
   v.chain.history[0].staging  = &v;
   v.sw_direct.texture.view    = "direct";

   /* A preset without history reads the frame where it was written */
   v.chain.shader_preset = &plain;
   push(&v, frame_a, false, false);
   CHECK(directs == 1 && !stagings && v.sw_direct.active);
   bind(&v, v.sw_direct.active ? v.sw_direct.texture.view : NULL, textures);
   CHECK(!strcmp(textures[0], "direct"));
   CHECK(!strcmp(textures[1], "history1") && !strcmp(textures[2], "lut"));

   /* Redrawn, it is there already; a new frame in the same buffer, another
    * buffer or another preset is not */
   push(&v, frame_a, false, true);
   CHECK(!directs && !stagings && v.sw_direct.active);
   push(&v, frame_a, false, false);
   CHECK(directs == 1);
   push(&v, frame_b, false, true);
   CHECK(directs == 1);
   v.chain.shader_preset = &other;
   push(&v, frame_b, false, true);
   CHECK(directs == 1);

   /* One that keeps history has it in history[0], every time */
   v.chain.shader_preset = &keeps;
   push(&v, frame_a, false, false);
   CHECK(!directs && stagings == 1 && !v.sw_direct.active);
   push(&v, frame_a, false, true);
   CHECK(stagings == 1);
   bind(&v, v.sw_direct.active ? v.sw_direct.texture.view : NULL, textures);
   CHECK(!strcmp(textures[0], "history0"));
   /* Views beside it are drawn from where it was written */
   push(&v, frame_a, true, false);
   CHECK(directs == 1 && !stagings);

   /* Rendered into lent memory: copied from there, and read there again */
   v.chain.shader_preset = &plain;
   lend = true;
   push(&v, frame_a, false, false);
   CHECK(lends == 1 && !directs && !stagings && !v.sw_direct.active);
   push(&v, frame_a, false, true);
   CHECK(!lends && !directs && !stagings && !v.sw_direct.active);
   lend = false;

   /* No dynamic texture: staged */
   direct_fails = true;
   push(&v, frame_a, false, false);
   CHECK(stagings == 1 && !v.sw_direct.active);
   direct_fails = false;

   /* The wrapper can refill a frame's buffer: kept by the pixels' id,
    * and never without one */
   threaded = true;
   push(&v, frame_a, false, false);
   push(&v, frame_a, false, true);
   CHECK(directs == 1);
   pixels_id = 1;
   push(&v, frame_a, false, false);
   CHECK(directs == 1);
   push(&v, frame_a, false, true);
   CHECK(!directs && !stagings);
   pixels_id = 2;
   push(&v, frame_a, false, true);
   CHECK(directs == 1);

   if (!failures)
      printf("[pass] d3d10 software frame upload\n");
   return failures != 0;
}
