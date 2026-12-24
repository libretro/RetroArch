/* A hardware core's interface across restarts of the driver: what the core
 * keeps, what it is handed after them, and that nothing is left retained. */
#include <stdio.h>
#include <Foundation/Foundation.h>
#include <defines/cocoa_defines.h>
#include <libretro.h>
#include <libretro_metal.h>

#ifndef __APPLE__
typedef const void *CFTypeRef;
#endif

@protocol MTLTexture
@end

#define METAL_HW_SYNC_INDICES 3

@interface MetalDriver : NSObject
{
   @public
   void *texture;
   unsigned index;
}
- (void)setCoreTexture:(id<MTLTexture>)core_texture;
- (unsigned)coreSyncIndex;
@end

@implementation MetalDriver
- (void)setCoreTexture:(id<MTLTexture>)core_texture
{ texture = (__bridge void *)core_texture; }
- (unsigned)coreSyncIndex { return index; }
@end

/* Devices and queues are counters here */
typedef struct { int refs; } mock_object;
static CFTypeRef mock_retain(CFTypeRef o) { ((mock_object *)o)->refs++; return o; }
static void mock_release(CFTypeRef o) { ((mock_object *)o)->refs--; }
#undef CFRetain
#undef CFRelease
#define CFRetain mock_retain
#define CFRelease mock_release

/* SHIPPING_HW_CORE */

static unsigned failures;
#define CHECK(c, s) do { if (!(c)) { printf("FAIL: %s\n", s); failures++; } } while (0)

static const struct retro_hw_render_interface_metal *front(void *device, void *queue)
{
   return (const struct retro_hw_render_interface_metal *)
      metal_hw_interface(device, queue);
}

int main(void)
{
   mock_object device = {0}, other = {0}, queue = {0}, other_queue = {0};
   const struct retro_hw_render_interface_metal *core, *now;
   MetalDriver *first, *second;
   NSObject *object; /* a texture: ARC retains what is passed for one */
   void *texture;
   unsigned i;

   @autoreleasepool
   {
      first         = [MetalDriver new];
      second        = [MetalDriver new];
      second->index = 2;
      object        = [NSObject new];
      texture       = (__bridge void *)object;

      CHECK(!metal_hw_kept_queue(&device), "nothing is kept at the start");
      CHECK(!metal_hw_driver_up((__bridge void *)first), "nor for the first driver");
      core = front(&device, &queue);
      CHECK(core->device == &device && core->command_queue == &queue,
            "the driver's device and queue");
      core->set_texture(core->handle, texture);
      CHECK(first->texture == texture, "a texture reaches the driver");

      /* Restarts the core is not told of */
      for (i = 0; i < 3; i++)
      {
         metal_hw_driver_down(true);
         core->set_texture(core->handle, texture);
         core->wait_sync_index(core->handle);
         CHECK(core->get_sync_index(core->handle) == 0, "no driver, index 0");
         CHECK(device.refs == 1 && queue.refs == 1, "the core's objects are held");
         CHECK(!metal_hw_kept_queue(&other), "not for another device");
         CHECK(metal_hw_kept_queue(&device) == &queue, "the queue is kept");
         CHECK(metal_hw_driver_up((__bridge void *)second), "a context was kept");
         CHECK(front(&device, &queue) == core, "the core's interface is in front");
         CHECK(core->get_sync_index(core->handle) == 2, "on the new driver");
         CHECK(device.refs == 1 && queue.refs == 1, "and held once");
      }

      /* Back on another device: another interface, and the core's own is
       * good until it has been destroyed */
      metal_hw_driver_down(true);
      CHECK(metal_hw_driver_up((__bridge void *)first), "a context was kept");
      now = front(&other, &other_queue);
      CHECK(now != core, "another device is another interface");
      CHECK(front(&other, &other_queue) == now, "asked for again, the same one");
      CHECK(core->device == &device && device.refs == 1 && queue.refs == 1,
            "the core's objects are still on its device");
      core->set_texture(core->handle, NULL);
      core = now;

      metal_hw_driver_down(true);
      CHECK(!device.refs && !queue.refs, "the first device is let go");
      CHECK(metal_hw_driver_up((__bridge void *)second)
            && front(&other, &other_queue) == core, "the second is kept as well");

      /* A core that is told */
      metal_hw_driver_down(false);
      CHECK(!other.refs && !other_queue.refs, "nothing is held");
      CHECK(!metal_hw_kept_queue(&other), "nothing is kept");
      CHECK(!metal_hw_driver_up((__bridge void *)first), "no context was kept");
      metal_hw_driver_down(false);
#if !__has_feature(objc_arc)
      [first release];
      [second release];
      [object release];
#endif
   }
   if (!failures)
      printf("Metal hardware core interface: kept, replaced and let go across restarts\n");
   return failures ? 1 : 0;
}
