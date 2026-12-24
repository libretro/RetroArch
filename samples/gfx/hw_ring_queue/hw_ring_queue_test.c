/* Production GL ring publication with scripted queues and completed fences,
 * and the Metal ring from the core's interface to what the driver is given. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <features/features_cpu.h>
#include <retro_timers.h>
#include "../../../gfx/video_thread_hw.c"

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
void video_context_driver_release_current(void)
{
   fputs("Unexpected context handoff in the fence queue harness\n", stderr);
   abort();
}
void video_thread_call_on_waiter(void (*fn)(void*), void *data)
{ (void)fn; (void)data; exit(1); }

static unsigned failures, created, freed, captures;
#define CHECK(c, s) do { if (!(c)) { printf("FAIL: %s\n", s); failures++; } } while (0)

static bool new_fence(void *data, void **fence)
{ (void)data; *fence = (void*)(uintptr_t)++created; return true; }
static void free_fence(void *data, void *fence)
{ (void)data; (void)fence; freed++; }
static bool wait_fence(void *data, void *fence, unsigned us)
{ (void)data; (void)fence; (void)us; return true; }
static bool capture(void *data, unsigned slot, const void *context, unsigned format)
{ (void)data; (void)slot; (void)context; (void)format; captures++; return true; }

typedef struct test_run
{
   thread_video_t *thr;
   retro_atomic_int_t done;
   unsigned taken;
   int published;
} test_run_t;

static void publish(void *data)
{
   test_run_t *t = (test_run_t*)data;
   t->published = video_thread_hw_publish(t->thr, &t->taken);
   retro_atomic_store_release_int(&t->done, 1);
}

static void await_flag(retro_atomic_int_t *flag)
{
   retro_time_t start = cpu_features_get_time_usec();
   while (!retro_atomic_load_acquire_int(flag))
   {
      if (cpu_features_get_time_usec() - start > 5000000)
      {
         fprintf(stderr, "FAIL: queue watchdog\n");
         exit(1);
      }
      retro_sleep(1);
   }
}

static void run_case(int state, int last, bool blocked)
{
   static thread_video_t thr;
   video_poke_interface_t poke;
   hw_ring_t *ring;
   test_run_t t;
   sthread_t *thread;
   memset(&thr, 0, sizeof(thr));
   memset(&poke, 0, sizeof(poke));
   memset(&t, 0, sizeof(t));
   created = freed = captures = 0;
   poke.hw_ring_fence_new = new_fence;
   poke.hw_ring_fence_free = free_fence;
   poke.hw_ring_fence_wait = wait_fence;
   poke.hw_ring_capture = capture;
   thr.poke = &poke;
   if (!retro_eventcount_init(&thr.frame.ring) || !hw_ring_setup(&thr, &ring))
      exit(1);
   ring->api = HW_API_GL;
   ring->index = VIDEO_THREAD_HW_RING - 1;
   ring->gl_queried = true;
   retro_atomic_store_release_int(&ring->last_presented, last);
   thr.frame.slot[0].hw_slot = thr.frame.slot[1].hw_slot = -1;
   thr.frame.slot[0].dupe = true;
   retro_atomic_store_release_int(&thr.frame.state, state);
   t.thr = &thr;
   if (!(thread = sthread_create(publish, &t)))
      exit(1);
   if (blocked)
   {
      await_flag(&thr.frame.ring.waiters);
      retro_sleep(80);
      CHECK(!retro_atomic_load_acquire_int(&t.done),
            "duplicate retains GL slot beyond the short wait");
      retro_atomic_store_release_int(&thr.frame.state, VIDEO_THREAD_RING_MAKE(0, 0, false));
      retro_eventcount_notify(&thr.frame.ring);
   }
   await_flag(&t.done);
   sthread_join(thread);
   CHECK(t.published == VIDEO_THREAD_HW_RING - 1 && !t.taken
         && ring->index == 0 && captures == 1, "publication preserves slot rotation");
   CHECK(!retro_atomic_load_acquire_int(&thr.frame.ring.waiters), "waiter retired");
   video_thread_hw_free(&thr);
   CHECK(!thr.frame.hw_ring && created == freed, "all scripted fences retired");
   retro_eventcount_free(&thr.frame.ring);
}

/* Metal: the interface as a core uses it, and what reaches the driver */

typedef struct { int refs; } fake_texture_t;

CFTypeRef CFRetain(CFTypeRef cf)
{ ((fake_texture_t*)cf)->refs++; return cf; }
void CFRelease(CFTypeRef cf)
{ ((fake_texture_t*)cf)->refs--; }

