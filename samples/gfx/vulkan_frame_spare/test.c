/* The frame textures the CPU writes and the GPU samples in place, cut from
 * gfx/drivers/vulkan.c, against a GPU some frames behind: nothing it has
 * yet to read is written over, each submission shows what it was recorded
 * for, and a frame after repeats waits for none of them. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <boolean.h>

typedef int VkResult;
typedef int VkDevice;
typedef unsigned VkFence;
typedef unsigned VkFormat;
typedef unsigned VkDeviceMemory;
#define VK_SUCCESS 0
#define VK_NOT_READY 1
#define VK_TRUE 1
#define VK_NULL_HANDLE 0
#define VULKAN_TEXTURE_STREAMED 0
#define VULKAN_TEXTURE_STAGING 1
#define VK_TEX_FLAG_BAR_MAPPED 8
#define VK_FLAG_TEXTURE_FOR_LEND 4
#define VIDEO_SCALE_W(d) ((d) & 0xffff)
#define VIDEO_SCALE_H(d) ((d) >> 16)
#define PACK(w, h) ((w) | ((unsigned)(h) << 16))
#define SLOTS_MAX 4
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); fails++; } } while (0)

struct vk_texture
{
   void *mapped;
   VkDeviceMemory memory;
   size_t stride, size;
   unsigned memory_type, dims, type;
   VkFormat format;
   uint8_t flags;
};
struct vk_per_frame { struct vk_texture texture; uint8_t texture_read, texture_reader; };
struct context { VkDevice device; VkFence swapchain_fences[SLOTS_MAX]; bool swapchain_fences_signalled[SLOTS_MAX]; };
typedef struct
{
   struct context *context;
   struct vk_per_frame swapchain[SLOTS_MAX];
   struct vk_texture frame_spare;
   uint8_t frame_spare_lent, frame_spare_reader;
   unsigned last_valid_index, flags;
   int tex_swizzle;
} vk_t;

static int fails;
static unsigned waits, made, memories, spare_type;

/* One submission a slot: what it samples, and the value it is to show */
static struct { bool busy; const int *reads; int shows; unsigned at; } gpu[SLOTS_MAX];

/* It runs them in order: what was given it before @slot's is done too */
static void gpu_done(unsigned slot)
{
   unsigned i;
   if (!gpu[slot].busy)
      return;
   for (i = 0; i < SLOTS_MAX; i++)
      if (gpu[i].busy && gpu[i].at < gpu[slot].at)
         gpu_done(i);
   gpu[slot].busy = false;
   if (gpu[slot].reads)
      CHECK(*gpu[slot].reads == gpu[slot].shows);
}

#define GFX_INSTR_INC(x) ((void)0)
static VkResult vkGetFenceStatus(VkDevice d, VkFence f)
{ (void)d; return gpu[f - 1].busy ? VK_NOT_READY : VK_SUCCESS; }
static VkResult vkWaitForFences(VkDevice d, unsigned n, const VkFence *f, int all, uint64_t ns)
{ (void)d; (void)n; (void)all; (void)ns; waits++; gpu_done(*f - 1); return VK_SUCCESS; }

static struct vk_texture vulkan_create_texture(vk_t *vk, struct vk_texture *old,
      unsigned w, unsigned h, VkFormat format, const void *initial,
      const int *swizzle, unsigned type)
{
   struct vk_texture t;
   (void)initial; (void)swizzle; (void)type;
   memset(&t, 0, sizeof(t));
   if (old) /* parked until nothing reads it: kept to the end here */
      memset(old, 0, sizeof(*old));
   t.memory      = ++memories;
   t.dims        = PACK(w, h);
   t.format      = format;
   t.stride      = w * 4;
   t.size        = t.stride * h;
   t.type        = spare_type;
   t.flags       = (vk->flags & VK_FLAG_TEXTURE_FOR_LEND) ? 0 : VK_TEX_FLAG_BAR_MAPPED;
   made++;
   return t;
}
static void *pages[4096];
#define VULKAN_MAP_TEXTURE(device, tex, out) \
   ((out) = pages[(tex)->memory & 4095] = calloc(1, (tex)->size))

#include "spare.inc"

static unsigned seed = 1;
static unsigned rnd(unsigned n) { seed = seed * 1103515245u + 12345u; return (seed >> 16) % n; }

