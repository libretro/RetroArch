#!/usr/bin/env python3
"""Exercise the shipping D3D12 viewer clone, output encoding selection
and an own chain's retire behind the fence."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / "gfx/drivers/d3d12.c").read_text(encoding="utf-8")

def function(signature):
    # the definition, not a prototype
    start = re.search(re.escape(signature) + r'[^;{]*\{', source).start()
    return source[start:source.index("\n}\n", start) + 3]

fixture = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx/common/media_history_ring.h"
#define SLANG_CBUFFER_MAX 2
#define SLANG_NUM_BINDINGS 4
#define D3D12_FRAMES 2
#define D3D12_CHAIN_DRAWS 4
#define D3D12_CB_STRIDE(size) (((unsigned)(size) + 255u) & ~255u)
#define D3D12_DESCRIPTOR_HEAP_TYPE_RTV 1
#define D3D12_DESCRIPTOR_HEAP_FLAG_NONE 0
typedef struct { size_t ptr; } handle;
typedef struct object object;
struct vtable { void (*AddRef)(object *); };
struct object { struct vtable *lpVtbl; unsigned refs; };
typedef struct {
   struct { unsigned Type,NumDescriptors,Flags; } desc;
   object *handle;
   void *map;
   handle cpu,gpu;
   unsigned stride;
} heap;
typedef struct { unsigned SizeInBytes; } buffer_view;
typedef struct { void *data; unsigned size; } uniform_sem_t;
typedef struct { void *texture_data; } texture_sem_t;
typedef struct { uniform_sem_t *uniforms; int uniform_count; unsigned size; } cbuffer_sem_t;
enum glslang_format { SLANG_FORMAT_UNKNOWN,SLANG_FORMAT_A2B10G10R10_UNORM_PACK32,
   SLANG_FORMAT_R16G16B16A16_SFLOAT };
typedef struct {
   texture_sem_t *textures;
   int texture_count;
   cbuffer_sem_t cbuffers[2];
   bool explicit_format;
   enum glslang_format format;
   bool reads_sensors;
} pass_semantics_t;
typedef struct { handle rt_view; } texture;
typedef struct {
   object *pipe,*viewer_pipe,*alpha_pipe;
   pass_semantics_t semantics,viewer_semantics;
   object *buffers[2];
   buffer_view buffer_view[2];
   float viewer_colour_rows[12];
   handle samplers,textures,textures_alt;
   texture rt,feedback;
   handle samplers_nearest;
} d3d12_pass_t;
struct preset { unsigned passes; int hdr_mode; unsigned history_size; };
typedef struct {
   struct preset *shader_preset;
   void *lent,*tpl;
   unsigned refs;
   float frame_rect,output_size;
   texture luts[1];
   d3d12_pass_t pass[1];
   heap rtv_heap;
   handle tables;
   unsigned num_tables;
   gfx_media_history_ring_t history_ring;
   unsigned sensor_readers;
} d3d12_filter_chain_t;
typedef struct { float mvp[16],unit_mvp[16]; void *device; unsigned cpu_write_heap; struct { heap srv_heap; } desc; } d3d12_video_t;
static unsigned live_buffers,live_heaps,live_tables,creates,fail_create;
static int sensor_readers;
static void input_driver_shader_sensors_sync(unsigned *counted,unsigned n)
{ sensor_readers+=(int)n-(int)*counted;*counted=n; }
static void addref(object *o) { o->refs++; }
static struct vtable vt={addref};
static enum glslang_format glslang_hdr_output_encoding(struct preset *p,enum glslang_format f)
{ return p->hdr_mode==0 ? SLANG_FORMAT_UNKNOWN : p->hdr_mode==1 ?
   SLANG_FORMAT_A2B10G10R10_UNORM_PACK32 : p->hdr_mode==2 ? SLANG_FORMAT_R16G16B16A16_SFLOAT : f; }
static void d3d12_init_descriptor_heap(void *d,heap *h)
{ (void)d; h->handle=(object*)calloc(1,sizeof(object));assert(h->handle);h->map=h;h->cpu.ptr=64;h->stride=4;live_heaps++; }
static handle d3d12_descriptor_heap_range_alloc(heap *h,unsigned n)
{ handle r={128};(void)h;assert(n==8);live_tables++;return r; }
static void d3d12_cb_create(void *d,unsigned kind,buffer_view *v,unsigned bytes,object **out)
{
   (void)d;(void)kind;
   if (++creates==fail_create) return;
   /* One pass, so its view's last: room for each draw */
   assert(!(bytes%(D3D12_CHAIN_DRAWS*256)));
   *out=(object*)calloc(1,sizeof(object));assert(*out);v->SizeInBytes=bytes;live_buffers++;
}
static void d3d12_views_chain_destroy(d3d12_video_t *v,d3d12_filter_chain_t *c)
{
   unsigned i,j;(void)v;
   input_driver_shader_sensors_sync(&c->sensor_readers,0);
   for(i=0;i<c->shader_preset->passes;i++)
   {
      if(c->pass[i].pipe) c->pass[i].pipe->refs--;
      if(c->pass[i].alpha_pipe) c->pass[i].alpha_pipe->refs--;
      free(c->pass[i].semantics.textures);
      for(j=0;j<2;j++)
      {
         free(c->pass[i].semantics.cbuffers[j].uniforms);
         if(c->pass[i].buffers[j]) { free(c->pass[i].buffers[j]);live_buffers--; }
      }
   }
   if(c->rtv_heap.handle) { free(c->rtv_heap.handle);live_heaps--; }
   if(c->tables.ptr) live_tables--;
   free(c);
}
SENSORS_SYNC
CLONE
OUTPUT_MODE
int main(void)
{
   d3d12_video_t v;
   d3d12_filter_chain_t src;
   struct preset preset={1,-1,2};
   object core={&vt,1},viewer={&vt,1},alpha={&vt,1},buffer={&vt,1};
   uniform_sem_t uniforms[5];texture_sem_t textures[2];
   unsigned i,mode;
   memset(&v,0,sizeof(v));memset(&src,0,sizeof(src));memset(uniforms,0,sizeof(uniforms));
   src.shader_preset=&preset;src.pass[0].pipe=&core;src.pass[0].viewer_pipe=&viewer;
   src.pass[0].alpha_pipe=&alpha;
   for(i=0;i<3;i++) { uniforms[i].data=src.pass[0].viewer_colour_rows+4*i;uniforms[i].size=16; }
   uniforms[3].data=&v.mvp;uniforms[3].size=sizeof(v.mvp);
   src.pass[0].semantics.cbuffers[0].uniforms=uniforms;
   src.pass[0].semantics.cbuffers[0].uniform_count=4;
   textures[0].texture_data=&src.luts[0];textures[1].texture_data=NULL;
   src.pass[0].viewer_semantics.textures=textures;src.pass[0].viewer_semantics.texture_count=1;
   src.pass[0].viewer_semantics.cbuffers[0].uniforms=uniforms;
   src.pass[0].viewer_semantics.cbuffers[0].uniform_count=4;
   src.pass[0].buffers[0]=src.pass[0].buffers[1]=&buffer;
   src.pass[0].semantics.cbuffers[0].size=256;src.pass[0].semantics.cbuffers[1].size=512;
   src.pass[0].viewer_semantics.cbuffers[0].size=512;src.pass[0].viewer_semantics.cbuffers[1].size=768;
   for(mode=0;mode<2;mode++)
   {
      d3d12_filter_chain_t *c=d3d12_chain_clone(&v,&src,mode!=0);
      assert(c && live_buffers==2 && live_tables==1 && live_heaps==1);
      assert(c->history_ring.count==(mode ? 3u : 0u));
      assert(c->history_ring.order==(unsigned*)(c+1));
      assert(c->pass[0].pipe==(mode ? &viewer : &core));
      assert(c->pass[0].alpha_pipe==(mode ? NULL : &alpha) && alpha.refs==(mode ? 1u : 2u));
      assert(c->pass[0].buffer_view[0].SizeInBytes==(mode ? 512u : 256u));
      assert(c->pass[0].buffer_view[1].SizeInBytes==(mode ? 768u : 512u));
      assert(c->pass[0].semantics.cbuffers[0].uniforms[3].data==
            (mode ? (void*)&v.unit_mvp : (void*)&v.mvp));
      assert(uniforms[3].data==&v.mvp);
      if(mode)
      {
         assert(c->pass[0].semantics.textures[0].texture_data==&c->luts[0]);
         for(i=0;i<3;i++) assert(c->pass[0].semantics.cbuffers[0].uniforms[i].data==c->pass[0].viewer_colour_rows+4*i);
      }
      assert(src.pass[0].viewer_semantics.cbuffers[0].uniforms==uniforms);
      d3d12_views_chain_destroy(&v,c);
      assert(core.refs==1 && viewer.refs==1 && alpha.refs==1 && !live_buffers && !live_tables && !live_heaps);
   }
   for(mode=1;mode<=2;mode++)
   {
      fail_create=creates+mode;
      assert(!d3d12_chain_clone(&v,&src,false));
      assert(core.refs==1 && viewer.refs==1 && alpha.refs==1 && !live_buffers && !live_tables && !live_heaps);
      fail_create=creates+mode;
      assert(!d3d12_chain_clone(&v,&src,true));
      assert(core.refs==1 && viewer.refs==1 && alpha.refs==1 && !live_buffers && !live_tables && !live_heaps);
   }
   src.pass[0].viewer_pipe=NULL;fail_create=0;
   { d3d12_filter_chain_t *c=d3d12_chain_clone(&v,&src,true);
     assert(c && c->pass[0].pipe==&core && c->pass[0].alpha_pipe==&alpha);
     d3d12_views_chain_destroy(&v,c);assert(alpha.refs==1); }
   /* A screen's template: its clone holds it, reads its samplers and
    * counts its pass reading sensors while it lives */
   { int lent;d3d12_filter_chain_t *c;src.lent=&lent;src.refs=1;
     src.pass[0].semantics.reads_sensors=true;
     src.pass[0].samplers.ptr=5;src.pass[0].samplers_nearest.ptr=6;
     c=d3d12_chain_clone(&v,&src,false);
     assert(c && c->tpl==&src && src.refs==2 && c->lent==&lent);
     assert(c->pass[0].samplers.ptr==5 && c->pass[0].samplers_nearest.ptr==6
         && sensor_readers==1);
     d3d12_views_chain_destroy(&v,c);assert(!sensor_readers);
     src.lent=NULL;src.pass[0].semantics.reads_sensors=false; }
   src.pass[0].semantics.format=SLANG_FORMAT_R16G16B16A16_SFLOAT;
   assert(d3d12_viewer_output_mode(&src)==0);
   src.pass[0].semantics.explicit_format=true;
   assert(d3d12_viewer_output_mode(&src)==2);
   src.pass[0].semantics.format=SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
   assert(d3d12_viewer_output_mode(&src)==1);
   preset.hdr_mode=0;assert(d3d12_viewer_output_mode(&src)==0);
   preset.hdr_mode=2;assert(d3d12_viewer_output_mode(&src)==2);
   preset.hdr_mode=1;assert(d3d12_viewer_output_mode(&src)==1);
   puts("PASS D3D12 viewer: prebuilt pipeline, inset pipeline, rebased bindings, allocation failures, SDR/linear/PQ output");
   return 0;
}
'''.replace("CLONE", function("static d3d12_filter_chain_t *d3d12_chain_clone(")).replace(
    "OUTPUT_MODE", function("static unsigned d3d12_viewer_output_mode(")).replace(
    "SENSORS_SYNC", function("static void d3d12_sensor_readers_sync("))
# An own chain retired behind the fence holds its generation: the main
# thread frees a preset only once no chain of it is left to read it.
retire = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx/video_views.h"
#define VIDEO_SCREEN_SHADERS_SLOTS RETRO_VIDEO_SCREENS_MAX
struct video_screen_shaders_report
{
   retro_atomic_int_t built[VIDEO_SCREEN_SHADERS_SLOTS];
   retro_atomic_int_t failed[VIDEO_SCREEN_SHADERS_SLOTS];
   retro_atomic_int_t refused[VIDEO_SCREEN_SHADERS_SLOTS];
   retro_atomic_int_t released[VIDEO_SCREEN_SHADERS_SLOTS];
   retro_atomic_int_t wanted[VIDEO_SCREEN_SHADERS_SLOTS];
};
typedef unsigned long long UINT64;
typedef struct iunknown IUnknown;
struct iunknown { struct { unsigned long (*Release)(IUnknown *); } *lpVtbl; };
typedef struct { int unused; } d3d12_texture_t;
typedef struct fence fence_t;
struct fence_vtbl { UINT64 (*GetCompletedValue)(fence_t *); };
struct fence { struct fence_vtbl *lpVtbl; };
/* A screen's preset, as the main thread frees it */
struct own_preset { int slot, gen; bool freed; };
typedef struct d3d12_filter_chain
{
   struct own_preset *lent;
   const void *shader_preset;
   bool whole;
} d3d12_filter_chain_t;
@@RETIRED@@
typedef struct
{
   struct { void *handle; fence_t *fence; UINT64 fenceValue; } queue;
   struct d3d12_retired *retired;
   unsigned retired_count, retired_cap;
   struct { video_views_own_t own; video_views_chains_t chains; } views;
} d3d12_video_t;
static UINT64 completed;
static unsigned destroyed, textures;
static UINT64 fence_done(fence_t *f) { (void)f; return completed; }
static void d3d12_release_texture(void *d, d3d12_texture_t *t) { (void)d; (void)t; textures++; }
static bool d3d12_retired_push(d3d12_video_t *d3d12, const struct d3d12_retired *r);
static void d3d12_views_chain_destroy(d3d12_video_t *d, d3d12_filter_chain_t *c)
{
   assert(!c->lent->freed);
   destroyed++;
   /* a template going with its last clone retires its LUTs */
   if (c->lent->slot == 2)
   {
      struct d3d12_retired r;
      memset(&r, 0, sizeof(r));
      r.texture = (d3d12_texture_t*)calloc(1, sizeof(*r.texture));
      r.fence   = d->queue.fenceValue + 1;
      assert(r.texture);
      if (!d3d12_retired_push(d, &r))
         abort();
   }
   free(c);
}
@@RING@@
@@OWN_RETIRE@@
#define VV_FN(name) d3d12_vv_##name
#define VV_DRV d3d12_video_t
#define VV_CHAIN d3d12_filter_chain_t
#define VV_OWN_FREE(p, c) ((void)(p), (void)(c), abort())
@@OWN_RETIRE_DEFINE@@
@@OWN_HELD_DEFINE@@
static void d3d12_own_held(d3d12_video_t *d3d12,
      video_views_own_tally_t *tally);
@@VV_FNS@@
/* own_settle as the screen moves to another file: its chain retired */
static bool d3d12_vv_own_settle(d3d12_video_t *drv, video_views_own_t *own,
      video_views_chains_t *set, const video_views_map_t *map,
      unsigned wanted, unsigned placed, unsigned images_wanted,
      unsigned images_placed, video_views_own_tally_t *tally)
{
   unsigned i;
   (void)own; (void)wanted; (void)placed; (void)images_wanted; (void)images_placed;
   memset(tally, 0, sizeof(*tally));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (set->own[i] && !d3d12_vv_own_retire(drv, set, i))
         abort();
   return map->own_report != NULL;
}
static void d3d12_vv_own_templates(d3d12_video_t *drv, video_views_own_t *own,
      const video_views_map_t *map, video_views_own_tally_t *tally)
{ (void)drv; (void)own; (void)map; (void)tally; }
@@SETTLE@@
/* A frame: the fence ring ticked at its top, its own chains settled,
 * then the main thread frees what was released */
static void frame(d3d12_video_t *d3d12, video_views_map_t *map,
      struct own_preset *p)
{
   d3d12_retired_tick(d3d12);
   d3d12_vv_own_settle_templates(d3d12, &d3d12->views.own,
         &d3d12->views.chains, map, 0, 0, 0, 0);
   if (retro_atomic_load_acquire_int(&map->own_report->released[p->slot]) >= p->gen)
      p->freed = true;
}
int main(void)
{
   static d3d12_video_t d3d12;
   static video_views_map_t map;
   static struct video_screen_shaders_report report;
   static struct own_preset preset = { 1, 3, false };
   static struct fence_vtbl vt = { fence_done };
   fence_t fence;
   d3d12_filter_chain_t *c = (d3d12_filter_chain_t*)calloc(1, sizeof(*c));
   assert(c);
   fence.lpVtbl           = &vt;
   d3d12.queue.handle     = &d3d12;
   d3d12.queue.fence      = &fence;
   d3d12.queue.fenceValue = 10;
   completed              = 10;
   map.own_report         = &report;
   map.own_gen[1]         = 4;
   c->lent                = &preset;
   d3d12.views.chains.own[0]      = c;
   d3d12.views.chains.own_slot[0] = 1;
   d3d12.views.chains.own_gen[0]  = 3;
   frame(&d3d12, &map, &preset);
   assert(d3d12.retired_count == 1 && !destroyed);
   assert(!preset.freed);
   completed = 11;
   frame(&d3d12, &map, &preset);
   assert(destroyed == 1 && !d3d12.retired_count && preset.freed);
   /* Releases that retire more, past the ring's room, while it ticks */
   {
      static struct own_preset luts = { 2, 5, false };
      unsigned i;
      for (i = 0; i < 17; i++)
      {
         struct d3d12_retired r;
         memset(&r, 0, sizeof(r));
         r.chain = (d3d12_filter_chain_t*)calloc(1, sizeof(*r.chain));
         assert(r.chain);
         r.chain->lent = &luts;
         r.fence       = 12;
         assert(d3d12_retired_push(&d3d12, &r));
      }
      d3d12.queue.fenceValue = 12;
      completed              = 12;
      d3d12_retired_tick(&d3d12);
      assert(destroyed == 18 && d3d12.retired_count == 17 && !textures);
      completed = 13;
      d3d12_retired_tick(&d3d12);
      assert(textures == 17 && !d3d12.retired_count);
   }
   free(d3d12.retired);
   puts("PASS D3D12 own chain retired: its generation held till its fence passes, releases retiring more");
   return 0;
}
'''
draw = (root / "gfx/video_views_draw.h").read_text(encoding="utf-8")

def struct(name):
    start = source.index(name + "\n{")
    return source[start:source.index("\n};\n", start) + 4]

def shared(signature):
    start = draw.index(signature)
    return draw[start:draw.index("\n}\n", start) + 3]

for placeholder, text in (
        ("@@RETIRED@@", struct("struct d3d12_retired")),
        ("@@RING@@", "".join(function(s) for s in (
            "static void d3d12_retired_release(", "static bool d3d12_retired_read(",
            "static void d3d12_retired_tick(",
            "static bool d3d12_retired_push("))),
        ("@@OWN_RETIRE@@", function("static bool d3d12_own_retire(")),
        ("@@OWN_RETIRE_DEFINE@@", re.search(r"^#define VV_OWN_RETIRE\(.*$", source, re.M)[0]),
        ("@@OWN_HELD_DEFINE@@", re.search(r"^#define VV_OWN_HELD\(.*$", source, re.M)[0]),
        ("@@VV_FNS@@", "".join(shared(s) for s in (
            "static bool VV_FN(own_retire)(", "static void VV_FN(own_hold)(",
            "static void VV_FN(own_release)("))),
        ("@@SETTLE@@", function("static void d3d12_own_held(")
            + shared("static void VV_FN(own_settle_templates)("))):
    retire = retire.replace(placeholder, text)

cc = shlex.split(os.environ.get("CC", "cc"))
with tempfile.TemporaryDirectory(prefix="d3d12-viewer-colour-") as directory:
    for name, code in (("test", fixture), ("retire", retire)):
        unit = Path(directory) / (name + ".c")
        exe = Path(directory) / (name + (".exe" if os.name == "nt" or "mingw" in " ".join(cc) else ""))
        unit.write_bytes(code.encode("utf-8"))
        subprocess.run(cc + shlex.split(os.environ.get("CFLAGS", "")) + [
            "-std=gnu89", "-Wall", "-Wextra", "-Werror", "-Werror=declaration-after-statement",
            "-I" + str(root), "-I" + str(root / "libretro-common/include"),
            str(unit), "-o", str(exe)], check=True)
        subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
