#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "record_ring.h"
#define VIDEO_SHADER_STOCK_BLEND 0
typedef uint32_t UINT64;
struct object;
struct methods
{
   void (*Reset)(struct object*, ...);
   void (*Close)(struct object*);
   void (*ExecuteCommandLists)(struct object*, unsigned, void* const*);
   void (*Signal)(struct object*, struct object*, UINT64);
   UINT64 (*GetCompletedValue)(struct object*);
};
struct object { struct methods *lpVtbl; };
typedef struct object *D3D12GraphicsCommandList;
typedef void ID3D12CommandList;
typedef struct
{
   struct { unsigned dims; } vp;
   struct
   {
      record_ring_t ring;
      UINT64 fence[RECORD_RING_SLOTS];
      UINT64 shot_fence;
      void *shot_readback;
      unsigned frame[RECORD_RING_SLOTS];
      int slot;
      bool enable, streaming, pending;
   } record;
   struct
   {
      D3D12GraphicsCommandList cmd, handle, allocator[1];
      struct object *fence;
      UINT64 fenceValue;
      unsigned slot;
   } queue;
   void *pipes[1];
} d3d12_video_t;
static unsigned captures, drains, cached, resets, closes, executes, waits;
static unsigned shown, fetched;
static UINT64 signalled, completed;
static void reset(struct object *o, ...) { (void)o; resets++; }
static void close_list(struct object *o) { (void)o; closes++; }
static void execute(struct object *o, unsigned n, void* const *lists)
{ (void)o; (void)lists; assert(n == 1); executes++; }
static void signal_fence(struct object *o, struct object *f, UINT64 value)
{ (void)o; (void)f; signalled = value; }
static UINT64 get_completed(struct object *o) { (void)o; return completed; }
static d3d12_video_t *resize_target;
static void video_driver_cached_frame(void)
{
   cached++;
   if (resize_target)
      resize_target->vp.dims++;
}
static void d3d12_queue_drain(d3d12_video_t *d)
{ (void)d; drains++; completed = signalled; }
static void d3d12_fence_wait(d3d12_video_t *d, UINT64 value)
{ (void)d; waits++; completed = value; }
static bool d3d12_record_capture(d3d12_video_t *d, D3D12GraphicsCommandList c,
      bool ring)
{
   int slot = record_ring_slot(&d->record.ring, 0, 0);
   (void)c;
   assert(ring && slot >= 0);
   captures++;
   d->record.enable      = true;
   d->record.pending     = true;
   d->record.slot        = slot;
   d->record.frame[slot] = shown;
   return true;
}
static bool d3d12_record_there(d3d12_video_t *d3d12, int slot);
static bool d3d12_record_fetch(d3d12_video_t *d, int slot, uint8_t *buffer,
      bool bgrx)
{
   (void)buffer; (void)bgrx;
   assert(d3d12_record_there(d, slot));
   fetched = d->record.frame[slot];
   return true;
}
#include "selection.h"

static void show(d3d12_video_t *d, unsigned frame)
{
   shown = frame;
   d3d12_record_capture(d, d->queue.cmd, true);
   d3d12_record_signal(d);
}

int main(void)
{
   struct methods methods;
   struct object object;
   d3d12_video_t d;
   unsigned i;
   bool up;
   methods.Reset               = reset;
   methods.Close               = close_list;
   methods.ExecuteCommandLists = execute;
   methods.Signal              = signal_fence;
   methods.GetCompletedValue   = get_completed;
   memset(&d, 0, sizeof(d));
   record_ring_reset(&d.record.ring);
   object.lpVtbl = &methods;
   d.queue.cmd   = d.queue.handle = d.queue.allocator[0] = &object;
   d.queue.fence = &object;
   assert(!d3d12_read_viewport(NULL, NULL, true, false));
   /* Screenshots one after the other, no frame between them */
   for (i = 0; i < 20; i++)
   {
      shown = 100 + i;
      assert(d3d12_read_viewport(&d, NULL, true, false));
      assert(fetched == 100 + i && captures == i + 1);
   }
   assert(drains == 40 && resets == 40 && closes == 20 && executes == 20);
   assert(!d3d12_record_read(&d, NULL, true, &up));
   /* A recording, the GPU three frames late: each frame once, in turn */
   record_ring_reset(&d.record.ring);
   d.record.streaming = true;
   for (i = 1; i <= 100; i++)
   {
      show(&d, i);
      completed = signalled - 3;
      assert(d3d12_read_viewport(&d, NULL, false, true) == (i > 3));
      if (i > 3)
         assert(fetched == i - 3);
   }
   assert(!waits && drains == 40 && !cached);
   /* A GPU that never catches up: waited for, and no frame lost */
   record_ring_reset(&d.record.ring);
   for (i = 1; i <= 100; i++)
   {
      show(&d, i);
      assert(d3d12_read_viewport(&d, NULL, false, true)
            == (i >= RECORD_RING_FULL));
      if (i >= RECORD_RING_FULL)
         assert(fetched == i - RECORD_RING_FULL + 1);
   }
   assert(waits == 101 - RECORD_RING_FULL && drains == 40 && !cached);
   /* The threaded wrapper: the newest that is there, never waited for */
   record_ring_reset(&d.record.ring);
   waits = 0;
   for (i = 1; i <= 3; i++)
   {
      show(&d, i);
      if (i == 1)
         completed = signalled - 1;
      assert(!d3d12_record_read(&d, NULL, true, &up) && !up);
   }
   completed = signalled - 1;
   assert(d3d12_record_read(&d, NULL, false, &up) && up && fetched == 2);
   assert(!d3d12_record_read(&d, NULL, true, &up));
   completed = signalled;
   assert(d3d12_record_read(&d, NULL, true, &up) && fetched == 3);
   assert(!d.record.ring.behind && !waits);
   /* A screenshot's copy alone leaves the ring as it is */
   d.record.pending       = true;
   d.record.slot          = -1;
   d.record.shot_readback = &object;
   d3d12_record_signal(&d);
   assert(d.record.shot_fence == signalled && !d.record.ring.behind);
   /* Resized by the redraw: nothing is copied */
   d.record.shot_readback = NULL;
   d.record.streaming     = false;
   i                      = captures;
   assert(d3d12_read_viewport(&d, NULL, false, false) && cached == 1);
   resize_target          = &d;
   assert(!d3d12_read_viewport(&d, NULL, false, false));
   assert(captures == i + 1 && cached == 2);
   puts("PASS repeated screenshots and a recording's frames in turn");
   return 0;
}
