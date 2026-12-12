/* d3d12.c's render target sharing, run against fake passes: a pass
 * draws into an earlier pass's target once nothing reads that target
 * again this frame, matching in size, format and mip levels, borrowing
 * its d3d12_texture_t and keeping its own render target view slot; a
 * pass read through PassFeedback, a pass whose output is read by
 * itself or an earlier pass (last frame's), the last pass, rolling
 * scanline bands and a short chain keep their own. A borrowed target
 * is forgotten, never released, and its view slot comes back.
 * run.py extracts the production code. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define GFX_MAX_SHADERS 64

typedef unsigned long long UINT64;
typedef struct { size_t ptr; } D3D12_CPU_DESCRIPTOR_HANDLE;
typedef struct
{
   UINT64   Width;
   unsigned Height;
   unsigned Format;
   unsigned MipLevels;
} D3D12_RESOURCE_DESC;
typedef struct
{
   void                       *handle;
   D3D12_RESOURCE_DESC         desc;
   D3D12_CPU_DESCRIPTOR_HANDLE rt_view;
} d3d12_texture_t;
typedef struct
{
   void    *texture_data;
   unsigned stage_mask;
} texture_sem_t;
typedef struct { texture_sem_t *textures; } pass_semantics_t;
typedef struct
{
   d3d12_texture_t             rt;
   unsigned                    rt_owner;
   D3D12_CPU_DESCRIPTOR_HANDLE rt_view_own;
   pass_semantics_t            semantics;
   pass_semantics_t            viewer_semantics;
} d3d12_pass_t;
struct video_shader_pass { bool feedback; };
typedef struct slang_lent { bool feedback[GFX_MAX_SHADERS]; } slang_lent_t;
struct video_shader
{
   unsigned                 passes;
   struct video_shader_pass pass[GFX_MAX_SHADERS];
};
typedef struct
{
   d3d12_pass_t         pass[GFX_MAX_SHADERS];
   struct video_shader *shader_preset;
   slang_lent_t        *lent;
   bool                 rt_shared;
   bool                 rt_banded;
} d3d12_filter_chain_t;
typedef struct d3d12_video d3d12_video_t;

static unsigned released;
static void d3d12_release_texture(d3d12_video_t *d3d12,
      d3d12_texture_t *texture)
{
   (void)d3d12;
   if (texture->handle)
      released++;
   texture->handle = NULL;
}

#include "share.inc"

#define PASSES 5
static unsigned failures;
#define CHECK(cond, ...) do { if (!(cond)) { \
   printf("FAIL: " __VA_ARGS__); printf("\n"); failures++; } } while (0)

static d3d12_filter_chain_t chain;
static struct video_shader  preset;
static slang_lent_t         lent;
/* Each pass's reads: Source, then whatever a case adds, then the end */
static texture_sem_t        reads[PASSES][PASSES + 2];

static void rig(void)
{
   unsigned i;
   memset(&chain, 0, sizeof(chain));
   memset(&preset, 0, sizeof(preset));
   memset(&lent, 0, sizeof(lent));
   memset(reads, 0, sizeof(reads));
   preset.passes       = PASSES;
   chain.shader_preset = &preset;
   for (i = 0; i < PASSES; i++)
   {
      d3d12_pass_t *pass             = &chain.pass[i];
      pass->rt.rt_view.ptr           = 0x1000 + i;
      pass->rt.desc.Width            = 320;
      pass->rt.desc.Height           = 240;
      pass->rt.desc.Format           = 28;
      pass->rt.desc.MipLevels        = 1;
      pass->semantics.textures       = reads[i];
      if (i)
      {
         reads[i][0].texture_data = &chain.pass[i - 1].rt;
         reads[i][0].stage_mask   = 1;
      }
   }
}

static void add_read(unsigned k, unsigned i)
{
   texture_sem_t *t = reads[k];
   while (t->stage_mask)
      t++;
   t->texture_data = &chain.pass[i].rt;
   t->stage_mask   = 1;
}

/* What d3d12_chain_init_render_targets() does for each pass: its
 * target described, then borrowed or made */
