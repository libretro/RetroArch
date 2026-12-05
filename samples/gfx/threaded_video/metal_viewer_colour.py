#!/usr/bin/env python3
"""Run the shipping Metal clone, the sampler an own chain's last render
target is placed with, and the own-preset build trigger and hold, with
Objective-C object operations stood in for."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / "gfx/drivers/metal.m").read_text(encoding="utf-8")

def method(signature):
    start = source.index(signature)
    return source[start:source.index("\n}\n", start) + 3]

clone = method("- (metal_view_chain_t *)_chainFrom:(engine_t *)from media:(BOOL)media\n{")
clone = clone.replace("- (metal_view_chain_t *)_chainFrom:(engine_t *)from media:(BOOL)media", "static metal_view_chain_t *clone(engine_t *from, bool media)")
history = method("static unsigned metal_engine_history(const engine_t *e)\n{")
clone = clone.replace("[self freeViewChain:c]", "free_chain(c)")
clone = clone.replace("id<MTLBuffer>", "object *").replace("src.length", "src->length")
clone, n = re.subn(r'RARCH_AUTORELEASE_R\(\[_context.device\s+newBufferWithLength:src->length\s+options:PLATFORM_METAL_RESOURCE_STORAGE_MODE\]\)', "new_buffer(src->length)", clone)
assert n == 1
release = method("- (void)freeViewChain:(metal_view_chain_t *)c\n{")
release = release.replace("- (void)freeViewChain:(metal_view_chain_t *)c", "static void free_chain(metal_view_chain_t *c)")
draw_pass = method("static void metal_views_draw_pass(metal_views_t *vs,\n      const struct metal_views_draw *d, metal_view_chain_t *c,\n      const video_views_rect_t *dst, const video_views_rect_t *cut)\n{")
placed = draw_pass[draw_pass.index("   if (final)"):draw_pass.index("   else if (")]
assert "setFragmentSamplerState:metal_views_final_sampler(vs, d, c)" in placed, \
    "a chain's last render target is placed without metal_views_final_sampler"
final_sampler = method("static id<MTLSamplerState> metal_views_final_sampler(metal_views_t *vs,\n      const struct metal_views_draw *d, const metal_view_chain_t *c)\n{")
final_sampler = final_sampler.replace("id<MTLSamplerState>", "object *")
own_held = method("static void metal_own_held(metal_views_t *vs,\n      video_views_own_tally_t *tally)\n{")
own_build = method("static void metal_views_own_build(metal_views_t *vs,\n      const video_views_map_t *map, bool views)\n{")
own_build, n = re.subn(r"\[vs->frameView makeTemplate:map->own_preset\[s\]\]", "make_template(map->own_preset[s])", own_build)
assert n == 1
fixture = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx/common/media_history_ring.h"
#define nil NULL
#define SLANG_CBUFFER_MAX 2
#define GFX_MAX_SHADERS 1
#define GFX_MAX_TEXTURES 1
#define GFX_MAX_FRAME_HISTORY 1
#define RARCH_FILTER_LINEAR 1
#define RARCH_FILTER_NEAREST 2
typedef struct object { unsigned refs,length; bool owned; } object;
typedef struct { void *data; unsigned size; } uniform_sem_t;
typedef struct { void *texture_data; } texture_sem_t;
typedef struct { uniform_sem_t *uniforms; int uniform_count; } cbuffer_sem_t;
typedef struct { texture_sem_t *textures; int texture_count; cbuffer_sem_t cbuffers[2]; } pass_semantics_t;
typedef struct { object *view; float size_data; } texture_t;
typedef struct { unsigned passes,luts,history_size; } preset;
typedef struct { int history_size; float simulated_size[1][4]; } slang_lent_t;
typedef struct {
   float mvp;
   gfx_media_history_ring_t *history_ring;
   struct { texture_t texture[2]; } frame;
   struct {
      object *buffers[2],*_state,*_viewerState;
      texture_t rt,feedback;
      pass_semantics_t semantics,viewer_semantics;
      float viewer_colour_rows[12];
   } pass[1];
   texture_t luts[1];
   const preset *shader;
   slang_lent_t *lent;
   unsigned unspec;
} engine_t;
typedef struct { engine_t engine;texture_t src16;gfx_media_history_ring_t history_ring; } metal_view_chain_t;
typedef struct { engine_t engine; } FrameView;
typedef struct { object *nearest,*linear; } metal_views_t;
struct metal_views_draw { object *sampler; };
static unsigned buffers,creates,fail_create;
static void drop(object *o) { if(o && !--o->refs && o->owned) { buffers--;free(o); } }
static void assign(object **dst,object *src)
{ if(src)src->refs++;drop(*dst);*dst=src; }
#define RARCH_STRUCT_ASSIGN(dst,src) assign(&(dst),(src))
static object *new_buffer(unsigned length)
{
   object *o;
   if(++creates==fail_create)return NULL;
   o=(object*)calloc(1,sizeof(*o));assert(o);o->owned=true;o->length=length;buffers++;return o;
}
ENGINE_HISTORY
RELEASE
CLONE
FINAL_SAMPLER
int main(void)
{
   FrameView self;
   preset shader={1,1,1};
   object objects[4];
   uniform_sem_t uniforms[4];texture_sem_t textures[2];
   unsigned i,mode;
   memset(&self,0,sizeof(self));memset(objects,0,sizeof(objects));memset(uniforms,0,sizeof(uniforms));
   for(i=0;i<4;i++) { objects[i].refs=1;objects[i].length=128; }
   self.engine.shader=&shader;self.engine.pass[0]._state=&objects[0];self.engine.pass[0]._viewerState=&objects[1];
   self.engine.pass[0].buffers[0]=self.engine.pass[0].buffers[1]=&objects[2];
   self.engine.luts[0].view=&objects[3];
   for(i=0;i<3;i++) { uniforms[i].data=self.engine.pass[0].viewer_colour_rows+4*i;uniforms[i].size=16; }
   self.engine.pass[0].viewer_semantics.cbuffers[0].uniforms=uniforms;
   self.engine.pass[0].viewer_semantics.cbuffers[0].uniform_count=3;
   textures[0].texture_data=&self.engine.luts[0].view;textures[1].texture_data=NULL;
   self.engine.pass[0].viewer_semantics.textures=textures;self.engine.pass[0].viewer_semantics.texture_count=1;
   for(mode=0;mode<2;mode++)
   {
      metal_view_chain_t *c=clone(&self.engine,mode!=0);
      assert(c && buffers==2 && c->engine.pass[0]._state==&objects[mode]);
      assert(c->history_ring.count==(mode?2u:0u));
      assert(c->engine.history_ring==(mode?&c->history_ring:NULL));
      if(mode)
      {
         assert(c->engine.pass[0].semantics.textures[0].texture_data==&c->engine.luts[0].view);
         for(i=0;i<3;i++) assert(c->engine.pass[0].semantics.cbuffers[0].uniforms[i].data==c->engine.pass[0].viewer_colour_rows+4*i);
      }
      assert(self.engine.pass[0].viewer_semantics.cbuffers[0].uniforms==uniforms);
      free_chain(c);assert(!buffers);
      for(i=0;i<4;i++) assert(objects[i].refs==1);
   }
   for(mode=1;mode<=2;mode++)
   {
      fail_create=creates+mode;
      assert(!clone(&self.engine,true));assert(!buffers);
      for(i=0;i<4;i++) assert(objects[i].refs==1);
   }
   {
      /* A template's: its lent preset and state, its history read from
       * the state, what points into its engine rebased, the rest kept */
      slang_lent_t lent;
      preset own={1,1,0};
      engine_t tpl;
      uniform_sem_t own_uniforms[3];texture_sem_t own_textures[2];
      metal_view_chain_t *c;
      memset(&lent,0,sizeof(lent));memset(&tpl,0,sizeof(tpl));
      memset(own_uniforms,0,sizeof(own_uniforms));memset(own_textures,0,sizeof(own_textures));
      lent.history_size=1;
      tpl.shader=&own;tpl.lent=&lent;tpl.pass[0]._state=&objects[0];
      tpl.pass[0].buffers[0]=&objects[2];tpl.luts[0].view=&objects[3];
      own_uniforms[0].data=tpl.pass[0].viewer_colour_rows;own_uniforms[0].size=16;
      own_uniforms[1].data=lent.simulated_size[0];own_uniforms[1].size=16;
      tpl.pass[0].semantics.cbuffers[0].uniforms=own_uniforms;tpl.pass[0].semantics.cbuffers[0].uniform_count=2;
      own_textures[0].texture_data=&tpl.luts[0].view;
      tpl.pass[0].semantics.textures=own_textures;tpl.pass[0].semantics.texture_count=1;
      c=clone(&tpl,true);
      assert(c && c->engine.shader==&own && c->engine.lent==&lent);
      assert(c->history_ring.count==2u && c->engine.history_ring==&c->history_ring);
      assert(c->engine.pass[0]._state==&objects[0] && objects[0].refs==2 && objects[3].refs==2);
      assert(c->engine.pass[0].semantics.cbuffers[0].uniforms[0].data==c->engine.pass[0].viewer_colour_rows);
      assert(c->engine.pass[0].semantics.cbuffers[0].uniforms[1].data==lent.simulated_size[0]);
      assert(c->engine.pass[0].semantics.textures[0].texture_data==&c->engine.luts[0].view);
      assert(buffers==1);
      free_chain(c);assert(!buffers);
      for(i=0;i<4;i++) assert(objects[i].refs==1);
   }
   {
      /* A last render target placed: an own chain's in its view's
       * filter, the others in the draw's */
      metal_views_t vs;
      struct metal_views_draw d;
      metal_view_chain_t c;
      slang_lent_t lent;
      object nearest,linear,sampler;
      memset(&c,0,sizeof(c));
      vs.nearest=&nearest;vs.linear=&linear;d.sampler=&sampler;
      c.engine.unspec=RARCH_FILTER_NEAREST;
      assert(metal_views_final_sampler(&vs,&d,&c)==&sampler);
      c.engine.lent=&lent;
      assert(metal_views_final_sampler(&vs,&d,&c)==&nearest);
      c.engine.unspec=RARCH_FILTER_LINEAR;
      assert(metal_views_final_sampler(&vs,&d,&c)==&linear);
   }
   puts("PASS Metal viewer: borrowed pipeline, rebased uniforms/LUTs, failed buffer allocations released, template clones, last target's sampler");
   return 0;
}
'''.replace("ENGINE_HISTORY", history).replace("RELEASE", release).replace("CLONE", clone).replace("FINAL_SAMPLER", final_sampler)
trigger = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "gfx/video_views.h"
#include "gfx/video_screen_shaders.h"
typedef struct metal_view_chain { int unused; } metal_view_chain_t;
typedef struct { video_views_own_t own; int own_named[RETRO_VIDEO_SCREENS_MAX]; } metal_views_t;
static metal_view_chain_t tpl;
static unsigned makes,finalized,last_slot;
static int last_gen;
static bool last_drawable,make_fails,writes_hdr;
static metal_view_chain_t *make_template(const struct video_shader *preset)
{ (void)preset;makes++;return make_fails?NULL:&tpl; }
static bool metal_own_writes_hdr(const metal_view_chain_t *c) { (void)c;return writes_hdr; }
static bool metal_vv_own_finalize(metal_views_t *vs,video_views_own_t *own,
      metal_view_chain_t *t,unsigned slot,int gen,bool drawable)
{ (void)vs;(void)own;(void)t;finalized++;last_slot=slot;last_gen=gen;last_drawable=drawable;return drawable; }
static void metal_vv_own_hold(video_views_own_tally_t *tally,unsigned slot,int gen)
{ int *low=&tally->held[slot];if(!*low||gen<*low)*low=gen; }
OWN_HELD
OWN_BUILD
int main(void)
{
   static metal_views_t vs;
   static video_views_map_t map;
   static video_screen_shaders_report_t report;
   static const char lent=0;
   const struct video_shader *preset=(const struct video_shader*)&lent;
   video_views_own_tally_t tally;
   map.own_preset[0]=map.own_preset[1]=preset;
   map.own_gen[0]=3;map.own_gen[1]=2;
   /* no report: nothing named or built */
   metal_views_own_build(&vs,&map,true);
   assert(!makes&&!vs.own_named[0]&&!vs.own_named[1]);
   /* two files never built: one built a frame, both held */
   map.own_report=&report;
   metal_views_own_build(&vs,&map,true);
   assert(makes==1&&finalized==1&&last_slot==0&&last_gen==3&&last_drawable);
   assert(vs.own_named[0]==3&&vs.own_named[1]==2&&vs.own.report==&report);
   memset(&tally,0,sizeof(tally));
   metal_own_held(&vs,&tally);
   assert(tally.held[0]==3&&tally.held[1]==2);
   /* slot 0's template kept: slot 1's built the next frame */
   vs.own.tpl[0]=&tpl;vs.own.tpl_gen[0]=3;
   retro_atomic_store_release_int(&report.built[0],3);
   metal_views_own_build(&vs,&map,true);
   assert(makes==2&&last_slot==1&&last_gen==2);
   /* built and not wanted: not again, though no template; wanted: again */
   vs.own.tpl[0]=NULL;
   retro_atomic_store_release_int(&report.built[1],2);
   metal_views_own_build(&vs,&map,true);
   assert(makes==2);
   retro_atomic_store_release_int(&report.wanted[0],1);
   metal_views_own_build(&vs,&map,true);
   assert(makes==3&&last_slot==0);
   /* views not drawn: held, not built */
   metal_views_own_build(&vs,&map,false);
   assert(makes==3&&vs.own_named[0]==3);
   /* failed or released, or named without a preset: neither */
   retro_atomic_store_release_int(&report.failed[0],3);
   retro_atomic_store_release_int(&report.released[1],2);
   metal_views_own_build(&vs,&map,true);
   assert(makes==3&&!vs.own_named[0]&&!vs.own_named[1]);
   retro_atomic_store_release_int(&report.failed[0],0);
   retro_atomic_store_release_int(&report.released[1],0);
   map.own_preset[0]=NULL;
   metal_views_own_build(&vs,&map,true);
   assert(makes==3&&!vs.own_named[0]&&vs.own_named[1]==2);
   /* a last pass writing HDR, or no template: the load fails */
   map.own_preset[0]=preset;
   writes_hdr=true;
   metal_views_own_build(&vs,&map,true);
   assert(makes==4&&last_slot==0&&!last_drawable);
   writes_hdr=false;make_fails=true;
   metal_views_own_build(&vs,&map,true);
   assert(makes==5&&!last_drawable);
   puts("PASS Metal own presets: one build a frame, never at a failed or released generation, every named one held");
   return 0;
}
'''.replace("OWN_HELD", own_held).replace("OWN_BUILD", own_build)
cc = shlex.split(os.environ.get("CC", "cc"))
with tempfile.TemporaryDirectory(prefix="metal-viewer-colour-") as directory:
    for name, code in (("test", fixture), ("own_build", trigger)):
        unit = Path(directory) / (name + ".c")
        exe = Path(directory) / (name + ".exe" if os.name == "nt" or "mingw" in " ".join(cc) else name)
        unit.write_bytes(code.encode("utf-8"))
        subprocess.run(cc + shlex.split(os.environ.get("CFLAGS", "")) + [
            "-I"+str(root), "-I"+str(root / "libretro-common/include"),
            "-std=gnu89", "-Wall", "-Wextra", "-Werror", "-Werror=declaration-after-statement",
            str(unit), "-o", str(exe)], check=True)
        subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
