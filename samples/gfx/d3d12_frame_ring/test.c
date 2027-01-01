/* The D3D12 driver's frame ring (gfx/drivers/d3d12.c, extracted by
 * run.py) against a fake queue: the GPU finishes only what a wait asks
 * of it, so every wait the ring makes shows as the GPU work it forces
 * done, and every allocator reset and slot taken is checked against
 * the lists still in flight. */
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned UINT;
typedef unsigned long long UINT64;
typedef long HRESULT;
typedef UINT64 D3D12_GPU_VIRTUAL_ADDRESS;
typedef void *D3D12PipelineState;
#define FAILED(hr) ((hr) < 0)
typedef struct { size_t Begin, End; } D3D12_RANGE;
typedef struct
{
   D3D12_GPU_VIRTUAL_ADDRESS BufferLocation;
   UINT SizeInBytes;
} D3D12_CONSTANT_BUFFER_VIEW_DESC;

/* The fake GPU: what has completed, what was signalled last */
static UINT64 completed, signalled;
static unsigned waits;

typedef struct resource resource_t;
struct resource
{
   struct resource_vtbl
   {
      HRESULT (*Map)(resource_t*, UINT, const D3D12_RANGE*, void**);
      void (*Unmap)(resource_t*, UINT, const D3D12_RANGE*);
   } *lpVtbl;
   uint8_t data[4096];
};
typedef resource_t *D3D12Resource;
static unsigned buffer_maps;
static HRESULT res_map(resource_t *r, UINT s, const D3D12_RANGE *n, void **p)
{
   (void)s; (void)n;
   buffer_maps++;
   *p = r->data;
   return 0;
}
static void res_unmap(resource_t *r, UINT s, const D3D12_RANGE *n)
{
   (void)r; (void)s; (void)n;
}
static struct resource_vtbl res_vtbl = { res_map, res_unmap };

/* An allocator remembers the last signal behind a list recorded from
 * it: resetting it before the GPU passes that is the device error the
 * ring must not make */
typedef struct allocator allocator_t;
struct allocator
{
   struct allocator_vtbl { HRESULT (*Reset)(allocator_t*); } *lpVtbl;
   UINT64 last_signal;
   unsigned resets;
   bool recorded;
};
typedef allocator_t *D3D12CommandAllocator;
static HRESULT alloc_reset(allocator_t *a)
{
   assert(completed >= a->last_signal);
   a->resets++;
   return 0;
}
static struct allocator_vtbl alloc_vtbl = { alloc_reset };

typedef struct { UINT64 BufferLocation; UINT SizeInBytes; } sprite_view_t;
typedef struct cmdlist cmdlist_t;
struct cmdlist
{
   struct cmd_vtbl
   {
      HRESULT (*Reset)(cmdlist_t*, allocator_t*, D3D12PipelineState);
      HRESULT (*Close)(cmdlist_t*);
      void (*IASetVertexBuffers)(cmdlist_t*, UINT, UINT, sprite_view_t*);
   } *lpVtbl;
   allocator_t *allocator;
};
typedef cmdlist_t *D3D12GraphicsCommandList;
typedef cmdlist_t ID3D12CommandList;
static HRESULT cmd_reset(cmdlist_t *c, allocator_t *a, D3D12PipelineState p)
{
   (void)p;
   c->allocator = a;
   return 0;
}
static HRESULT cmd_close(cmdlist_t *c) { (void)c; return 0; }
static unsigned binds;
static void bind_sprites(cmdlist_t *c, UINT start, UINT n, sprite_view_t *view)
{
   assert(c && !start && n == 1 && view->BufferLocation == 123);
   binds++;
}
static struct cmd_vtbl cmd_vtbl = { cmd_reset, cmd_close, bind_sprites };

typedef struct fence fence_t;
struct fence
{
   struct fence_vtbl { UINT64 (*GetCompletedValue)(fence_t*); } *lpVtbl;
};
typedef fence_t *D3D12Fence;
static UINT64 fence_completed(fence_t *f) { (void)f; return completed; }
static struct fence_vtbl fence_vtbl = { fence_completed };

typedef struct queue queue_t;
static allocator_t *executing;
struct queue
{
   struct queue_vtbl
   {
      void (*ExecuteCommandLists)(queue_t*, UINT, ID3D12CommandList* const*);
      HRESULT (*Signal)(queue_t*, fence_t*, UINT64);
   } *lpVtbl;
};
typedef queue_t *D3D12CommandQueue;
static void queue_execute(queue_t *q, UINT n, ID3D12CommandList* const *l)
{
   (void)q; (void)n;
   executing = l[0]->allocator;
}
static HRESULT queue_signal(queue_t *q, fence_t *f, UINT64 v)
{
   (void)q; (void)f;
   assert(v > signalled);
   signalled = v;
   if (executing)
      executing->last_signal = v;
   executing = NULL;
   return 0;
}
static struct queue_vtbl queue_vtbl = { queue_execute, queue_signal };

