/* Runs the shipping code that lets D3D12's main preset go, against a
 * queue whose fence the test moves: the queue is drained only where a
 * frame on the GPU still reads what the next preset would write, and
 * what a preset had is freed once, after the frames that drew with it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef int bool;
enum { false = 0, true = 1 };
typedef unsigned long UINT64;
#define GFX_MAX_SHADERS 64
#define RETRO_VIDEO_VIEWS_MAX 8
#define D3D12_ST_FLAG_INIT_HISTORY 1
#define D3D12_ST_FLAG_RESIZE_RTS 2
#define HAVE_RSLC
#define SLANG_NUM_BINDINGS 16
#define countof(a) (sizeof(a) / sizeof((a)[0]))
#define RARCH_ERR(msg) ((void)0)
enum { RARCH_FILTER_UNSPEC, RARCH_FILTER_LINEAR, RARCH_FILTER_NEAREST };
enum { RARCH_WRAP_BORDER, RARCH_WRAP_EDGE, RARCH_WRAP_REPEAT,
   RARCH_WRAP_MIRRORED_REPEAT, RARCH_WRAP_MAX };

static unsigned failures;
#define CHECK(x) do { if (!(x)) { failures++; \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

typedef struct IUnknown IUnknown;
struct IUnknownVtbl { void (*Release)(IUnknown *o); };
struct IUnknown { struct IUnknownVtbl *lpVtbl; };
typedef struct { int handle; } d3d12_texture_t;
struct video_shader { unsigned passes; };
typedef struct { unsigned long ptr; } D3D12_CPU_DESCRIPTOR_HANDLE;
typedef D3D12_CPU_DESCRIPTOR_HANDLE D3D12_GPU_DESCRIPTOR_HANDLE;
typedef struct
{
   struct { unsigned NumDescriptors; } desc;
   void *handle;
   bool *map;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu;
   unsigned stride;
   int start;
} d3d12_descriptor_heap_t;
typedef struct
{ unsigned wrap, filter, stage_mask, binding; } texture_sem_t;
typedef struct
{
   int used;
   struct { texture_sem_t *textures; } semantics;
   D3D12_GPU_DESCRIPTOR_HANDLE samplers, samplers_nearest;
} d3d12_pass_t;
struct d3d12_sampler_table
{
   D3D12_CPU_DESCRIPTOR_HANDLE table;
   unsigned refs;
   uint8_t key[SLANG_NUM_BINDINGS];
};
typedef struct d3d12_filter_chain
{
   d3d12_pass_t pass[GFX_MAX_SHADERS];
   uint8_t samplers_held[2][GFX_MAX_SHADERS];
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
      d3d12_descriptor_heap_t sampler_heap; } desc;
   struct d3d12_sampler_table sampler_tables[128];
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
static void d3d12_chain_samplers_unref(d3d12_video_t *d,
      d3d12_filter_chain_t *c);
static void d3d12_views_chain_destroy(d3d12_video_t *d,
      d3d12_filter_chain_t *c)
{
   d3d12_chain_samplers_unref(d, c);
   /* whoever frees the preset does so after all that read it */
   CHECK(!*c->freed);
   if (c->whole)
   {
      /* the frame's own texture and the driver's heap are not its */
      CHECK(!c->history[0].handle && !c->rtv_heap.handle);
      CHECK(c->pass[0].used && c->history[1].handle && c->luts[0].handle);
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
   d3d12_chain_samplers_unref(d, &d->filter);
   *d->filter.freed      = true;
   free(d->filter.shader_preset);
   d->filter.shader_preset = NULL;
}
/* The sampler heap: what each slot samples, and the last frame that reads
 * it. None is written while a frame on the GPU does. */
