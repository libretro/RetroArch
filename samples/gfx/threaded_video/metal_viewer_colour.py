#!/usr/bin/env python3
"""Run the shipping Metal clone, the sampler an own chain's last render
target is placed with, the own-preset template hook and an own clone's
count of its passes reading sensors, with
Objective-C object operations stood in for; the build and hold are
video_views_draw.h's, bound in."""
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
clone, n = re.subn(r'RARCH_AUTORELEASE_R\(\[_context->device\s+newBufferWithLength:src->length\s+options:PLATFORM_METAL_RESOURCE_STORAGE_MODE\]\)', "new_buffer(src->length)", clone)
assert n == 1
release = method("- (void)freeViewChain:(metal_view_chain_t *)c\n{")
release = release.replace("- (void)freeViewChain:(metal_view_chain_t *)c", "static void free_chain(metal_view_chain_t *c)")
draw_pass = method("static void metal_views_draw_pass(metal_views_t *vs,\n      const struct metal_views_draw *d, metal_view_chain_t *c,\n      const video_views_rect_t *dst, const video_views_rect_t *cut)\n{")
placed = draw_pass[draw_pass.index("   if (final)"):draw_pass.index("   else if (")]
assert "setFragmentSamplerState:metal_views_final_sampler(vs, d, c)" in placed, \
    "a chain's last render target is placed without metal_views_final_sampler"
final_sampler = method("static id<MTLSamplerState> metal_views_final_sampler(metal_views_t *vs,\n      const struct metal_views_draw *d, const metal_view_chain_t *c)\n{")
final_sampler = final_sampler.replace("id<MTLSamplerState>", "object *")
sensors = method("static void metal_sensor_readers_sync(const engine_t *e, unsigned *counted)\n{")
own_clone = method("static metal_view_chain_t *metal_own_clone(metal_views_t *vs,\n      metal_view_chain_t *tpl)\n{")
own_clone, n = re.subn(r"\[vs->frameView makeViewChainOf:tpl\]", "((void)vs, clone(&tpl->engine, false))", own_clone)
assert n == 1
own_unref = method("static void metal_own_unref(metal_views_t *vs, metal_view_chain_t *c)\n{")
own_unref, n = re.subn(r"\[vs->frameView freeViewChain:c\]", "free_chain(c)", own_unref)
assert n == 1
begin_tpl = method("- (metal_view_chain_t *)beginTemplate:(const struct video_shader *)preset\n{")
begin_tpl = begin_tpl.replace("- (metal_view_chain_t *)beginTemplate:(const struct video_shader *)preset",
                              "static metal_view_chain_t *begin_template(FrameView *self, const struct video_shader *preset)")
begin_tpl = begin_tpl.replace("[self freeViewChain:c]", "free_chain(c)").replace("_engine.mvp", "self->engine.mvp")
step_tpl = method("- (int)stepTemplate:(metal_view_chain_t *)c\n{")
step_tpl = step_tpl.replace("- (int)stepTemplate:(metal_view_chain_t *)c",
                            "static int step_template(FrameView *self, metal_view_chain_t *c)")
step_tpl, n = re.subn(r"\[self _buildShaderPass:c->build_pass shader:c->engine\.shader\s+lent:c->engine\.lent engine:&c->engine\]",
                      "build_pass(self, c->build_pass, c->engine.shader, c->engine.lent, &c->engine)", step_tpl)
assert n == 1
step_tpl, n = re.subn(r"\[self _buildShaderLuts:c->engine\.shader engine:&c->engine\]",
                      "build_luts(self, c->engine.shader, &c->engine)", step_tpl)
assert n == 1
cancel_tpl = method("- (void)cancelTemplate:(metal_view_chain_t *)c\n{")
cancel_tpl = cancel_tpl.replace("- (void)cancelTemplate:(metal_view_chain_t *)c",
                                "static void cancel_template(FrameView *self, metal_view_chain_t *c)")
