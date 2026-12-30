/* Runs the shipping code that lets D3D12's main preset go, against a
 * queue whose fence the test moves: the queue is drained only where a
 * frame on the GPU still reads what the next preset would write, and
 * what a preset had is freed once, after the frames that drew with it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int bool;
enum { false = 0, true = 1 };
typedef unsigned long UINT64;
#define GFX_MAX_SHADERS 64
#define RETRO_VIDEO_VIEWS_MAX 8
#define D3D12_ST_FLAG_INIT_HISTORY 1
#define D3D12_ST_FLAG_RESIZE_RTS 2

static unsigned failures;
#define CHECK(x) do { if (!(x)) { failures++; \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

typedef struct IUnknown IUnknown;
struct IUnknownVtbl { void (*Release)(IUnknown *o); };
struct IUnknown { struct IUnknownVtbl *lpVtbl; };
typedef struct { int handle; } d3d12_texture_t;
struct video_shader { unsigned passes; bool *freed; };
typedef struct { void *handle, *map; } d3d12_descriptor_heap_t;
typedef struct { unsigned long ptr; } D3D12_CPU_DESCRIPTOR_HANDLE;
typedef struct d3d12_filter_chain
{
   int pass[GFX_MAX_SHADERS];
   struct video_shader *shader_preset;
   struct d3d12_filter_chain *tpl;
   d3d12_texture_t history[3];
   d3d12_texture_t luts[2];
   d3d12_descriptor_heap_t rtv_heap;
   D3D12_CPU_DESCRIPTOR_HANDLE tables;
   unsigned num_tables, sensor_readers;
   bool whole;
} d3d12_filter_chain_t;
struct d3d12_retired
{
   d3d12_texture_t *texture;
   IUnknown *object;
   struct d3d12_filter_chain *chain;
   UINT64 fence;
   unsigned slot;
   int gen;
};
typedef struct fence *D3D12Fence;
struct fence_vtbl { UINT64 (*GetCompletedValue)(D3D12Fence f); };
struct fence { struct fence_vtbl *lpVtbl; UINT64 done; };
typedef struct
{
   d3d12_filter_chain_t filter;
   d3d12_filter_chain_t *media_shader_chain;
   bool media_shader_attempted;
   struct { struct { void *preset[RETRO_VIDEO_VIEWS_MAX];
      bool preset_failed; } chains; } views;
   struct { void *handle; D3D12Fence fence; UINT64 fenceValue; } queue;
   struct { D3D12_CPU_DESCRIPTOR_HANDLE pass_tables_alt;
      unsigned sampler_bank; UINT64 sampler_fence[2]; } desc;
   struct d3d12_retired *retired;
   unsigned retired_count, retired_cap, sensor_readers, flags;
} d3d12_video_t;

static unsigned drains, chains_freed;
static UINT64 completed(D3D12Fence f) { return f->done; }
static unsigned d3d12_chain_history(const d3d12_filter_chain_t *c)
{ (void)c; return 2; }
static void d3d12_sensor_readers_sync(const d3d12_filter_chain_t *c,
      unsigned *counted) { *counted = c->shader_preset ? 1 : 0; }
static void d3d12_release_texture(void *d, d3d12_texture_t *t)
{ (void)d; t->handle = 0; }
static void d3d12_views_chain_destroy(d3d12_video_t *d,
      d3d12_filter_chain_t *c)
{
   (void)d;
   /* the frame's own texture and the driver's heap are not its */
   CHECK(c->whole && !c->history[0].handle && !c->rtv_heap.handle);
   CHECK(c->pass[0] && c->history[1].handle && c->luts[0].handle);
   CHECK(!*c->shader_preset->freed);
   *c->shader_preset->freed = true;
   free(c->shader_preset);
   free(c);
   chains_freed++;
}
static void d3d12_retired_flush(d3d12_video_t *d);
static void d3d12_queue_drain(d3d12_video_t *d)
{
   drains++;
   d->queue.fence->done = ++d->queue.fenceValue;
}
static void d3d12_free_shader_preset(d3d12_video_t *d)
{
   if (!d->filter.shader_preset)
      return;
   d3d12_retired_flush(d);
   *d->filter.shader_preset->freed = true;
   free(d->filter.shader_preset);
   d->filter.shader_preset = NULL;
}
#include "driver_code.inc"