#define HEAP_SLOTS 2048
#define HEAP_CPU 0x1000
#define HEAP_GPU 0x900000
#define HEAP_STRIDE 32
static bool   slot_taken[HEAP_SLOTS];
static uint8_t slot_code[HEAP_SLOTS];
static UINT64 slot_read[HEAP_SLOTS];
static unsigned slot_writes;
static void d3d12_pass_sampler(d3d12_video_t *d,
      D3D12_CPU_DESCRIPTOR_HANDLE h, bool nearest, unsigned wrap)
{
   unsigned slot = (unsigned)((h.ptr - HEAP_CPU) / HEAP_STRIDE);
   CHECK(slot < HEAP_SLOTS && slot_taken[slot]);
   CHECK(slot_read[slot] <= d->queue.fence->done);
   slot_code[slot] = (uint8_t)(1 + (nearest ? RARCH_WRAP_MAX : 0) + wrap);
   slot_writes++;
}
/* The memory for a retired chain, or for remembering it, not there */
static bool no_memory;
static void *test_malloc(size_t n) { return no_memory ? NULL : malloc(n); }
#define malloc test_malloc
#include "driver_code.inc"

#undef malloc

/* Pass @i of a preset: what it reads, by the preset's @kind */
static unsigned kind;
static unsigned pass_filter(unsigned i)
{ return (i + kind) % 3; }
static unsigned pass_wrap(unsigned i)
{ return (i / 3 + kind) % RARCH_WRAP_MAX; }
static texture_sem_t pass_textures[GFX_MAX_SHADERS][3];

/* A preset of @passes in place, drawn with by the frame just given to
 * the GPU */
static void put(d3d12_video_t *d, unsigned passes, bool *freed)
{
   unsigned i, b, n;
   *freed = false;
   d->filter.shader_preset = (struct video_shader*)
      calloc(1, sizeof(struct video_shader));
   d->filter.shader_preset->passes = passes;
   for (i = 0; i < passes; i++)
   {
      texture_sem_t *t = pass_textures[i];
      t[0].stage_mask = t[1].stage_mask = 1;
      t[0].binding    = 2;
      t[0].filter     = pass_filter(i);
      t[0].wrap       = pass_wrap(i);
      t[1].binding    = 3 + i % 4;
      t[1].filter     = RARCH_FILTER_LINEAR;
      t[1].wrap       = RARCH_WRAP_EDGE;
      d->filter.pass[i].semantics.textures = t;
   }
   CHECK(d3d12_main_samplers(d));
   d->filter.freed             = freed;
   d->filter.pass[0].used      = 1;
   d->filter.history[0].handle = 1;
   d->filter.history[1].handle = 1;
   d->filter.luts[0].handle    = 1;
   d->filter.rtv_heap.handle   = d;
   d->queue.fenceValue++;
   /* The frame draws with either set, as the smooth setting has it */
   for (i = 0; i < passes; i++)
      for (n = 0; n < 2; n++)
      {
         unsigned slot = (unsigned)(((n ? d->filter.pass[i].samplers_nearest
                     : d->filter.pass[i].samplers).ptr - HEAP_GPU)
               / HEAP_STRIDE);
         bool nearest  = pass_filter(i) == RARCH_FILTER_NEAREST
            || (n && pass_filter(i) == RARCH_FILTER_UNSPEC);
         CHECK(slot_code[slot + 2] == 1 + (nearest ? RARCH_WRAP_MAX : 0)
               + pass_wrap(i));
         CHECK(slot_code[slot + 3 + i % 4] == 1 + RARCH_WRAP_EDGE);
         for (b = 0; b < SLANG_NUM_BINDINGS; b++)
         {
            CHECK(slot_taken[slot + b]);
            slot_read[slot + b] = d->queue.fenceValue;
         }
      }
}

