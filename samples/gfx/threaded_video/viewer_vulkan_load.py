#!/usr/bin/env python3
"""A Vulkan preset load brings the media viewer's chains: one that can't be
had, as a movie's planes with most presets, costs the others nothing."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / "gfx/drivers/vulkan.c").read_text(encoding="utf-8")


def extract(signature):
    start = source.index(signature)
    # past a prototype of the same name
    while source.index(";", start) < source.index("{", start):
        start = source.index(signature, start + 1)
    return source[start:source.index("\n}\n", start) + 3]


functions = "\n".join(extract("static " + name + "(") for name in (
    "void vulkan_deferred_fail_view",
    "bool vulkan_deferred_view_failed",
    "void vulkan_deferred_build_views",
    "vulkan_filter_chain_t **vulkan_media_chain_slot",
    "bool vulkan_deferred_make_media",
    "bool vulkan_deferred_keep_media",
    "bool vulkan_deferred_want_media",
    "void vulkan_deferred_end_media",
    "void vulkan_deferred_views_pass"))
fixture = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <retro_atomic.h>
#define RARCH_LOG(...) ((void)0)
#define RARCH_ERR(...) (errors++)
#define PASSES 2
static unsigned errors, refused, unbuilt, unfinished, created, finalized;
struct vulkan_filter_chain_swapchain_info { int render_pass, format, num_indices; };
typedef struct vulkan_filter_chain { unsigned kind, prepared, built; void *beside; } vulkan_filter_chain_t;
struct vulkan_filter_chain_create_info { unsigned kind; void *beside; bool hdr_enabled;
   struct vulkan_filter_chain_swapchain_info swapchain; };
struct glslang_last_pass { int x; };
enum glslang_filter_chain_filter { FILTER };
typedef struct { unsigned current_pass, total_passes; void *include_cache; } shader_load_deferred_t;
typedef struct { vulkan_filter_chain_t *chain[4]; unsigned count; } vulkan_views_ready_t;
typedef struct {
   vulkan_filter_chain_t *media_shader_chain[2], *media_planar_chain[2];
   bool media_shader_tried[2], media_planar_tried[2];
   unsigned media_used, media_movie[2];
   int target;
} vk_t;
typedef struct {
   vulkan_filter_chain_t *new_chain, *media[4];
   retro_atomic_int_t media_failed[4], views_failed;
   unsigned media_first, media_count, media_kind[4], view_first, view_base;
   struct vulkan_filter_chain_create_info media_info[4];
   bool media_asked, media_builds, views_only, shared, last_pass_known;
   struct glslang_last_pass last_pass;
   enum glslang_filter_chain_filter filter;
   vulkan_views_ready_t views;
} vulkan_deferred_state_t;
static vulkan_filter_chain_t pool[16];
static bool vulkan_media_chain_info(vk_t *vk, unsigned kind,
      struct vulkan_filter_chain_create_info *info)
{
   memset(info, 0, sizeof(*info));
   info->kind                  = kind;
   info->swapchain.render_pass = vk->target;
   return true;
}
static bool pays = true;
static bool vulkan_filter_chain_planes_pay(vulkan_filter_chain_t *c,
      unsigned source_dims, unsigned dims)
{ (void)source_dims; (void)dims; return c && pays; }
static vulkan_filter_chain_t *vulkan_filter_chain_create_deferred_beside(
      vulkan_filter_chain_t *from, struct vulkan_filter_chain_create_info *info,
      struct glslang_last_pass *last, enum glslang_filter_chain_filter filter,
      unsigned *passes)
{
   vulkan_filter_chain_t *fc = &pool[created++];
   (void)from; (void)last; (void)filter;
   memset(fc, 0, sizeof(*fc));
   fc->kind = info->kind;
   *passes  = PASSES;
   return fc;
}
static bool vulkan_filter_chain_prepare_pass(vulkan_filter_chain_t *fc,
      unsigned pass, enum glslang_filter_chain_filter filter, void *cache)
{
   (void)filter; (void)cache;
   assert(fc->prepared == pass);
   if (refused & (1u << fc->kind))
      return false;
   fc->prepared++;
   return true;
}
static bool vulkan_filter_chain_share_pass(vulkan_filter_chain_t *fc,
      unsigned pass, const vulkan_filter_chain_t *from, bool any)
{ (void)fc; (void)pass; (void)from; (void)any; return false; }
static bool vulkan_filter_chain_build_pipeline(vulkan_filter_chain_t *fc,
      unsigned pass)
{
   assert(fc->prepared == pass + 1);
   if (unbuilt & (1u << fc->kind))
      return false;
   fc->built++;
   return true;
}
static void vulkan_filter_chain_set_beside(vulkan_filter_chain_t *fc,
      vulkan_filter_chain_t *from) { fc->beside = from; }
static bool vulkan_filter_chain_finalize(vulkan_filter_chain_t *fc)
{
   assert(fc->prepared == PASSES && fc->built == PASSES && fc->beside);
   finalized++;
   return !(unfinished & (1u << fc->kind));
}
static void vulkan_deferred_build_views(vulkan_deferred_state_t *ds,
      unsigned pass, unsigned mask);
static void vulkan_deferred_build(shader_load_deferred_t *deferred,
      vulkan_deferred_state_t *ds, unsigned pass, unsigned views)
{ (void)deferred; vulkan_deferred_build_views(ds, pass, views); }
FUNCTIONS
/* A preset's load as the driver steps it; the number of builds it had */
static unsigned load(vk_t *vk, unsigned used, bool moved)
{
   static vulkan_filter_chain_t main_chain;
   static shader_load_deferred_t deferred;
   static vulkan_deferred_state_t ds;
   unsigned rounds = 0;
   int target      = vk->target;
   memset(&deferred, 0, sizeof(deferred));
   memset(&ds, 0, sizeof(ds));
   memset(vk, 0, sizeof(*vk));
   vk->target       = target;
   created          = finalized = errors = 0;
   deferred.current_pass = deferred.total_passes = 5;
   ds.new_chain     = &main_chain;
   vk->media_used   = used;
   while (vulkan_deferred_want_media(vk, &deferred, &ds))
   {
      assert(++rounds < 4);
      for (; deferred.current_pass < deferred.total_passes;
            deferred.current_pass++)
         vulkan_deferred_views_pass(&deferred, &ds,
               deferred.current_pass - ds.view_base);
   }
   /* The views' own come next, as if there had been none of media */
   assert(!ds.views.count && !ds.media_builds);
   assert(!retro_atomic_load_acquire_int(&ds.views_failed));
   vk->target += moved;
   vulkan_deferred_end_media(vk, &ds);
   return rounds;
}
int main(void)
{
   static vk_t vk;
   /* None drawn with the last preset: none made */
   assert(load(&vk, 0, false) == 0 && !created && !errors);
   assert(load(&vk, 5, false) == 1 && !errors);
   assert(vk.media_shader_chain[0] && vk.media_planar_chain[0]);
   /* A preset that reads a movie too often for its planes: RGB's only */
   pays = false;
   assert(load(&vk, 4, false) == 1 && !errors && created == 1);
   assert(vk.media_shader_chain[0] && !vk.media_planar_tried[0]);
   assert(load(&vk, 8, false) == 1 && !errors && created == 1);
   assert(vk.media_shader_chain[1] && !vk.media_planar_tried[1]);
   assert(load(&vk, 1, false) == 1 && !errors && created == 1);
   pays = true;
   /* The planes refused: the stills' stays, and is made if none was asked */
   refused = 4 | 8;
   assert(load(&vk, 5, false) == 1 && !errors);
   assert(vk.media_shader_chain[0] && !vk.media_planar_chain[0]);
   assert(vk.media_planar_tried[0]);
   assert(load(&vk, 4, false) == 2 && !errors && created == 2);
   assert(vk.media_shader_chain[0] && !vk.media_planar_chain[0]);
   assert(load(&vk, 8, false) == 2 && !errors);
   assert(vk.media_shader_chain[1] && !vk.media_shader_chain[0]);
   /* Nor does a pipeline that fails, or a chain at its end */
   refused = 0;
   unbuilt = 4;
   assert(load(&vk, 5, false) == 1 && !errors);
   assert(vk.media_shader_chain[0] && !vk.media_planar_chain[0]);
   unbuilt    = 0;
   unfinished = 4;
   assert(load(&vk, 5, false) == 1 && !errors && finalized == 2);
   assert(vk.media_shader_chain[0] && !vk.media_planar_chain[0]);
   unfinished = 0;
   /* Without either, it is told once and not tried again */
   refused = 5;
   assert(load(&vk, 4, false) == 2 && errors == 1);
   assert(vk.media_shader_tried[0] && !vk.media_shader_chain[0]);
   refused = 0;
   /* Another target since: the next draw asks for them again */
   assert(load(&vk, 5, true) == 1 && !finalized);
   assert(!vk.media_shader_tried[0] && !vk.media_planar_tried[0]);
   puts("PASS: media chains fail one by one, planes fall back to RGB in the same load");
   return 0;
}
'''.replace("FUNCTIONS", functions)
cc = shlex.split(os.environ.get("CC", "cc"))
with tempfile.TemporaryDirectory(prefix="viewer-vulkan-load-") as directory:
    unit = Path(directory) / "test.c"
    exe = Path(directory) / ("test.exe" if os.name == "nt"
                             or "mingw" in " ".join(cc) else "test")
    unit.write_bytes(fixture.encode())
    subprocess.run(cc + shlex.split(os.environ.get("CFLAGS", "")) + [
        "-std=gnu89", "-Wall", "-Wextra", "-Werror",
        "-Werror=declaration-after-statement",
        "-I" + str(root / "libretro-common/include"),
        str(unit), "-o", str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)],
                   check=True)