static void make_targets(const char *what, const int *want)
{
   unsigned i;
   d3d12_share_plan_t plan;
   released = 0;
   d3d12_chain_plan_reads(&chain, &plan);
   for (i = 0; i < PASSES; i++)
   {
      d3d12_release_texture(NULL, &chain.pass[i].rt);
      if (!d3d12_chain_borrow_target(&chain, i, &plan))
         chain.pass[i].rt.handle = (void*)(uintptr_t)(0x100 + i);
   }
   for (i = 0; i < PASSES; i++)
   {
      int got = chain.pass[i].rt_owner
         ? (int)chain.pass[i].rt_owner - 1 : (int)i;
      CHECK(got == want[i], "%s: pass %u draws into %d's, want %d",
            what, i, got, want[i]);
      CHECK(chain.pass[i].rt.handle
            == (void*)(uintptr_t)(0x100 + want[i]),
            "%s: pass %u holds the wrong handle", what, i);
      if (chain.pass[i].rt_owner)
         CHECK(chain.pass[i].rt_view_own.ptr == 0x1000 + i,
               "%s: pass %u lost its own view slot", what, i);
   }
}

int main(void)
{
   static const int ping_pong[] = { 0, 1, 0, 1, 4 };
   static const int read_late[] = { 0, 1, 2, 1, 4 };
   static const int own[]       = { 0, 1, 2, 3, 4 };
   static const int sized[]     = { 0, 1, 2, 0, 4 };
   unsigned i;

   rig();
   make_targets("same sizes", ping_pong);
   CHECK(chain.rt_shared, "same sizes: not marked shared");

   /* Let go: the borrowed forgotten, the own released */
   released = 0;
   for (i = 0; i < PASSES; i++)
      d3d12_pass_release_rt(NULL, &chain.pass[i]);
   CHECK(released == 3, "released %u targets, want the 3 owned", released);
   for (i = 0; i < PASSES; i++)
      CHECK(!chain.pass[i].rt_owner
            && chain.pass[i].rt.rt_view.ptr == 0x1000 + i,
            "pass %u: view slot %lx after release", i,
            (unsigned long)chain.pass[i].rt.rt_view.ptr);

   rig();
   add_read(3, 0);
   make_targets("PassOutput0 read by pass 3", read_late);

   rig();
   add_read(1, 3);
   add_read(2, 2);
   make_targets("last frame's outputs read", own);

   rig();
   preset.pass[0].feedback = true;
   make_targets("PassFeedback0", read_late);

   /* A screen's own preset: its flags in the lent state */
   rig();
   chain.lent       = &lent;
   lent.feedback[0] = true;
   make_targets("a lent preset's PassFeedback0", read_late);

   /* The viewer's reads count as much as the pass's own */
   rig();
   chain.pass[3].viewer_semantics.textures = reads[3];
   add_read(3, 0);
   chain.pass[3].semantics.textures = NULL;
   make_targets("a viewer read", read_late);

   /* Pass 2 at another size keeps its own; pass 3, at pass 0's,
    * takes pass 0's */
   rig();
   chain.pass[2].rt.desc.Width = 640;
   make_targets("another size", sized);

   rig();
   chain.pass[2].rt.desc.Format    = 10;
   chain.pass[3].rt.desc.MipLevels = 9;
   make_targets("another format and mip levels", own);

   rig();
   chain.rt_banded = true;
   make_targets("rolling scanline bands", own);
   CHECK(!chain.rt_shared, "bands: marked shared");

   rig();
   preset.passes = 3;
   {
      d3d12_share_plan_t plan;
      d3d12_chain_plan_reads(&chain, &plan);
      CHECK(!plan.num_offscreen, "two offscreen passes planned to share");
   }

   if (failures)
   {
      printf("d3d12_share_targets: %u failure(s)\n", failures);
      return 1;
   }
   printf("D3D12 render target sharing: ping-pong, late reads, last "
         "frame's reads, feedback, viewer reads, sizes, formats, "
         "bands and release PASS\n");
   return 0;
}
