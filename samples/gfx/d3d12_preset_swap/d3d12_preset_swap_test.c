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
#define MIN(a, b) ((a) < (b) ? (a) : (b))

static unsigned failures;
#define CHECK(x) do { if (!(x)) { failures++; \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

typedef struct IUnknown IUnknown;
struct IUnknownVtbl { void (*Release)(IUnknown *o); };
struct IUnknown { struct IUnknownVtbl *lpVtbl; };
typedef struct { int handle; } d3d12_texture_t;
struct video_shader { unsigned passes; };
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
   bool *freed; /* the preset's */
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
typedef struct { int unused; } slang_lent_t;
static void slang_lent_free(slang_lent_t *lent) { free(lent); }
typedef struct fence *D3D12Fence;
struct fence_vtbl { UINT64 (*GetCompletedValue)(D3D12Fence f); };
struct fence { struct fence_vtbl *lpVtbl; UINT64 done; };
typedef struct
{
   d3d12_filter_chain_t filter;
   d3d12_filter_chain_t *media_shader_chain;
   bool media_shader_attempted;
   slang_lent_t *viewer_lent;
   bool viewer_wanted, viewer_tried;
   struct { struct { void *preset[RETRO_VIDEO_VIEWS_MAX];
      bool preset_failed; } chains; } views;
   struct { void *handle; D3D12Fence fence; UINT64 fenceValue; } queue;
   struct { D3D12_CPU_DESCRIPTOR_HANDLE pass_tables_alt;
      unsigned sampler_base; UINT64 sampler_fence[GFX_MAX_SHADERS / 2]; } desc;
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
   /* whoever frees the preset does so after all that read it */
   CHECK(!*c->freed);
   if (c->whole)
   {
      /* the frame's own texture and the driver's heap are not its */
      CHECK(!c->history[0].handle && !c->rtv_heap.handle);
      CHECK(c->pass[0] && c->history[1].handle && c->luts[0].handle);
      *c->freed = true;
      free(c->shader_preset);
   }
   free(c);
   chains_freed++;
}
static void d3d12_retired_flush(d3d12_video_t *d, bool chains);
static void d3d12_queue_drain(d3d12_video_t *d)
{
   drains++;
   d->queue.fence->done = ++d->queue.fenceValue;
}
static void d3d12_free_shader_preset(d3d12_video_t *d)
{
   unsigned i;
   if (!d->filter.shader_preset)
      return;
   d3d12_retired_flush(d, true);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (d->views.chains.preset[i])
         d3d12_views_chain_destroy(d,
               (d3d12_filter_chain_t*)d->views.chains.preset[i]);
      d->views.chains.preset[i] = NULL;
   }
   if (d->media_shader_chain)
      d3d12_views_chain_destroy(d, d->media_shader_chain);
   d->media_shader_chain = NULL;
   *d->filter.freed      = true;
   free(d->filter.shader_preset);
   d->filter.shader_preset = NULL;
}
/* The memory for a retired chain, or for remembering it, not there */
static bool no_memory;
static void *test_malloc(size_t n) { return no_memory ? NULL : malloc(n); }
#define malloc test_malloc
#include "driver_code.inc"

#undef malloc

/* A preset of @passes in place, drawn with by the frame just given to
 * the GPU */
static void put(d3d12_video_t *d, unsigned passes, bool *freed)
{
   *freed = false;
   d->filter.shader_preset = (struct video_shader*)
      calloc(1, sizeof(struct video_shader));
   d->filter.shader_preset->passes = passes;
   d->filter.freed             = freed;
   d->filter.pass[0]           = 1;
   d->filter.history[0].handle = 1;
   d->filter.history[1].handle = 1;
   d->filter.luts[0].handle    = 1;
   d->filter.rtv_heap.handle   = d;
   d->queue.fenceValue++;
}

/* A chain that reads the preset in place */
static d3d12_filter_chain_t *reader(const d3d12_video_t *d)
{
   d3d12_filter_chain_t *c = (d3d12_filter_chain_t*)calloc(1, sizeof(*c));
   c->shader_preset = d->filter.shader_preset;
   c->freed         = d->filter.freed;
   return c;
}

/* The frames so far through the GPU */
static void through(d3d12_video_t *d)
{
   d->queue.fence->done = d->queue.fenceValue;
   d3d12_retired_tick(d);
}