typedef struct { float data[16]; } math_matrix_4x4;
#define ALIGN(n)
#include <stddef.h>
#include "effect.inc"
#undef ALIGN
typedef struct { size_t ptr; } D3D12_CPU_DESCRIPTOR_HANDLE;
typedef struct
{
   D3D12_CPU_DESCRIPTOR_HANDLE cpu;
   unsigned stride;
   int start;
   bool map[64];
} d3d12_descriptor_heap_t;
typedef struct
{
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_uav, cpu_src;
   D3D12Resource planes;
} d3d12_planar_t;
#define D3D12_FRAME_IMPORT 1
#define D3D12_IMPORT_TEXTURES 2
#define D3D12_IMPORT_FENCES 2
typedef struct {
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_uav,cpu_planes[D3D12_IMPORT_TEXTURES];
   D3D12Resource tex[D3D12_IMPORT_TEXTURES],fence[D3D12_IMPORT_FENCES];
   unsigned num_fences;
} d3d12_import_t;
typedef struct d3d12_media_version d3d12_media_version_t;
typedef struct
{
   d3d12_media_version_t **media_versions,*media_version;
   unsigned media_version_count;
   bool media_compute;
   D3D12Resource handle, mask_heap, upload_buffer, upload_buffer2;
   d3d12_descriptor_heap_t *srv_heap;
   struct { unsigned Width, Height; unsigned short MipLevels; int Format; } desc;
   struct { struct { UINT RowPitch; } Footprint; } layout;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_descriptor[4];
   d3d12_planar_t *planar;
   d3d12_import_t *import;
   uint8_t *lend_mapped[2];
   UINT64 upload_fence, lend_fence[2];
   unsigned lent, pending;
   bool dirty;
} d3d12_texture_t;
struct d3d12_media_version {d3d12_texture_t texture;unsigned refs;};
#define countof(a) (sizeof(a) / sizeof((a)[0]))
/* What Release() let go of */
static unsigned released;
#define Release(p) do { if (p) { released++; (p) = NULL; } } while (0)
typedef struct
{
   UINT64 media_submit_serial;
   struct
   {
      D3D12CommandQueue handle;
      D3D12CommandAllocator allocator[2];
      D3D12GraphicsCommandList cmd;
      D3D12Fence fence;
      UINT64 fenceValue, frameSignal, slotSignal[2];
      unsigned slot, depth;
   } queue;
   int device;
   struct { int offset, capacity; D3D12Resource vbo; sprite_view_t vbo_view; } sprites;
   D3D12Resource ubo;
   D3D12_CONSTANT_BUFFER_VIEW_DESC ubo_view;
   struct { dxgi_hdr_uniform_t ubo_values; } hdr;
   uint8_t *ubo_mapped;
   d3d12_effect_params_t ubo_written;
   math_matrix_4x4 mvp;
   struct { unsigned mvp_stale; } frame;
   unsigned ubo_stale;
} d3d12_video_t;

/* The GPU finishes what the wait is for, and no more */
static void d3d12_fence_wait(d3d12_video_t *d3d12, UINT64 value)
{
   (void)d3d12;
   if (completed >= value)
      return;
   assert(value <= signalled);
   completed = value;
   waits++;
}

static resource_t second_buffer;
static bool second_fails;
static bool d3d12_texture_upload_buffer2(d3d12_video_t *d3d12,
      d3d12_texture_t *texture)
{
   (void)d3d12;
   if (!texture->upload_buffer2 && !second_fails)
      texture->upload_buffer2 = &second_buffer;
   return texture->upload_buffer2 != NULL;
}

/* Retired behind @fence, as d3d12_retire() keeps them */
static d3d12_texture_t *retired_texture;
static UINT64 retired_fence;
static void d3d12_retire(d3d12_video_t *d3d12, d3d12_texture_t *texture,
      void *object, UINT64 fence)
{
   (void)d3d12; (void)object;
   assert(!retired_texture);
   retired_texture = texture;
   retired_fence   = fence;
}
typedef void IUnknown;
typedef resource_t ID3D12Resource;

/* The font atlas and the D3D12 font, as far as staging reads them */
#define VIDEO_SCALE_PACK(w, h) (((unsigned)(w) << 16) | (unsigned)(h))
#define VIDEO_SCALE_W(p)       ((unsigned)(p) >> 16)
#define VIDEO_SCALE_H(p)       ((unsigned)(p) & 0xFFFFu)
#define VIDEO_SCALE_MIN(a, b)  VIDEO_SCALE_PACK( \
      VIDEO_SCALE_W(a) < VIDEO_SCALE_W(b) ? VIDEO_SCALE_W(a) : VIDEO_SCALE_W(b), \
      VIDEO_SCALE_H(a) < VIDEO_SCALE_H(b) ? VIDEO_SCALE_H(a) : VIDEO_SCALE_H(b))