cancel_tpl = cancel_tpl.replace("[self freeViewChain:c]", "((void)self, free_chain(c))")
own_begin = method("static void *metal_own_begin(metal_views_t *vs,\n      const struct video_shader *preset)\n{")
own_begin, n = re.subn(r"\[vs->frameView beginTemplate:preset\]", "begin_template(vs->frameView, preset)", own_begin)
assert n == 1
own_step = method("static int metal_own_step(metal_views_t *vs, void *build,\n      metal_view_chain_t **tpl_out, bool *drawable)\n{")
own_step, n = re.subn(r"\[vs->frameView stepTemplate:c\]", "step_template(vs->frameView, c)", own_step)
assert n == 1
own_cancel = method("static void metal_own_cancel(metal_views_t *vs, void *build)\n{")
own_cancel, n = re.subn(r"\[vs->frameView cancelTemplate:\(metal_view_chain_t \*\)build\]",
                        "cancel_template(vs->frameView, (metal_view_chain_t *)build)", own_cancel)
assert n == 1
for binding in ("#define VV_OWN_BEGIN(p, preset)         metal_own_begin(p, preset)",
                "#define VV_OWN_STEP(p, b, tpl, ok)      metal_own_step(p, b, tpl, ok)",
                "#define VV_OWN_CANCEL(p, b)             metal_own_cancel(p, b)",
                "#define VV_OWN_HELD(p, t)               metal_vv_own_named_hold((p)->own_named, t)"):
    assert binding in source, "metal.m binds no " + binding.split()[1]
assert re.search(r"metal_vv_own_build\(&_views, &_views\.own, &video_info->views,\s+_views\.own_named,", source), \
    "the frame builds its own presets without video_views_draw.h's own_build"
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
typedef struct { texture_sem_t *textures; int texture_count; cbuffer_sem_t cbuffers[2]; bool reads_sensors; } pass_semantics_t;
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
typedef struct metal_view_chain { engine_t engine;texture_t src16;gfx_media_history_ring_t history_ring;
   struct metal_view_chain *tpl;unsigned refs,build_pass,sensor_readers; } metal_view_chain_t;