int main(void)
{
   struct fence_vtbl vt;
   struct fence f;
   d3d12_video_t d;
   bool a, b, c, e;
   unsigned i;
   vt.GetCompletedValue = completed;
   memset(&d, 0, sizeof(d));
   f.lpVtbl = &vt;
   f.done   = 0;
   d.queue.handle = &d;
   d.queue.fence  = &f;
   d.desc.pass_tables_alt.ptr = 1;

   /* The first preset, with none before it */
   d3d12_shader_preset_drop(&d, 5);
   CHECK(!drains && d.desc.sampler_base == 0);
   put(&d, 5, &a);

   /* Others over it, its last frame on the GPU: samplers past its */
   d3d12_shader_preset_drop(&d, 19);
   CHECK(!drains && d.desc.sampler_base == 5 && !a);
   CHECK(!d.filter.shader_preset && !d.filter.pass[0]
         && !d.filter.history[1].handle && !d.filter.luts[0].handle);
   CHECK(d.filter.history[0].handle && d.filter.rtv_heap.handle);
   put(&d, 19, &b);
   d3d12_shader_preset_drop(&d, 8);
   CHECK(!drains && d.desc.sampler_base == 24 && !a && !b);
   put(&d, 8, &c);

   /* One more before any of those is through: every table is read */
   d3d12_shader_preset_drop(&d, 1);
   CHECK(drains == 1 && d.desc.sampler_base == 0);
   through(&d);
   CHECK(a && b && c && chains_freed == 3 && !d.retired_count);
   put(&d, 1, &a);

   /* None: nothing is written, whatever is read */
   d3d12_shader_preset_drop(&d, 0);
   CHECK(drains == 1 && !a && !d.filter.shader_preset);
   d3d12_shader_preset_drop(&d, 0);
   d3d12_shader_preset_drop(&d, 31);
   CHECK(drains == 1 && d.desc.sampler_base == 1);
   put(&d, 31, &b);
   f.done = d.queue.fenceValue - 1;
   d3d12_retired_tick(&d);
   CHECK(!a);
   through(&d);
   CHECK(a && !b);

   /* More passes than there are tables: over those that sample nearest
    * too, once nothing is read */
   d3d12_shader_preset_drop(&d, 40);
   CHECK(drains == 2 && d.desc.sampler_base == 0);
   through(&d);
   put(&d, 40, &a);
   d3d12_shader_preset_drop(&d, 2);
   CHECK(drains == 3 && d.desc.sampler_base == 0);
   through(&d);
   CHECK(a && b);

   /* Screens' chains and the media viewer's read the preset: one retired
    * a frame ago, the rest with it */
   put(&d, 2, &a);
   for (i = 0; i < 3; i++)
      d.views.chains.preset[i] = reader(&d);
   d3d12_views_free_chains(&d, 2);
   CHECK(d.retired_count == 1 && !d.views.chains.preset[2]);
   d.queue.fenceValue++;
   d.media_shader_chain = reader(&d);
   d.viewer_lent        = (slang_lent_t*)calloc(1, sizeof(*d.viewer_lent));
   d.viewer_wanted      = d.viewer_tried = true;
   chains_freed = 0;
   d3d12_shader_preset_drop(&d, 3);
   CHECK(drains == 3 && !a && !chains_freed && d.retired_count == 5);
   CHECK(!d.views.chains.preset[0] && !d.media_shader_chain);
   CHECK(!d.viewer_lent && !d.viewer_wanted && !d.viewer_tried);
   put(&d, 3, &b);
   d.views.chains.preset[0] = reader(&d);
   f.done = d.queue.fenceValue - 1;
   d3d12_retired_tick(&d);
   CHECK(!a && chains_freed == 1);
   through(&d);
   CHECK(a && !b && chains_freed == 5 && !d.retired_count);

   /* The preset over a drain, with readers of it and of another before */
   d3d12_shader_preset_drop(&d, 20);
   put(&d, 20, &c);
   d.views.chains.preset[1] = reader(&d);
   d3d12_shader_preset_drop(&d, 20);
   CHECK(drains == 4 && !d.views.chains.preset[1]);
   put(&d, 20, &a);
   d3d12_free_shader_preset(&d);
   CHECK(a && b && c && !d.retired_count);

   /* No memory to keep the old one in: it goes after a drain */
   put(&d, 2, &a);
   d.views.chains.preset[1] = reader(&d);
   d.media_shader_chain     = reader(&d);
   no_memory = true;
   d3d12_shader_preset_drop(&d, 0);
   no_memory = false;
   CHECK(drains == 5 && a && !d.views.chains.preset[1]
         && !d.media_shader_chain && !d.retired_count);

   /* No second texture table to write */
   put(&d, 2, &c);
   d.desc.pass_tables_alt.ptr = 0;
   d3d12_shader_preset_drop(&d, 2);
   CHECK(drains == 6);
   put(&d, 2, &e);
   d3d12_shader_preset_drop(&d, 0);
   d3d12_retired_flush(&d, false);
   CHECK(c && e && !d.retired_count);
   free(d.retired);
   if (!failures)
      puts("ok: D3D12 presets go behind the fence, after what reads them, and drain only where a frame reads what is written");
   return failures ? 1 : 0;
}