/* Everything as vulkan_frame() and the loan do it around the spare */
static void run(unsigned slots, unsigned repeats, unsigned lends, unsigned type,
      bool sizes)
{
   static vk_t vk;
   static struct context ctx;
   unsigned i, n, slot = 0, dims = PACK(8, 4);
   int shown = 0, frames = 0;
   memset(&vk, 0, sizeof(vk)); memset(&ctx, 0, sizeof(ctx)); memset(gpu, 0, sizeof(gpu));
   memories = waits = 0;
   spare_type = type;
   vk.context = &ctx;
   for (i = 0; i < slots; i++)
   {
      struct vk_texture *t = &vk.swapchain[i].texture;
      ctx.swapchain_fences[i] = i + 1;
      vk.flags |= VK_FLAG_TEXTURE_FOR_LEND;
      *t = vulkan_create_texture(&vk, NULL, 8, 4, 1, NULL, NULL, 0);
      vk.flags = 0;
      VULKAN_MAP_TEXTURE(0, t, t->mapped);
   }
   made = 0;
   for (n = 0; n < 6000; n++)
   {
      struct vk_per_frame *chain = &vk.swapchain[slot];
      int *lent = NULL, *frame = NULL, own = 0;
      bool redraw = frames && (repeats == 9 ? rnd(3) != 0 : n % (repeats + 1) != 0);
      /* The GPU takes its time, in order; the slot is waited for */
      for (i = 1; i < slots && rnd(8) == 0; i++)
         gpu_done((slot + i) % slots);
      gpu_done(slot);
      ctx.swapchain_fences_signalled[slot] = true;
      if (sizes && !redraw && rnd(50) == 0)
         dims = PACK(8 + 8 * rnd(3), 4);
      if (lends && rnd(lends) == 0)
      {
         if (chain->texture.dims != dims)
         {
            vk.flags |= VK_FLAG_TEXTURE_FOR_LEND;
            chain->texture = vulkan_create_texture(&vk, &chain->texture,
                  VIDEO_SCALE_W(dims), 4, 1, NULL, NULL, 0);
            vk.flags = 0;
            VULKAN_MAP_TEXTURE(0, &chain->texture, chain->texture.mapped);
            chain->texture_reader = 0;
         }
         vulkan_frame_texture_settle(&vk, slot, true);
         lent = (int*)chain->texture.mapped;
      }
      if (!redraw)
      {
         shown = ++frames;
         frame = lent && rnd(4) ? lent : &own;
         *frame = shown;
      }
      chain->texture_read = 0;
      vulkan_frame_spare_settle(&vk, frame);
      CHECK(!vk.frame_spare_lent);
      if (frame)
      {
         if (chain->texture.dims != dims)
         {
            vk.flags |= VK_FLAG_TEXTURE_FOR_LEND;
            chain->texture = vulkan_create_texture(&vk, &chain->texture,
                  VIDEO_SCALE_W(dims), 4, 1, NULL, NULL, 0);
            vk.flags = 0;
            VULKAN_MAP_TEXTURE(0, &chain->texture, chain->texture.mapped);
            chain->texture_reader = 0;
         }
         if (frame != chain->texture.mapped)
         {
            vulkan_frame_texture_settle(&vk, slot, false);
            for (i = 0; i < slots; i++)
               CHECK(!gpu[i].busy || gpu[i].reads != chain->texture.mapped);
            *(int*)chain->texture.mapped = *frame;
         }
         vk.last_valid_index = slot;
      }
      else if (vk.last_valid_index != slot)
      {
         chain->texture_read = (uint8_t)(vk.last_valid_index + 1);
         vk.swapchain[vk.last_valid_index].texture_reader = (uint8_t)(slot + 1);
      }
      gpu[slot].busy  = true;
      gpu[slot].reads = (const int*)vk.swapchain[vk.last_valid_index].texture.mapped;
      gpu[slot].shows = shown;
      gpu[slot].at    = n;
      slot            = (slot + 1) % slots;
   }
   for (i = 0; i < slots; i++)
      gpu_done(i);
   if (type == VULKAN_TEXTURE_STREAMED)
      CHECK(!waits && (sizes || made <= 1));
   else
      CHECK(made <= 1);
   if (repeats == slots - 1 && !sizes)
      CHECK(type ? waits : made == 1);
   for (i = 0; i < 4096; i++)
   {
      free(pages[i]);
      pages[i] = NULL;
   }
}

int main(void)
{
   unsigned slots, repeats, lends;
   for (slots = 2; slots <= SLOTS_MAX; slots++)
      for (repeats = 0; repeats <= 9; repeats++)
         for (lends = 0; lends < 3; lends++)
         {
            run(slots, repeats, lends, VULKAN_TEXTURE_STREAMED, false);
            run(slots, repeats, lends, VULKAN_TEXTURE_STREAMED, true);
            /* No such texture to be had: waited for, as ever */
            run(slots, repeats, 0, VULKAN_TEXTURE_STAGING, false);
         }
   if (!fails)
      printf("PASS frame textures and their spare\n");
   return fails != 0;
}