static struct retro_hw_render_interface_metal metal_real, metal_other;
static struct retro_hw_render_interface_metal *metal_front = &metal_real;
static const void *installed;

static void metal_real_set_texture(void *handle, void *texture)
{ (void)handle; (void)texture; CHECK(false, "the driver's own set_texture is not called"); }
static bool metal_get_interface(void *data,
      const struct retro_hw_render_interface **iface)
{ (void)data; *iface = (const struct retro_hw_render_interface*)metal_front; return true; }
static bool metal_install(void *data, const void *image,
      const void *semaphores, unsigned num_semaphores,
      unsigned src_queue_family, const void *cmd, unsigned num_cmd)
{
   (void)data; (void)src_queue_family;
   CHECK(!semaphores && !num_semaphores && !cmd && !num_cmd,
         "a Metal frame is its texture alone");
   installed = image;
   return true;
}

static void metal_wait(void *data)
{
   test_run_t *t = (test_run_t*)data;
   hw_metal_wait_sync_index(&t->thr);
   retro_atomic_store_release_int(&t->done, 1);
}

static void run_metal(void)
{
   static thread_video_t thr;
   static fake_texture_t tex[VIDEO_THREAD_HW_RING + 1];
   const struct retro_hw_render_interface *base  = NULL;
   const struct retro_hw_render_interface_metal *metal;
   video_poke_interface_t poke;
   hw_ring_t *ring;
   test_run_t t;
   sthread_t *thread;
   unsigned i, taken;
   memset(&thr, 0, sizeof(thr));
   memset(&poke, 0, sizeof(poke));
   memset(&t, 0, sizeof(t));
   memset(&metal_real, 0, sizeof(metal_real));
   metal_real.interface_type    = RETRO_HW_RENDER_INTERFACE_METAL;
   metal_real.interface_version = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
   metal_real.device            = &poke;
   metal_real.command_queue     = &t;
   metal_real.set_texture       = metal_real_set_texture;
   metal_other                  = metal_real;
   metal_other.device           = &thr;
   poke.get_hw_render_interface = metal_get_interface;
   poke.hw_ring_install         = metal_install;
   poke.hw_ring_fence_new       = hw_fence_issued_new;
   poke.hw_ring_fence_free      = hw_fence_issued_free;
   poke.hw_ring_fence_signal    = hw_fence_issued_signal;
   poke.hw_ring_fence_wait      = hw_fence_issued_wait;
   thr.poke                     = &poke;
   thr.frame.slot[0].hw_slot    = thr.frame.slot[1].hw_slot = -1;
   if (     !retro_eventcount_init(&thr.frame.ring)
         || !video_thread_get_hw_render_interface(&thr, &base))
      exit(1);
   metal = (const struct retro_hw_render_interface_metal*)base;
   ring  = (hw_ring_t*)thr.frame.hw_ring;
   CHECK(   metal->interface_type == RETRO_HW_RENDER_INTERFACE_METAL
         && metal->device == &poke && metal->command_queue == &t,
         "the device and the queue are the driver's");
   CHECK(metal->get_sync_index_mask(metal->handle)
         == (1u << VIDEO_THREAD_HW_RING) - 1, "an index per slot");
   CHECK(video_thread_hw_publish(&thr, &taken) == -1,
         "no frame without a texture");

   for (i = 0; i < VIDEO_THREAD_HW_RING * 2; i++)
   {
      unsigned index = metal->get_sync_index(metal->handle);
      int slot;
      CHECK(index == i % VIDEO_THREAD_HW_RING, "indices take turns");
      metal->set_texture(metal->handle, &tex[index]);
      slot = video_thread_hw_publish(&thr, &taken);
      CHECK(slot == (int)index, "the slot the core filled is published");
      video_thread_hw_note_claim(&thr, slot);
      video_thread_hw_before_frame(&thr, slot, false);
      CHECK(installed == &tex[index], "the driver is given the core's texture");
      video_thread_hw_after_frame(&thr, slot);
      slot = video_thread_hw_dupe_slot(&thr, true);
      installed = NULL;
      video_thread_hw_before_frame(&thr, slot, true);
      CHECK(installed == &tex[index], "a repeated frame reads it again");
      video_thread_hw_after_frame(&thr, slot);
      CHECK(tex[index].refs == 1, "one reference while it is in the slot");
   }

   /* A slow presenter: the last frame drawn is on the display, the two
    * after it are queued. The core takes the older one back and goes on,
    * on this very thread, with nothing there to wake it. */
   {
      unsigned last  = (unsigned)retro_atomic_load_acquire_int(&ring->last_presented);
      unsigned next  = metal->get_sync_index(metal->handle);
      int slot;
      CHECK(next != last, "the slot on the display is not the core's");
      thr.frame.slot[0].hw_slot = (int)(VIDEO_THREAD_HW_RING - last - next);
      thr.frame.slot[1].hw_slot = -1;
      retro_atomic_store_release_int(&thr.frame.state,
            VIDEO_THREAD_RING_MAKE(0, 1, false));
      metal->set_texture(metal->handle, &tex[next]);
      slot = video_thread_hw_publish(&thr, &taken);
      CHECK(slot == (int)next && taken == 1,
            "an undrawn frame is taken back, not waited for");
      CHECK(metal->get_sync_index(metal->handle)
            == (unsigned)thr.frame.slot[0].hw_slot, "and its slot is the core's next");
      CHECK(!VIDEO_THREAD_RING_PENDING_OF(
               retro_atomic_load_acquire_int(&thr.frame.state)), "nothing is queued");
      thr.frame.slot[0].hw_slot = -1;
   }

   /* The core's next slot is still queued: a wait holds until it is not */
   i = metal->get_sync_index(metal->handle);
   thr.frame.slot[0].hw_slot = (int)i;
   retro_atomic_store_release_int(&thr.frame.state,
         VIDEO_THREAD_RING_MAKE(0, 1, false));
   t.thr = &thr;
   if (!(thread = sthread_create(metal_wait, &t)))
      exit(1);
   await_flag(&thr.frame.ring.waiters);
   CHECK(!retro_atomic_load_acquire_int(&t.done),
         "a queued frame holds its texture");
   retro_atomic_store_release_int(&thr.frame.state,
         VIDEO_THREAD_RING_MAKE(0, 0, false));
   retro_eventcount_notify(&thr.frame.ring);
   await_flag(&t.done);
   sthread_join(thread);

   metal->set_texture(metal->handle, &tex[VIDEO_THREAD_HW_RING]);
   CHECK(tex[i].refs == 0 && tex[VIDEO_THREAD_HW_RING].refs == 1,
         "another texture takes the slot's reference");
   metal->set_texture(metal->handle, NULL);
   CHECK(tex[VIDEO_THREAD_HW_RING].refs == 0
         && video_thread_hw_publish(&thr, &taken) == -1,
         "a withdrawn texture is let go and makes no frame");
   metal->set_texture(metal->handle, &tex[0]);
   video_thread_hw_free(&thr);
   for (i = 0; i <= VIDEO_THREAD_HW_RING; i++)
      CHECK(tex[i].refs == 0, "no reference is left");

   /* A core that keeps its context calls into nothing between one wrapper
    * and the next, and then has the interface that is in front */
   metal->set_texture(metal->handle, &tex[0]);
   metal->wait_sync_index(metal->handle);
   CHECK(tex[0].refs == 0 && metal->get_sync_index(metal->handle) == 0,
         "without a wrapper nothing is taken");
   CHECK(video_thread_get_hw_render_interface(&thr, &base)
         && base == (const struct retro_hw_render_interface*)metal,
         "the next wrapper hands out the interface the core has");
   metal->set_texture(metal->handle, &tex[0]);
   CHECK(tex[0].refs == 1 && video_thread_hw_publish(&thr, &taken) == 0,
         "and the core draws on with it");
   video_thread_hw_free(&thr);
   /* The driver on another device, with another interface */
   metal_front = &metal_other;
   CHECK(video_thread_get_hw_render_interface(&thr, &base)
         && base != (const struct retro_hw_render_interface*)metal,
         "another one of the driver's is another one of the wrapper's");
   CHECK(metal->device == &poke, "the one the core has is as it was");
   video_thread_hw_free(&thr);
   CHECK(tex[0].refs == 0, "no reference is left of the restart");
   retro_eventcount_free(&thr.frame.ring);
}

int main(void)
{
   run_metal();
   run_case(VIDEO_THREAD_RING_MAKE(0, 1, false), 0, true);
   run_case(VIDEO_THREAD_RING_MAKE(1, 0, true), 0, true);
   run_case(VIDEO_THREAD_RING_MAKE(0, 2, false), 0, true);
   run_case(VIDEO_THREAD_RING_MAKE(1, 2, false), 0, true);
   run_case(VIDEO_THREAD_RING_MAKE(0, 0, false), 0, false);
   run_case(VIDEO_THREAD_RING_MAKE(0, 1, false), 1, false);
   printf("%s hw_ring_queue_test (%u failures)\n", failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
