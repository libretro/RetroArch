#!/usr/bin/env python3
"""Shipping viewer callback borrows HDR input without a conversion draw."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / "gfx/drivers/vulkan.c").read_text(encoding="utf-8")
start = source.index("static bool gfx_display_vk_media_shader_draw(")
function = source[start:source.index("\n}\n", start) + 3]
def extract(signature):
    start = source.index(signature)
    return source[start:source.index("\n}\n", start) + 3]

function = extract("static bool vulkan_media_planes_come(") + function

lifetime = "\n".join(extract(signature) for signature in (
    "static void vulkan_destroy_texture(",
    "static void vulkan_media_history_retain(",
    "static void vulkan_media_history_release(",
    "static void vulkan_deferred_textures_push(",
    "static void vulkan_deferred_textures_collect(",
    "static void vulkan_deferred_textures_tick(",
    "static void vulkan_deferred_textures_flush("))
fixture = r'''
#include <assert.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include <stddef.h>
#include <queues/mpsc_stack.h>
#include "gfx/common/hdr_viewer_colour.h"
#include "gfx/common/media_history.h"
#define VIDEO_SCALE_PACK(w,h) (((w)<<16)|(h))
#define VIDEO_SCALE_W(d) ((d)>>16)
#define VIDEO_SCALE_H(d) ((d)&65535)
#define VIDEO_POS_X(d) ((d)>>16)
#define VIDEO_POS_Y(d) ((d)&65535)
#define VK_FLAG_SDR_PIPELINE 1
#define VK_FORMAT_R16G16B16A16_SFLOAT 97
#define VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO 1
#define VK_SUBPASS_CONTENTS_INLINE 1
#define VK_NULL_HANDLE 0
#define VULKAN_DIRTY_DYNAMIC_BIT 1
#define VULKAN_IMAGE_LAYOUT_TRANSITION(...) ((void)0)
typedef struct { float x,y,width,height,minDepth,maxDepth; } VkViewport;
typedef struct { struct { int x,y; } offset; struct { unsigned width,height; } extent; } VkRect2D;
typedef struct { unsigned sType,renderPass,framebuffer; VkRect2D renderArea; } VkRenderPassBeginInfo;
typedef int64_t retro_time_t;
typedef struct { retro_time_t end; } cpu_features_bound_t;
#define VK_MEDIA_PLANES_WAIT_USEC 200000
typedef unsigned VkDevice;
typedef unsigned VkFence;
#define VULKAN_TEXTURE_STREAMED 1
#define VK_FORMAT_UNDEFINED 0
#define VK_IMAGE_LAYOUT_UNDEFINED 0
struct vk_texture {
   unsigned *mask_refs;
   unsigned image,view,format,history_view,history_refs,park_frames,levels;
   unsigned memory,buffer,type,flags,memory_type,dims,layout;
   size_t offset,stride,size,memory_size;
   void *mapped;
   struct vk_media_version *media_version;
   struct vk_media_pool *media_pool;
   struct vk_texture *media_owner;
   struct vk_planar_atlas *planar_atlas;
   uint64_t planar_draw_serial;
   cpu_features_bound_t planar_bound;
   bool immutable,planar_source,planar_waits;
   mpsc_stack_node_t park;
};
struct vk_planar_atlas_slot { struct vk_texture texture; uint64_t readers,serial,layout_serial; VkFence conversion; };
struct vk_planar_atlas { struct vk_planar_atlas_slot slots[4]; unsigned current; bool pending,tried,ready; };
struct vulkan_filter_chain_texture { unsigned image,view,dims,layout; };
#define VK_IMAGE_LAYOUT_GENERAL 1
typedef struct { unsigned image, hdr, metadata; float aspect; float rows[12]; void *owner; unsigned lease_view; void (*release)(void *); } vulkan_filter_chain_t;
struct image { unsigned image,framebuffer; };
struct context { unsigned current_frame_index,num_swapchain_images,device; };
typedef struct {
   mpsc_stack_t deferred_textures_in;
   mpsc_stack_node_t *deferred_textures;
   uint64_t media_submit_serial;
   gfx_media_history_t media_history[2];
   uintptr_t media_history_texture[2], media_last_texture;
   unsigned flags,keep_render_pass,cmd,media_shader_frame;
   bool media_shader_enabled,media_shader_tried[2];
   vulkan_filter_chain_t *media_shader_chain[2],*media_planar_chain[2],*filter_chain;
   unsigned media_movie[2];
   struct { unsigned keep_sdr_pass; struct image *target; } bloom;
   struct context *context;
   VkViewport vk_vp;
   struct { VkRect2D scissor; unsigned pipeline,dirty; } tracker;
   struct { float data[16]; } mvp_no_rot;
   struct { float menu_nits; struct { unsigned expand_gamut; } ubo_values; } hdr;
} vk_t;
static unsigned begun,ended,offscreen,viewport;
static unsigned input_dims,input_layout;
static void vulkan_planar_atlas_free(VkDevice d,struct vk_texture *t){(void)d;assert(!t->planar_atlas);}
static void vulkan_movie_input(struct vk_texture *t, struct vulkan_filter_chain_texture *i) { memset(i,0,sizeof(*i));i->image=t->image; }
static void vulkan_views_sync_params(vk_t *v,vulkan_filter_chain_t *c) { (void)v;(void)c; }
static void vulkan_filter_chain_notify_sync_index(vulkan_filter_chain_t *c,unsigned i) { (void)c;(void)i; }
static void vulkan_filter_chain_set_frame_count(vulkan_filter_chain_t *c,unsigned i) { (void)c;(void)i; }
static void vulkan_filter_chain_set_frame_direction(vulkan_filter_chain_t *c,int i) { (void)c;(void)i; }
static void vulkan_filter_chain_set_rotation(vulkan_filter_chain_t *c,unsigned i) { (void)c;(void)i; }
static void vulkan_filter_chain_set_core_aspect(vulkan_filter_chain_t *c,float f) { c->aspect=f; }
static uint32_t video_driver_get_frame_time_delta_usec(void) { return 20000; }
static float video_driver_get_original_fps(void) { return 50.0f; }
static void vulkan_filter_chain_set_frame_time_delta(vulkan_filter_chain_t *c,uint32_t t) { assert(t==20000);c->metadata|=1; }
static void vulkan_filter_chain_set_original_fps(vulkan_filter_chain_t *c,float fps) { assert(fps==50.0f);c->metadata|=2; }
static void vulkan_filter_chain_set_shader_subframes(vulkan_filter_chain_t *c,unsigned n) { assert(n==1);c->metadata|=4; }
static void vulkan_filter_chain_set_current_shader_subframe(vulkan_filter_chain_t *c,unsigned n) { assert(n==1);c->metadata|=8; }
static void vulkan_filter_chain_set_core_aspect_rot(vulkan_filter_chain_t *c,float f) { assert(f==c->aspect);c->metadata|=16; }
static bool converts=true;
static bool vulkan_filter_chain_converts_viewer(const vulkan_filter_chain_t *c) { (void)c;return converts; }
static void vulkan_filter_chain_set_viewer_colour(vulkan_filter_chain_t *c,const float *r) { memcpy(c->rows,r,sizeof(c->rows)); }
static void vulkan_filter_chain_set_input_texture_history(vulkan_filter_chain_t *c,const struct vulkan_filter_chain_texture *i, struct gfx_media_history *h) { (void)h;c->image=i->image;input_dims=i->dims;input_layout=i->layout; }
static void vulkan_filter_chain_set_source_hdr(vulkan_filter_chain_t *c,unsigned i) { (void)c;assert(!i); }
static void vulkan_filter_chain_set_hdr_mode(vulkan_filter_chain_t *c,unsigned i) { c->hdr=i; }
static void vulkan_filter_chain_build_offscreen_passes(vulkan_filter_chain_t *c,unsigned cmd,const VkViewport *vp) { (void)c;(void)cmd;assert(vp->width==320);offscreen++; }
static void vulkan_filter_chain_build_viewport_pass(vulkan_filter_chain_t *c,unsigned cmd,const VkViewport *vp,const float *m) { (void)c;(void)cmd;(void)vp;(void)m;viewport++; }
static void vulkan_filter_chain_end_frame(vulkan_filter_chain_t *c,unsigned cmd) { (void)c;(void)cmd; }
static void vkCmdBeginRenderPass(unsigned cmd,const VkRenderPassBeginInfo *r,unsigned mode) { (void)cmd;(void)mode;assert(r->framebuffer==4);begun++; }
static void vkCmdEndRenderPass(unsigned cmd) { (void)cmd;ended++; }
static bool chain_waits,planar_waits,planes_pay=true;
static bool vulkan_filter_chain_planes_pay(vulkan_filter_chain_t *c,unsigned source_dims,unsigned dims)
{ assert(c && source_dims==VIDEO_SCALE_PACK(320,240) && dims==source_dims);return planes_pay; }
static retro_time_t now_usec=1;
static unsigned bounds_begun;
static void cpu_features_bound_begin(cpu_features_bound_t *b,retro_time_t usec) { b->end=now_usec+usec;bounds_begun++; }
static retro_time_t cpu_features_bound_left(const cpu_features_bound_t *b) { return b->end>now_usec?b->end-now_usec:0; }
static vulkan_filter_chain_t *vulkan_media_chain(vk_t *v,unsigned kind,bool *waits)
{
   if((*waits=(kind&2)?planar_waits:chain_waits))return NULL;
   return (kind&2)?v->media_planar_chain[kind&1]:v->media_shader_chain[kind&1];
}
struct vk_media_version { struct vk_texture texture; };
static bool vulkan_media_pool_held(const struct vk_texture *t){return t->history_refs!=0;}
static unsigned pool_requests;
static bool needs_history;
static void vulkan_media_pool_get(vk_t *v,struct vk_texture *t){(void)v;(void)t;pool_requests++;}
static void vulkan_media_read(void *owner){(void)owner;}
static bool vulkan_filter_chain_uses_history(const vulkan_filter_chain_t *c){(void)c;return needs_history;}
static void vulkan_filter_chain_visit_history(const vulkan_filter_chain_t *c,void (*read)(void *))
{if(c->owner)read(c->owner);}
#define VK_PARKED_TEXTURE(node) ((struct vk_texture*)((char*)(node) - offsetof(struct vk_texture,park)))
static unsigned retired,views_deleted[512],images_deleted;
static void vkUnmapMemory(VkDevice device,unsigned memory){(void)device;(void)memory;}
static void vkDestroyImageView(VkDevice device,unsigned view,void *allocator)
{(void)device;(void)allocator;assert(view<512);assert(!views_deleted[view]++);}
static void vkDestroyImage(VkDevice device,unsigned image,void *allocator)
{(void)device;(void)image;(void)allocator;images_deleted++;}
static void vkDestroyBuffer(VkDevice device,unsigned buffer,void *allocator)
{(void)device;(void)buffer;(void)allocator;}
static void vkFreeMemory(VkDevice device,unsigned memory,void *allocator)
{(void)device;(void)memory;(void)allocator;}
static void vulkan_destroy_texture(VkDevice device,struct vk_texture *t);
static void vulkan_texture_retire(vk_t *v,struct vk_texture *t)
{assert(!t->history_refs);retired++;vulkan_destroy_texture(v->context->device,t);}
LIFETIME
static void vulkan_filter_chain_set_history_lease(vulkan_filter_chain_t *c,
      const struct vulkan_filter_chain_texture *texture,void *owner,
      void (*retain)(void *),void (*release)(void *))
{
   if(c->owner)c->release(c->owner);
   c->owner=owner;c->release=release;
   if(owner){retain(owner);c->lease_view=texture->view;}
}
FUNCTION
int main(void)
{
   vk_t v;
   vulkan_filter_chain_t chains[2];
   struct vk_texture texture;
   struct image target = { 3,4 };
   struct context context = { 0,3,7 };
   unsigned i;
   memset(&v,0,sizeof(v));memset(chains,0,sizeof(chains));memset(&texture,0,sizeof(texture));
   texture.image=9;texture.view=10;texture.format=97;
   v.media_shader_enabled=true;v.bloom.target=&target;v.context=&context;
   v.bloom.keep_sdr_pass=5;v.keep_render_pass=6;v.vk_vp.x=17;
   v.hdr.menu_nits=203;v.hdr.ubo_values.expand_gamut=2;
   v.media_shader_chain[0]=&chains[0];v.media_shader_chain[1]=&chains[1];
   for(i=0;i<3;i++)
   {
      v.flags=i==0 ? 1:0;texture.format=i==2 ? 37:97;
      assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      assert(chains[i==0 ? 1:0].image==texture.image);
      assert(chains[i==0 ? 1:0].metadata==31);
#ifdef VULKAN_HDR_SWAPCHAIN
      assert(chains[i==0 ? 1:0].rows[3]==(i==0 ? 1.0f:0.0f));
#else
      assert(!chains[i==0 ? 1:0].rows[3]);
#endif
      assert(v.vk_vp.x==17 && begun==2*(i+1) && ended==begun);
      assert(viewport==i+1 && offscreen==i+1);
   }
   /* A load is to build the chain: drawn without it, and nothing begun */
   chain_waits=true;
   assert(!gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
      VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
   assert(begun==6 && ended==6 && viewport==3 && offscreen==3 && v.vk_vp.x==17);
   chain_waits=false;
   /* A pass of it converts no HDR picture: those alone go without */
   converts=false;
   for(i=0;i<2;i++)
   {
      bool drawn;
      v.flags=1;texture.format=i ? 37:97;ended=begun=0;
      drawn=gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240));
#ifdef VULKAN_HDR_SWAPCHAIN
      assert(drawn==(i!=0) && ended==2*i && begun==ended);
#else
      assert(drawn && ended==2 && begun==ended);
#endif
      assert(v.vk_vp.x==17);
   }
   converts=true;v.flags=0;
   assert(!pool_requests);
   needs_history=true;
   assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
      VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
   assert(pool_requests==1);needs_history=false;
   texture.history_view=123;texture.immutable=true;
   v.flags=0;
   assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
      VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
   assert(texture.history_refs==1 && chains[0].lease_view==123);
   mpsc_stack_init(&v.deferred_textures_in);
   vulkan_deferred_textures_push(&v,&texture);
   for(i=0;i<20;i++)vulkan_deferred_textures_tick(&v);
   assert(!retired && texture.history_refs==1);
   vulkan_deferred_textures_flush(&v);
   assert(!retired && texture.history_refs==1 && v.deferred_textures);
   texture.history_view=0;
   assert(!gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
      VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
   texture.immutable=false;
   assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
      VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
   assert(!texture.history_refs);
   texture.history_view=123;
   for(i=0;i<3;i++){vulkan_deferred_textures_tick(&v);assert(!retired);}
   vulkan_deferred_textures_tick(&v);assert(retired==1 && !v.deferred_textures);
   assert(views_deleted[123]==1 && views_deleted[10]==1 && images_deleted==1);
   texture.image=11;texture.view=texture.history_view=124;
   vulkan_deferred_textures_push(&v,&texture);
   vulkan_deferred_textures_flush(&v);
   assert(retired==2 && !v.deferred_textures);
   assert(views_deleted[124]==1 && images_deleted==2 && !texture.history_view);
   {
      struct vk_planar_atlas atlas;
      vulkan_filter_chain_t planar_chain;
      memset(&atlas,0,sizeof(atlas));memset(&planar_chain,0,sizeof(planar_chain));
      texture.planar_source=true;texture.planar_atlas=&atlas;
      v.media_planar_chain[0]=&planar_chain;v.filter_chain=&chains[0];
      atlas.pending=true;atlas.current=2;atlas.slots[2].texture.image=77;
      v.media_submit_serial=50;context.current_frame_index=1;
      assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      assert(planar_chain.image==77 && input_dims==VIDEO_SCALE_PACK(320,240));
      assert(input_layout==VK_IMAGE_LAYOUT_GENERAL && atlas.slots[2].texture.layout==VK_IMAGE_LAYOUT_GENERAL);
      assert(atlas.slots[2].readers==2 && atlas.slots[2].serial==51);
      assert(texture.planar_draw_serial==51 && v.vk_vp.x==17);
      assert(atlas.slots[2].layout_serial==51);
      v.media_submit_serial=52;
      assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      assert(atlas.slots[2].layout_serial==51 && atlas.slots[2].serial==53);
      assert(!planar_chain.owner);
      /* Planes are on their way: no RGB chain is asked for until they
       * are late, or can't come, and one that is there draws */
      atlas.pending=false;v.media_submit_serial=60;
      v.media_shader_tried[0]=false;ended=offscreen=0;
      assert(!gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      assert(texture.planar_draw_serial==61 && !ended && !offscreen);
      atlas.tried=true;
      assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      atlas.ready=true;v.media_shader_tried[0]=true;
      assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      v.media_shader_tried[0]=false;now_usec+=VK_MEDIA_PLANES_WAIT_USEC-1;
      assert(!gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      now_usec++;
      assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      atlas.pending=true;
      assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      assert(!texture.planar_waits && bounds_begun==1);
      /* Enlarged, it is drawn from RGB, from its planes while a load
       * builds that chain, and RGB is drawn while one builds the planes' */
      planes_pay=false;chain_waits=true;planar_chain.image=chains[0].image=0;texture.image=12;
      assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      assert(planar_chain.image && !chains[0].image);
      chain_waits=false;planar_chain.image=0;
      assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      assert(!planar_chain.image && chains[0].image);
      planes_pay=true;planar_waits=true;chains[0].image=0;
      assert(gfx_display_vk_media_shader_draw(&v,(uintptr_t)&texture,
         VIDEO_SCALE_PACK(320,240),VIDEO_SCALE_PACK(640,480),0,VIDEO_SCALE_PACK(320,240)));
      assert(!planar_chain.image && chains[0].image);
      planar_waits=false;
      texture.planar_atlas=NULL;
   }
   puts("PASS: direct planar slot/logical dimensions/reader retirement, original texture/HDR input, immutable history lease, unload deferral and level-zero allocation failure");
   return 0;
}
'''.replace("FUNCTION",function).replace("LIFETIME",lifetime)
cc = shlex.split(os.environ.get("CC", "cc"))
with tempfile.TemporaryDirectory(prefix="viewer-vulkan-hdr-") as directory:
    unit = Path(directory) / "test.c"
    exe = Path(directory) / ("test.exe" if os.name == "nt" or "mingw" in " ".join(cc) else "test")
    unit.write_bytes(fixture.encode())
    for hdr in (False, True):
        subprocess.run(cc + shlex.split(os.environ.get("CFLAGS", "")) + [
            "-std=gnu89", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
            "-Wno-unused-variable", "-Werror=declaration-after-statement"] +
            (["-DVULKAN_HDR_SWAPCHAIN"] if hdr else []) + ["-DHAVE_RSLC", "-I" + str(root), "-I" + str(root / "libretro-common/include")] + [str(unit), "-o", str(exe)], check=True)
        subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