static unsigned slots_taken(void)
{
   unsigned i, n = 0;
   for (i = 0; i < HEAP_SLOTS; i++)
      n += slot_taken[i] ? 1 : 0;
   return n;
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

   d.desc.sampler_heap.map      = slot_taken;
   d.desc.sampler_heap.stride   = HEAP_STRIDE;
   d.desc.sampler_heap.cpu.ptr  = HEAP_CPU;
   d.desc.sampler_heap.gpu.ptr  = HEAP_GPU;
   d.desc.sampler_heap.desc.NumDescriptors = HEAP_SLOTS;

   /* The first preset, with none before it */
   d3d12_shader_preset_drop(&d, true);
   CHECK(!drains);
   put(&d, 5, &a);

   /* Others over it, of any size, its last frame on the GPU */
   d3d12_shader_preset_drop(&d, true);
   CHECK(!drains && !a);
   CHECK(!d.filter.shader_preset && !d.filter.pass[0].used
         && !d.filter.history[1].handle && !d.filter.luts[0].handle);
   CHECK(d.filter.history[0].handle && d.filter.rtv_heap.handle);
   kind = 1;
   put(&d, 19, &b);
   d3d12_shader_preset_drop(&d, true);
   kind = 2;
   put(&d, GFX_MAX_SHADERS, &c);
   d3d12_shader_preset_drop(&d, true);
   CHECK(!drains && !a && !b && !c);
   /* What samples as one before does writes nothing */
   i = slot_writes;
   put(&d, GFX_MAX_SHADERS, &e);
   CHECK(i == slot_writes);
   through(&d);
   CHECK(a && b && c && !e && chains_freed == 3 && !d.retired_count);

   /* None: the tables go with the last frame that read them */
   d3d12_shader_preset_drop(&d, false);
   CHECK(!drains && !e && !d.filter.shader_preset && slots_taken());
   d.queue.fenceValue++; /* a frame without one */
   f.done = d.queue.fenceValue - 1;
   d3d12_retired_tick(&d);
   CHECK(!e && slots_taken());
   through(&d);
   CHECK(e && !slots_taken());

   /* No room for what the next samples beside what the last does: over a
    * drain, which lets the last's go */
   put(&d, 3, &a);
   d.desc.sampler_heap.desc.NumDescriptors = slots_taken()
      + SLANG_NUM_BINDINGS;
   d3d12_shader_preset_drop(&d, true);
   kind = 0;
   put(&d, 3, &b);
   CHECK(drains == 1 && a && !b);
   d3d12_shader_preset_drop(&d, false);
   d.queue.fenceValue++;
   through(&d);
   CHECK(b && !slots_taken());
   d.desc.sampler_heap.desc.NumDescriptors = HEAP_SLOTS;
   drains = 3;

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
   d3d12_shader_preset_drop(&d, true);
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
   d3d12_shader_preset_drop(&d, true);
   put(&d, 20, &c);
   d.views.chains.preset[1] = reader(&d);
   d3d12_shader_preset_drop(&d, true);
   CHECK(drains == 3 && !d.views.chains.preset[1]);
   put(&d, 20, &a);
   f.done = d.queue.fenceValue;
   d3d12_free_shader_preset(&d);
   CHECK(a && b && c && !d.retired_count);

   /* No memory to keep the old one in: it goes after a drain */
   put(&d, 2, &a);
   d.views.chains.preset[1] = reader(&d);
   d.media_shader_chain     = reader(&d);
   no_memory = true;
   d3d12_shader_preset_drop(&d, false);
   no_memory = false;
   CHECK(drains == 4 && a && !d.views.chains.preset[1]
         && !d.media_shader_chain && !d.retired_count);

   /* No second texture table to write */
   put(&d, 2, &c);
   d.desc.pass_tables_alt.ptr = 0;
   d3d12_shader_preset_drop(&d, true);
   CHECK(drains == 5);
   put(&d, 2, &e);
   d3d12_shader_preset_drop(&d, false);
   d3d12_retired_flush(&d, false);
   CHECK(c && e && !d.retired_count && !slots_taken());
   free(d.retired);
   if (!failures)
      puts("ok: D3D12 presets go behind the fence, after what reads them, and drain only where a frame reads what is written");
   return failures ? 1 : 0;
}