/* A preset of @passes in place, drawn with by the frame just given to
 * the GPU */
static void put(d3d12_video_t *d, unsigned passes, bool *freed)
{
   *freed = false;
   d->filter.shader_preset = (struct video_shader*)
      calloc(1, sizeof(struct video_shader));
   d->filter.shader_preset->passes = passes;
   d->filter.shader_preset->freed  = freed;
   d->filter.pass[0]           = 1;
   d->filter.history[0].handle = 1;
   d->filter.history[1].handle = 1;
   d->filter.luts[0].handle    = 1;
   d->filter.rtv_heap.handle   = d;
   d->queue.fenceValue++;
}

int main(void)
{
   struct fence_vtbl vt;
   struct fence f;
   d3d12_video_t d;
   bool a, b, c, e;
   int other;
   vt.GetCompletedValue = completed;
   memset(&d, 0, sizeof(d));
   f.lpVtbl = &vt;
   f.done   = 0;
   d.queue.handle = &d;
   d.queue.fence  = &f;
   d.desc.pass_tables_alt.ptr = 1;

   /* The first preset, with none before it */
   d3d12_shader_preset_drop(&d, 5);
   CHECK(!drains && d.desc.sampler_bank == 0);
   put(&d, 5, &a);

   /* Another over it, its last frame on the GPU: the other samplers */
   d3d12_shader_preset_drop(&d, 16);
   CHECK(!drains && d.desc.sampler_bank == 1 && !a);
   CHECK(!d.filter.shader_preset && !d.filter.pass[0]
         && !d.filter.history[1].handle && !d.filter.luts[0].handle);
   CHECK(d.filter.history[0].handle && d.filter.rtv_heap.handle);
   put(&d, 16, &b);

   /* A third before that frame is through: both banks are read, so the
    * second is freed after the drain, not behind the fence */
   d3d12_shader_preset_drop(&d, 3);
   CHECK(drains == 1 && d.desc.sampler_bank == 0);
   d3d12_retired_tick(&d);
   CHECK(a && b && chains_freed == 1);
   put(&d, 3, &c);

   /* None: nothing is written, whatever is read */
   d3d12_shader_preset_drop(&d, 0);
   CHECK(drains == 1 && !c && !d.filter.shader_preset);
   d3d12_shader_preset_drop(&d, 0);
   CHECK(drains == 1);
   d3d12_shader_preset_drop(&d, 4);
   CHECK(drains == 1 && d.desc.sampler_bank == 1);
   put(&d, 4, &e);
   f.done = d.queue.fenceValue - 1;
   d3d12_retired_tick(&d);
   CHECK(!c);
   f.done = d.queue.fenceValue;
   d3d12_retired_tick(&d);
   CHECK(c && !e);

   /* More passes than a bank has: over the other's too */
   d3d12_shader_preset_drop(&d, 17);
   CHECK(drains == 2 && d.desc.sampler_bank == 0);
   d3d12_retired_tick(&d);
   CHECK(e && !d.retired_count);
   put(&d, 17, &a);
   d3d12_shader_preset_drop(&d, 2);
   CHECK(drains == 3);

   /* A view's chain reads the preset, on the GPU or not */
   put(&d, 2, &b);
   d.views.chains.preset[1] = &other;
   d3d12_shader_preset_drop(&d, 0);
   CHECK(drains == 4 && b);
   d.views.chains.preset[1] = NULL;

   /* No second texture table to write */
   put(&d, 2, &c);
   d.desc.pass_tables_alt.ptr = 0;
   d3d12_shader_preset_drop(&d, 2);
   CHECK(drains == 5);
   f.done = d.queue.fenceValue + 1;
   d3d12_retired_tick(&d);
   CHECK(c && e && !d.retired_count);
   free(d.retired);
   if (!failures)
      puts("ok: D3D12 presets go behind the fence, and drain only where a frame reads what is written");
   return failures ? 1 : 0;
}