#define VIDEO_SCALE_MAX(a, b)  VIDEO_SCALE_PACK( \
      VIDEO_SCALE_W(a) > VIDEO_SCALE_W(b) ? VIDEO_SCALE_W(a) : VIDEO_SCALE_W(b), \
      VIDEO_SCALE_H(a) > VIDEO_SCALE_H(b) ? VIDEO_SCALE_H(a) : VIDEO_SCALE_H(b))
#define DXGI_FORMAT_A8_UNORM 65
#define FONT_ATLAS_FORMAT_A8  0
#define FONT_ATLAS_FORMAT_A16 1
#define FONT_ATLAS_DIRTY_MAX  16
struct font_atlas
{
   uint8_t *buffer;
   unsigned width, height;
   unsigned dirty_xy0, dirty_xy1;
   unsigned dirty_rect[FONT_ATLAS_DIRTY_MAX][2];
   unsigned dirty_rects;
   int format;
   bool dirty;
};
/* gfx/font_driver.h's readers, and a list that joins all it is given
 * once full */
static unsigned font_atlas_dirty_rects(const struct font_atlas *a)
{
   return a->dirty_rects ? a->dirty_rects : 1;
}
static void font_atlas_dirty_rect(const struct font_atlas *a,
      unsigned i, unsigned *xy0, unsigned *xy1)
{
   *xy0 = a->dirty_rects ? a->dirty_rect[i][0] : a->dirty_xy0;
   *xy1 = a->dirty_rects ? a->dirty_rect[i][1] : a->dirty_xy1;
}
static void font_dirty_rects_add(unsigned (*r)[2], unsigned *n,
      unsigned pos, unsigned end)
{
   if (*n < FONT_ATLAS_DIRTY_MAX)
   {
      r[*n][0]     = pos;
      r[(*n)++][1] = end;
      return;
   }
   r[*n - 1][0] = VIDEO_SCALE_MIN(r[*n - 1][0], pos);
   r[*n - 1][1] = VIDEO_SCALE_MAX(r[*n - 1][1], end);
}
typedef struct
{
   d3d12_texture_t    texture;
   struct font_atlas *atlas;
   D3D12Resource      map_buf[2];
   uint8_t           *map_ptr[2];
   unsigned           region_rect[FONT_ATLAS_DIRTY_MAX][2];
   unsigned           region_rects;
} d3d12_font_t;

typedef struct { float data[14]; } d3d12_sprite_t;
struct d3d12_retired { IUnknown *object; UINT64 fence; };
static resource_t next_buffer;
static struct d3d12_retired previous;
#define D3D12_HEAP_TYPE_UPLOAD 1
static UINT64 d3d12_create_buffer(int device, int type, UINT bytes, D3D12Resource *out)
{
   (void)device;
   assert(type == D3D12_HEAP_TYPE_UPLOAD && bytes);
   *out = &next_buffer;
   return 123;
}
static bool d3d12_retired_push(d3d12_video_t *video, struct d3d12_retired *old)
{
   if (!video->queue.handle)
      return false;
   previous = *old;
   return true;
}
/* The upload a texture's update writes */
#define DXGI_FORMAT_R16G16B16A16_FLOAT 10
#define DXGI_FORMAT_R10G10B10A2_UNORM  24
#define DXGI_FORMAT_B8G8R8A8_UNORM     87
enum video_texture_update { VIDEO_TEXTURE_UPDATE_REFUSED, VIDEO_TEXTURE_UPDATE_DONE, VIDEO_TEXTURE_UPDATE_DROPPED };
struct texture_image { const void *planar; const uint32_t *pixels; unsigned width, height; bool fp16, pix10; };
static unsigned planes_written;
static D3D12Resource planes_buffer;
static bool d3d12_planar_write(d3d12_texture_t *t, const struct texture_image *image)
{
   (void)image;
   planes_written++;
   planes_buffer = t->upload_buffer;
   t->dirty      = true;
   return true;
}
#define d3d12_update_texture(w, h, pitch, fmt, px, t) ((void)(px))
#define d3d12_update_texture_into(w, h, pitch, fmt, px, t, buf) ((void)(px))
#include "ring.inc"

static d3d12_video_t d3d12;
static allocator_t allocators[2];
static cmdlist_t cmd;
static fence_t fence;
static queue_t queue;
static resource_t ubo;

/* A frame as d3d12_gfx_frame_body() records one: its slot, its list,
 * then @extra lists of its own (black frames, repeats) */