typedef struct { engine_t engine; } FrameView;
typedef struct { object *nearest,*linear; } metal_views_t;
struct metal_views_draw { object *sampler; };
static unsigned buffers,creates,fail_create;
static int sensor_readers;
static void input_driver_shader_sensors_sync(unsigned *counted,unsigned n)
{ sensor_readers+=(int)n-(int)*counted;*counted=n; }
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
SENSOR_COUNT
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
      {
         /* An own chain's clone holds its template and counts its pass
          * reading sensors while it lives */
         metal_views_t vs;
         metal_view_chain_t holder;
         memset(&vs,0,sizeof(vs));memset(&holder,0,sizeof(holder));
         tpl.pass[0].semantics.reads_sensors=true;
         holder.engine=tpl;holder.refs=1;
         c=metal_own_clone(&vs,&holder);
         assert(c && c->tpl==&holder && c->refs==1 && holder.refs==2);
         assert(sensor_readers==1);
         free_chain(c);assert(!buffers && !sensor_readers);
      }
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
'''.replace("ENGINE_HISTORY", history).replace("RELEASE", release).replace("CLONE", clone).replace("FINAL_SAMPLER", final_sampler).replace("SENSOR_COUNT", sensors + own_clone)
trigger = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx/video_views.h"
#define nil NULL
#define YES true
#define NO false
#define GFX_MAX_SHADERS 4
#define GFX_MAX_TEXTURES 2
#define GFX_MAX_FRAME_HISTORY 1
#define SLANG_CBUFFER_MAX 2
typedef bool BOOL;
typedef struct object { unsigned refs; bool owned; } object;
typedef struct { void *data; } uniform_sem_t;
typedef struct { uniform_sem_t *uniforms; } cbuffer_sem_t;
typedef struct { void *textures; cbuffer_sem_t cbuffers[SLANG_CBUFFER_MAX]; } pass_semantics_t;
typedef struct { object *view; } texture_t;
struct video_shader { unsigned passes, luts; };
typedef struct { char *vertex[GFX_MAX_SHADERS]; char *fragment[GFX_MAX_SHADERS]; } slang_lent_t;
typedef struct {
   float mvp;
   const struct video_shader *shader;
   slang_lent_t *lent;
   texture_t luts[GFX_MAX_TEXTURES];
   struct { texture_t texture[GFX_MAX_FRAME_HISTORY + 1]; } frame;
   struct {
      texture_t rt, feedback;
      object *_state, *buffers[SLANG_CBUFFER_MAX];
      pass_semantics_t semantics;
   } pass[GFX_MAX_SHADERS];
} engine_t;
typedef struct metal_view_chain {
   engine_t engine;
   texture_t src16;
   struct metal_view_chain *tpl;
   unsigned refs, build_pass, sensor_readers;
} metal_view_chain_t;
typedef struct { engine_t engine; } FrameView;
typedef struct { FrameView *frameView; } metal_views_t;
static unsigned live_objects, lent_frees, chains_freed, pass_calls, luts_calls;
static unsigned passes_built[GFX_MAX_SHADERS];
static int fail_pass = -1;
static bool fail_luts, writes_hdr;
static void input_driver_shader_sensors_sync(unsigned *counted, unsigned n)
{ *counted = n; }
static void drop(object *o) { if (o && !--o->refs && o->owned) { live_objects--; free(o); } }
static void assign(object **dst, object *src)
{ if (src) src->refs++; drop(*dst); *dst = src; }
#define RARCH_STRUCT_ASSIGN(dst, src) assign(&(dst), (src))
static object *alloc_object(void)
{
   object *o = (object *)calloc(1, sizeof(*o));
   assert(o);
   o->refs = 1;
   o->owned = true;
   live_objects++;
   return o;
}
static void slang_lent_free(slang_lent_t *lent)
{
   unsigned i;
   if (!lent)
      return;
   for (i = 0; i < GFX_MAX_SHADERS; i++)
   {
      free(lent->vertex[i]);
      free(lent->fragment[i]);
   }
   free(lent);
   lent_frees++;
}
static bool build_pass(FrameView *self, unsigned i, const struct video_shader *shader,
      slang_lent_t *lent, engine_t *e)
{
   (void)self;
   assert(shader && lent && i < shader->passes);
   pass_calls++;
   /* Allocate pass resources before fail_pass triggers to exercise partial-build cleanup. */
   e->pass[i]._state = alloc_object();
   e->pass[i].buffers[0] = alloc_object();
   e->pass[i].semantics.textures = malloc(16);
   assert(e->pass[i].semantics.textures);
   e->pass[i].semantics.cbuffers[0].uniforms = (uniform_sem_t *)malloc(16);
   assert(e->pass[i].semantics.cbuffers[0].uniforms);
   lent->vertex[i] = (char *)malloc(8);
   assert(lent->vertex[i]);
   if (fail_pass == (int)i)
      return false;
   free(lent->vertex[i]);
   lent->vertex[i] = NULL;
   passes_built[i]++;
   return true;
}
static bool build_luts(FrameView *self, const struct video_shader *shader, engine_t *e)
{
   (void)self;
   assert(shader);
   luts_calls++;
   if (shader->luts)
      e->luts[0].view = alloc_object();
   return !fail_luts;
}
static bool metal_own_writes_hdr(const metal_view_chain_t *c) { (void)c; return writes_hdr; }
/*RELEASE*/
/*OWN_UNREF*/
/*BEGIN_TPL*/
/*STEP_TPL*/
/*CANCEL_TPL*/
/*OWN_BEGIN*/
/*OWN_STEP*/
/*OWN_CANCEL*/
static void reset_counters(void)
{
   lent_frees = 0;
   chains_freed = 0;
   pass_calls = 0;
   luts_calls = 0;
   memset(passes_built, 0, sizeof(passes_built));
   fail_pass = -1;
   fail_luts = false;
   writes_hdr = false;
}
int main(void)
{
   FrameView fv;
   metal_views_t vs;
   struct video_shader two = { 2, 1 }, one = { 1, 0 }, empty = { 0, 0 }, too_many = { GFX_MAX_SHADERS + 1, 0 };
   metal_view_chain_t *tpl = NULL;
   void *b;
   bool drawable = false;
   memset(&fv, 0, sizeof(fv));
   fv.engine.mvp = 42.0f;
   vs.frameView = &fv;

   /* Multi-step 2-pass build: pass 0 (0) -> pass 1 (0) -> LUTs (1). */
   reset_counters();
   b = metal_own_begin(&vs, &two);
   assert(b);
   assert(((metal_view_chain_t *)b)->build_pass == 0 && ((metal_view_chain_t *)b)->engine.mvp == 42.0f);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_IN_PROGRESS);
   assert(!tpl && pass_calls == 1 && passes_built[0] == 1 && passes_built[1] == 0 && luts_calls == 0);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_IN_PROGRESS);
   assert(!tpl && pass_calls == 2 && passes_built[0] == 1 && passes_built[1] == 1 && luts_calls == 0);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_DONE);
   assert(tpl == (metal_view_chain_t *)b && drawable && luts_calls == 1);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_FAILED);
   metal_own_unref(&vs, tpl);
   assert(lent_frees == 1 && chains_freed == 1 && live_objects == 0);

   /* HDR-emitting last pass: completed template is not drawable. */
   reset_counters();
   writes_hdr = true;
   tpl = NULL;
   b = metal_own_begin(&vs, &one);
   assert(b);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_IN_PROGRESS);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_DONE);
   assert(tpl == (metal_view_chain_t *)b && !drawable);
   metal_own_unref(&vs, tpl);
   assert(lent_frees == 1 && chains_freed == 1 && live_objects == 0);

   /* Pass failure on pass 1 of 2: returns -1 without freeing; cancel frees everything cleanly. */
   reset_counters();
   fail_pass = 1;
   tpl = NULL;
   drawable = true;
   b = metal_own_begin(&vs, &two);
   assert(b);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_IN_PROGRESS);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_FAILED);
   assert(!tpl && drawable && lent_frees == 0 && chains_freed == 0 && live_objects > 0);
   metal_own_cancel(&vs, b);
   assert(lent_frees == 1 && chains_freed == 1 && live_objects == 0);

   /* LUT failure on final step: returns -1 without freeing; cancel frees passes, LUTs and lent. */
   reset_counters();
   fail_luts = true;
   tpl = NULL;
   b = metal_own_begin(&vs, &two);
   assert(b);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_IN_PROGRESS);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_IN_PROGRESS);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_FAILED);
   assert(!tpl && lent_frees == 0 && chains_freed == 0 && live_objects > 0);
   metal_own_cancel(&vs, b);
   assert(lent_frees == 1 && chains_freed == 1 && live_objects == 0);

   /* Mid-build cancel at 0 steps, after pass 0, and on NULL. */
   reset_counters();
   b = metal_own_begin(&vs, &two);
   assert(b);
   metal_own_cancel(&vs, b);
   assert(lent_frees == 1 && chains_freed == 1 && live_objects == 0);

   reset_counters();
   b = metal_own_begin(&vs, &two);
   assert(b);
   assert(metal_own_step(&vs, b, &tpl, &drawable) == VV_OWN_STEP_IN_PROGRESS);
   metal_own_cancel(&vs, b);
   assert(lent_frees == 1 && chains_freed == 1 && live_objects == 0);
   metal_own_cancel(&vs, NULL);

   /* Invalid preset / missing FrameView guards. */
   assert(!metal_own_begin(&vs, NULL));
   assert(!metal_own_begin(&vs, &empty));
   assert(!metal_own_begin(&vs, &too_many));
   assert(metal_own_step(&vs, NULL, &tpl, &drawable) == VV_OWN_STEP_FAILED);
   vs.frameView = NULL;
   assert(!metal_own_begin(&vs, &one));
   assert(metal_own_step(&vs, (void *)&fv, &tpl, &drawable) == VV_OWN_STEP_FAILED);
   metal_own_cancel(&vs, (void *)&fv);

   puts("PASS Metal own presets: stepped pass/LUT template build, HDR check, failure and mid-build cancel");
   return 0;
}
'''.replace("/*RELEASE*/", release.replace("free(c);", "chains_freed++; free(c);")).replace("/*OWN_UNREF*/", own_unref).replace("/*BEGIN_TPL*/", begin_tpl).replace("/*STEP_TPL*/", step_tpl).replace("/*CANCEL_TPL*/", cancel_tpl).replace("/*OWN_BEGIN*/", own_begin).replace("/*OWN_STEP*/", own_step).replace("/*OWN_CANCEL*/", own_cancel)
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