static void frame(unsigned depth, unsigned extra)
{
   UINT64 serial = d3d12.media_submit_serial;
   d3d12.queue.depth = depth;
   d3d12_slot_begin(&d3d12);
   d3d12_cmd_begin(&d3d12, NULL);
   d3d12_cmd_execute(&d3d12);
   assert(d3d12.media_submit_serial==++serial);
   while (extra--)
   {
      d3d12_cmd_begin(&d3d12, NULL);
      d3d12_cmd_execute(&d3d12);
      assert(d3d12.media_submit_serial==++serial);
   }
}

static void setup(void)
{
   memset(&d3d12, 0, sizeof(d3d12));
   memset(allocators, 0, sizeof(allocators));
   completed = signalled = 0;
   waits = 0;
   allocators[0].lpVtbl = allocators[1].lpVtbl = &alloc_vtbl;
   cmd.lpVtbl   = &cmd_vtbl;
   fence.lpVtbl = &fence_vtbl;
   queue.lpVtbl = &queue_vtbl;
   ubo.lpVtbl   = &res_vtbl;
   memset(ubo.data, 0, sizeof(ubo.data));
   d3d12.queue.handle       = &queue;
   d3d12.queue.allocator[0] = &allocators[0];
   d3d12.queue.allocator[1] = &allocators[1];
   d3d12.queue.cmd          = &cmd;
   d3d12.queue.fence        = &fence;
   d3d12.sprites.capacity   = 100;
   d3d12.ubo                = &ubo;
   d3d12.ubo_mapped         = ubo.data;
   d3d12.ubo_view.SizeInBytes    = D3D12_SLOT_BYTES;
   d3d12.ubo_view.BufferLocation = 0x10000;
}

int main(void)
{
   unsigned i;

   /* A final controller marker after a full slot must not rewrite
    * the already recorded background and menu strips. */
   setup();
   d3d12.queue.slot = 1;
   d3d12.sprites.vbo = &ubo;
   d3d12.sprites.offset = 199;
   assert(d3d12_sprite_reserve(&d3d12, 1) && !binds);
   d3d12.sprites.offset++;
   d3d12.queue.handle = NULL;
   assert(!d3d12_sprite_reserve(&d3d12, 1) && !binds);
   assert(d3d12.sprites.vbo == &ubo && d3d12.sprites.offset == 200);
   d3d12.queue.handle = &queue;
   assert(d3d12_sprite_reserve(&d3d12, 1) && binds == 1);
   assert(previous.object == &ubo && previous.fence == d3d12.queue.fenceValue + 1);
   assert(d3d12.sprites.vbo == &next_buffer && d3d12.sprites.capacity == 200);
   assert(d3d12.sprites.offset == 200 && D3D12_SPRITES_END(&d3d12) == 400);
   assert(!d3d12_sprite_reserve(&d3d12, (size_t)-1));
   released = 0;

   /* One frame in flight, as without Driver Pacing: every frame, and
    * every list after a frame's own, waits for the last list. */
   setup();
   for (i = 0; i < 6; i++)
   {
      UINT64 last = d3d12.queue.frameSignal;
      frame(1, i & 1);
      assert(completed >= last);
      assert(d3d12.queue.slot == (i + 1) % D3D12_FRAMES);
      assert(d3d12.sprites.offset == (int)d3d12.queue.slot * 100);
   }
   assert(completed == signalled - 1);
   /* The allocators are reset with every list, as one was */
   assert(allocators[0].resets + allocators[1].resets == 9);

   /* Two in flight, under Driver Pacing: a frame waits only for the
    * frame before the last, and the last stays the GPU's. */
   setup();
   frame(2, 0);
   frame(2, 0);
   assert(waits == 0 && completed == 0 && signalled == 2);
   for (i = 0; i < 6; i++)
   {
      UINT64 last = d3d12.queue.frameSignal;
      frame(2, 0);
      assert(completed == last - 1);
      assert(completed < d3d12.queue.frameSignal - 1);
   }
   /* A black frame or a repeat follows its frame without waiting for
    * it, the allocator kept until the slot comes round again */
   {
      unsigned w = waits;
      UINT64 c   = completed;
      unsigned r = allocators[d3d12.queue.slot].resets;
      d3d12_cmd_begin(&d3d12, NULL);
      d3d12_cmd_execute(&d3d12);
      d3d12_cmd_begin(&d3d12, NULL);
      d3d12_cmd_execute(&d3d12);
      assert(waits == w && completed == c);
      assert(allocators[d3d12.queue.slot].resets == r);
      /* the slot's next frame waits for all of them */
      frame(2, 0);
      frame(2, 0);
      assert(completed == signalled - 2);
   }
   /* What a frame lets go of or changes in place waits for all */
   d3d12_queue_settle(&d3d12);
   assert(completed == signalled);
   frame(2, 0);
   frame(2, 0);
   /* Back to one: everything before is waited for */
   frame(1, 0);
   assert(completed == signalled - 1);

   /* The constants draws bind without writing: a slot taken again has
    * the last written, written once */
   setup();
   frame(1, 0);
   {
      unsigned slot = d3d12.queue.slot;
      d3d12_uniform_t *current = d3d12_effect_slot(&d3d12, slot);
      d3d12_uniform_t *next = d3d12_effect_slot(&d3d12, slot ^ 1);
      float ribbon[200] = {1.0f};
      dxgi_hdr_uniform_t game, post, other;
      assert(D3D12_HDR_GAME_OFFSET == 1024 && D3D12_HDR_POST_OFFSET == 1280);
      assert(D3D12_HDR_SPRITE_OFFSET == 1536 && D3D12_MVP_OFFSET == 1792);
      assert(D3D12_SLOT_BYTES == 2048);
      d3d12.frame.mvp_stale = 3u;
      d3d12.mvp.data[0] = 2.0f;
      assert(d3d12_frame_mvp(&d3d12) == 0x10000 + slot * D3D12_SLOT_BYTES + D3D12_MVP_OFFSET);
      assert(!memcmp((uint8_t*)current + D3D12_MVP_OFFSET, &d3d12.mvp, sizeof(d3d12.mvp)));
      assert(d3d12.frame.mvp_stale == (1u << (slot ^ 1)));
      d3d12.hdr.ubo_values.mvp.data[0] = 2.0f;
      d3d12_hdr_init_slots(&d3d12);
      d3d12.hdr.ubo_values.mvp.data[0] = 9.0f;
      d3d12.hdr.ubo_values.hdr_mode = 1;
      d3d12_hdr_write(&d3d12, D3D12_HDR_GAME_OFFSET);
      d3d12.hdr.ubo_values.hdr_mode = 2;
      d3d12_hdr_write(&d3d12, D3D12_HDR_POST_OFFSET);
      memcpy(&game, (uint8_t*)current + D3D12_HDR_GAME_OFFSET, sizeof(game));
      memcpy(&post, (uint8_t*)current + D3D12_HDR_POST_OFFSET, sizeof(post));
      memcpy(&other, (uint8_t*)next + D3D12_HDR_GAME_OFFSET, sizeof(other));
      assert(game.mvp.data[0] == 2.0f && post.mvp.data[0] == 2.0f);
      assert(game.hdr_mode == 1 && post.hdr_mode == 2 && other.hdr_mode == 0);
      assert(sizeof(*current) == 880);
      assert((uint8_t*)&current->params - (uint8_t*)current == 64);
      assert((uint8_t*)current->ribbon - (uint8_t*)current == 80);
      ribbon[199] = 9.0f;
      current->mvp.data[0] = next->mvp.data[0] = 2.0f;
      next->ribbon[0][0] = 3.0f;
      d3d12.ubo_written.alpha = 0.5f;
      d3d12.ubo_written.width = 640.0f;
      d3d12.ubo_stale = 3u;
      d3d12_effect_write(&d3d12, slot, ribbon);
      assert(d3d12.ubo_stale == (1u << (slot ^ 1)));
      assert(current->params.alpha == 0.5f && next->params.alpha == 0.0f);
      assert(!memcmp(current->ribbon, ribbon, sizeof(ribbon)));
      frame(2, 0);
      assert(d3d12.ubo_stale == 0);
      assert(!memcmp(&next->params, &current->params, sizeof(next->params)));
      assert(current->mvp.data[0] == 2.0f && next->mvp.data[0] == 2.0f);
      assert(next->ribbon[0][0] == 3.0f);
      assert(d3d12_cb_slot(&d3d12.ubo_view, 1) == 0x10000 + 2048);
      d3d12_frame_mvp(&d3d12);
      assert(!d3d12.frame.mvp_stale);
      assert(!memcmp((uint8_t*)next + D3D12_MVP_OFFSET, &d3d12.mvp, sizeof(d3d12.mvp)));
   }

   /* An upload buffer still read by a frame in flight */
   {
      resource_t first;
      d3d12_texture_t t;
      setup();
      frame(1, 0);
      frame(1, 0);
      memset(&t, 0, sizeof(t));
      t.upload_buffer = &first;
      /* the last frame copied from it, still running */
      t.upload_fence  = signalled;
      t.lend_fence[0] = signalled;
      completed       = signalled - 1;
      /* one frame in flight: dropped, or waited for, as before */
      d3d12.queue.depth = 1;
      assert(!d3d12_texture_upload_turn(&d3d12, &t, false));
      assert(t.upload_buffer == &first && !t.upload_buffer2);
      waits = 0;
      assert(d3d12_texture_upload_turn(&d3d12, &t, true));
      assert(waits == 1 && completed == signalled && t.upload_buffer == &first);
      /* two: the second buffer takes its place, nothing waited for */
      completed         = signalled - 1;
      d3d12.queue.depth = 2;
      waits             = 0;
      assert(d3d12_texture_upload_turn(&d3d12, &t, false));
      assert(waits == 0 && t.upload_buffer == &second_buffer);
      assert(t.upload_buffer2 == &first && t.lend_fence[1] == signalled);
      /* written, not yet copied: the same buffer again */
      t.dirty = true;
      assert(d3d12_texture_upload_turn(&d3d12, &t, false));
      assert(t.upload_buffer == &second_buffer);
      /* copied by a frame in flight too: both busy */
      t.dirty         = false;
      t.upload_fence  = signalled;
      assert(!d3d12_texture_upload_turn(&d3d12, &t, false));
      assert(t.upload_buffer == &second_buffer);
      assert(d3d12_texture_upload_turn(&d3d12, &t, true));
      assert(waits == 1 && completed == signalled);
      /* lent buffers are their producer's */
      t.lent         = 1;
      t.upload_fence = signalled + 1;
      assert(d3d12_texture_upload_turn(&d3d12, &t, false));
      /* no second buffer to be had */
      memset(&t, 0, sizeof(t));
      t.upload_buffer = &first;
      t.upload_fence  = signalled;
      completed       = signalled - 1;
      second_fails    = true;
      assert(!d3d12_texture_upload_turn(&d3d12, &t, false));
      second_fails    = false;
   }
   /* A movie's planes: the next frame's go into the second buffer while
    * the first is read, and only with both in flight does one drop */
   {
      resource_t first;
      d3d12_texture_t t;
      d3d12_planar_t planar;
      struct texture_image image;
      unsigned i;
      setup();
      frame(1, 0);
      frame(1, 0);
      memset(&t, 0, sizeof(t));
      memset(&image, 0, sizeof(image));
      image.width     = t.desc.Width  = 16;
      image.height    = t.desc.Height = 8;
      t.desc.MipLevels = 1;
      t.upload_buffer = &first;
      t.planar        = &planar;
      /* a picture is not planes */
      assert(d3d12_gfx_update_texture_internal(&d3d12, (uintptr_t)&t, &image)
            == VIDEO_TEXTURE_UPDATE_REFUSED);
      image.planar    = &image;
      planes_written  = 0;
      waits           = 0;
      d3d12.queue.depth = 2;
      completed       = signalled - 1;
      t.upload_fence  = t.lend_fence[0] = signalled;
      assert(d3d12_gfx_update_texture_internal(&d3d12, (uintptr_t)&t, &image)
            == VIDEO_TEXTURE_UPDATE_DONE);
      assert(planes_written == 1 && planes_buffer == &second_buffer);
      /* drawn by a frame that is still to finish */
      t.dirty         = false;
      t.upload_fence  = t.lend_fence[0] = signalled + 1;
      assert(d3d12_gfx_update_texture_internal(&d3d12, (uintptr_t)&t, &image)
            == VIDEO_TEXTURE_UPDATE_DROPPED);
      assert(planes_written == 1);
      /* and from then on in turns, none dropped */
      for (i = 0; i < 4; i++)
      {
         D3D12Resource was = t.upload_buffer;
         completed++;
         signalled++;
         assert(d3d12_gfx_update_texture_internal(&d3d12, (uintptr_t)&t, &image)
               == VIDEO_TEXTURE_UPDATE_DONE);
         assert(planes_written == i + 2 && planes_buffer != was && !waits);
         t.dirty        = false;
         t.upload_fence = t.lend_fence[0] = signalled + 1;
      }
   }
   /* Font atlas staging: several strings in one frame bring new
    * glyphs, each one's copy recorded in the frame being recorded. No
    * wait may be for a fence that frame has not yet signalled - with
    * one frame in flight and with two - and an atlas larger than the
    * texture it could not follow is staged only where the texture is */
   {
      static uint8_t atlas_buf[32 * 32];
      static resource_t first;
      struct font_atlas atlas;
      d3d12_font_t font;
      unsigned depth, s;
      for (depth = 1; depth <= 2; depth++)
      {
         setup();
         frame(depth, 0);
         frame(depth, 0);
         memset(&atlas, 0, sizeof(atlas));
         memset(&font, 0, sizeof(font));
         first.lpVtbl                         = &res_vtbl;
         second_buffer.lpVtbl                 = &res_vtbl;
         atlas.buffer                         = atlas_buf;
         atlas.width                          = 16;
         atlas.height                         = 16;
         font.atlas                           = &atlas;
         font.texture.upload_buffer           = &first;
         font.texture.desc.Format             = DXGI_FORMAT_A8_UNORM;
         font.texture.desc.Width              = 16;
         font.texture.desc.Height             = 16;
         font.texture.layout.Footprint.RowPitch = 32;
         /* the previous frame's copy, still running */
         font.texture.upload_fence            = signalled;
         completed                            = signalled - 1;
         d3d12.queue.depth                    = depth;
         waits                                = 0;
         buffer_maps                          = 0;
         for (s = 0; s < 3; s++)
         {
            atlas.dirty     = true;
            atlas.dirty_xy0 = VIDEO_SCALE_PACK(s * 4, 0);
            atlas.dirty_xy1 = VIDEO_SCALE_PACK(s * 4 + 4, 4);
            if (depth == 1 && s == 0)
            {
               /* No spare at depth one: preserve the update and retry
                * once the earlier copy has completed. */
               assert(!d3d12_font_stage_dirty(&d3d12, &font));
               assert(atlas.dirty && !buffer_maps && !waits);
               completed = signalled;
            }
            assert(d3d12_font_stage_dirty(&d3d12, &font));
            assert(!atlas.dirty && font.region_rects);
            /* the draw records its copy, as d3d12_font_upload_region */
            font.texture.upload_fence = d3d12.queue.fenceValue + 1;
            font.region_rects         = 0;
         }
         assert(!waits);
         /* the buffer the strings are staged into, mapped once */
         assert(buffer_maps == 1);
      }
      /* Both buffers are still being read. No map, copy or wait
       * until the next draw can safely use one of them. */
      font.texture.upload_fence = signalled;
      font.texture.lend_fence[1] = signalled;
      atlas.dirty = true;
      assert(!d3d12_font_stage_dirty(&d3d12, &font));
      assert(atlas.dirty && !font.region_rects && !waits && buffer_maps == 1);
      /* the texture stayed 16x16 while the atlas grew to 32x32 */
      atlas.width               = 32;
      atlas.height              = 32;
      atlas.dirty               = true;
      atlas.dirty_xy0           = 0;
      atlas.dirty_xy1           = VIDEO_SCALE_PACK(32, 32);
      font.texture.upload_fence = 0;
      d3d12_font_stage_dirty(&d3d12, &font);
      assert(font.region_rects == 1
            && font.region_rect[0][1] == VIDEO_SCALE_PACK(16, 16));
      /* still the one map, however many regions it took */
      assert(buffer_maps == 1);
      /* two cells far apart staged as two regions */
      font.region_rects       = 0;
      font.texture.upload_fence = d3d12.queue.fenceValue + 1;
      atlas.width             = 16;
      atlas.height            = 16;
      atlas.dirty             = true;
      atlas.dirty_xy0         = 0;
      atlas.dirty_xy1         = VIDEO_SCALE_PACK(16, 16);
      atlas.dirty_rect[0][0]  = 0;
      atlas.dirty_rect[0][1]  = VIDEO_SCALE_PACK(2, 2);
      atlas.dirty_rect[1][0]  = VIDEO_SCALE_PACK(12, 12);
      atlas.dirty_rect[1][1]  = VIDEO_SCALE_PACK(16, 16);
      atlas.dirty_rects       = 2;
      d3d12_font_stage_dirty(&d3d12, &font);
      assert(font.region_rects == 2
            && font.region_rect[1][0] == VIDEO_SCALE_PACK(12, 12));
      assert(buffer_maps == 1);
   }
   /* A texture let go while a frame in flight may draw from it goes
    * behind the frame being recorded, its views kept until then and
    * its description left for the texture made next; with nothing in
    * flight, at once, as before */
   {
      static resource_t res[3];
      static d3d12_descriptor_heap_t heap;
      d3d12_texture_t t;
      setup();
      frame(2, 0);
      frame(2, 0);
      memset(&heap, 0, sizeof(heap));
      heap.cpu.ptr = 1000;
      heap.stride  = 10;
      heap.map[3]  = true;
      memset(&t, 0, sizeof(t));
      t.handle            = &res[0];
      t.upload_buffer     = &res[1];
      t.mask_heap         = &res[2];
      t.srv_heap          = &heap;
      t.desc.Width        = 64;
      t.desc.MipLevels    = 1;
      t.cpu_descriptor[0].ptr = 1030;
      completed           = signalled - 1;
      released            = 0;
      d3d12_release_texture(&d3d12, &t);
      assert(retired_texture && retired_fence == d3d12.queue.fenceValue + 1);
      assert(!released && heap.map[3]);
      assert(!t.handle && !t.mask_heap && !t.upload_buffer && !t.cpu_descriptor[0].ptr);
      assert(t.desc.Width == 64);
      assert(retired_texture->handle == &res[0]
            && retired_texture->mask_heap == &res[2]
            && retired_texture->cpu_descriptor[0].ptr == 1030);
      /* its fence passed, it goes for good */
      completed = signalled;
      d3d12_release_texture(NULL, retired_texture);
      assert(released == 3 && !heap.map[3]);
      free(retired_texture);
      retired_texture = NULL;
      /* nothing in flight: at once */
      t.handle                = &res[0];
      t.cpu_descriptor[0].ptr = 1030;
      heap.map[3]             = true;
      released                = 0;
      d3d12_release_texture(&d3d12, &t);
      assert(!retired_texture && released == 1 && !heap.map[3] && !t.handle);
   }
   /* Dropping a logical history lease never retires/copies its wrapper.
    * The last native descriptor reference still retires behind the GPU. */
   {
      static resource_t res[2];
      static d3d12_descriptor_heap_t heap;
      d3d12_texture_t owner, history;
      d3d12_media_version_t *version;
      setup();frame(2,0);frame(2,0);
      memset(&heap,0,sizeof(heap));heap.cpu.ptr=1000;heap.stride=10;heap.map[3]=heap.map[4]=true;
      memset(&owner,0,sizeof(owner));memset(&history,0,sizeof(history));
      version=(d3d12_media_version_t*)calloc(1,sizeof(*version));assert(version);
      version->refs=2;version->texture.handle=&res[0];version->texture.srv_heap=&heap;
      version->texture.desc.MipLevels=1;version->texture.cpu_descriptor[0].ptr=1030;
      version->texture.media_compute=true;version->texture.cpu_descriptor[1].ptr=1040;
      owner=version->texture;owner.upload_buffer=&res[1];owner.media_version=version;
      owner.media_versions=(d3d12_media_version_t**)calloc(1,sizeof(*owner.media_versions));
      assert(owner.media_versions);owner.media_versions[0]=version;owner.media_version_count=1;
      history=version->texture;history.media_version=version;
      completed=signalled-1;released=0;
      d3d12_release_texture(&d3d12,&history);
      assert(version->refs==1 && !retired_texture && !released && heap.map[3] && heap.map[4]);
      d3d12_release_texture(&d3d12,&owner);
      assert(retired_texture && !released && heap.map[3] && heap.map[4]);
      completed=signalled;d3d12_release_texture(NULL,retired_texture);
      assert(released==2 && !heap.map[3] && !heap.map[4]);
      free(retired_texture);retired_texture=NULL;
   }
   /* An imported owner has no upload buffer. Its source cache still
    * retires, while history keeps the output and both views alive. */
   {
      static resource_t res[2];
      static d3d12_descriptor_heap_t heap;
      d3d12_texture_t owner,history;
      d3d12_media_version_t *version;
      setup();frame(2,0);frame(2,0);
      memset(&heap,0,sizeof(heap));heap.cpu.ptr=1000;heap.stride=10;
      heap.map[3]=heap.map[4]=heap.map[5]=heap.map[6]=true;
      memset(&owner,0,sizeof(owner));memset(&history,0,sizeof(history));
      version=(d3d12_media_version_t*)calloc(1,sizeof(*version));assert(version);
      version->refs=2;version->texture.handle=&res[0];version->texture.srv_heap=&heap;
      version->texture.desc.MipLevels=1;version->texture.media_compute=true;
      version->texture.cpu_descriptor[0].ptr=1030;version->texture.cpu_descriptor[1].ptr=1040;
      owner=version->texture;owner.media_compute=false;owner.cpu_descriptor[1].ptr=0;
      owner.media_versions=(d3d12_media_version_t**)calloc(1,sizeof(*owner.media_versions));assert(owner.media_versions);
      owner.media_versions[0]=owner.media_version=version;owner.media_version_count=1;
      owner.import=(d3d12_import_t*)calloc(1,sizeof(*owner.import));assert(owner.import);
      owner.import->cpu_planes[0].ptr=1050;owner.import->tex[0]=&res[1];
      history=version->texture;history.media_version=version;
      completed=signalled-1;released=0;
      d3d12_release_texture(&d3d12,&owner);
      assert(retired_texture && !released && heap.map[5] && heap.map[6]);
      completed=signalled;d3d12_release_texture(NULL,retired_texture);
      assert(released==1 && !heap.map[5] && !heap.map[6] && heap.map[3] && heap.map[4]);
      assert(!retired_texture->import && version->refs==1);
      free(retired_texture);retired_texture=NULL;
      d3d12_release_texture(NULL,&history);
      assert(released==2 && !heap.map[3] && !heap.map[4]);
   }
   puts("D3D12 frame ring: one frame in flight as before, two under"
         " Driver Pacing, slot constants, upload turns, font atlas"
         " staging and textures let go behind the frame PASS");
   return 0;
}
