/* input_sensor_snap.h: the sensor snapshot the poll fills and the
 * shader backends read where it lies, on the video thread. A reader
 * that never waits, never sees two publications mixed in one read nor
 * a slot it holds written to, and gets the newest once the writer
 * stops. Run under TSan as well. */
#include <stdio.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "input/input_sensor_snap.h"

#define PUBLICATIONS 200000

static input_sensor_snap_t snap;
static retro_atomic_int_t done;
static unsigned failures;

#define CHECK(c, msg) do { if (!(c)) { \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, msg); failures++; } } while (0)

static void publish(float g, float a, float r)
{
   float *v = input_sensor_snap_lend(&snap);
   v[INPUT_SENSOR_SNAP_GYRO]  = v[INPUT_SENSOR_SNAP_GYRO  + 1] = v[INPUT_SENSOR_SNAP_GYRO  + 2] = g;
   v[INPUT_SENSOR_SNAP_ACCEL] = v[INPUT_SENSOR_SNAP_ACCEL + 1] = v[INPUT_SENSOR_SNAP_ACCEL + 2] = a;
   v[INPUT_SENSOR_SNAP_REST]  = v[INPUT_SENSOR_SNAP_REST  + 1] = v[INPUT_SENSOR_SNAP_REST  + 2] = r;
   input_sensor_snap_commit(&snap);
}

/* publication n: every float n, so a mixed read shows */
static void writer(void *data)
{
   unsigned n;
   (void)data;
   for (n = 1; n <= PUBLICATIONS; n++)
      publish((float)n, (float)n, (float)n);
   retro_atomic_store_release_int(&done, 1);
}

int main(void)
{
   sthread_t *t;
   const float *v;
   float last     = 0.0f;
   unsigned reads = 0, mixed = 0, backwards = 0, written = 0, i;

   /* zeroed: noughts, and no slot shared */
   v = input_sensor_snap_borrow(&snap);
   for (i = 0; i < 9 && v[i] == 0.0f; i++);
   CHECK(i == 9, "the zeroed snapshot is not noughts");
   CHECK(v != input_sensor_snap_lend(&snap),
         "the reader's slot is the writer's");

   /* one publication reads back whole, and again with nothing new */
   publish(1.0f, 2.0f, 3.0f);
   for (i = 0; i < 2; i++)
   {
      v = input_sensor_snap_borrow(&snap);
      CHECK(   v[INPUT_SENSOR_SNAP_GYRO]      == 1.0f
            && v[INPUT_SENSOR_SNAP_ACCEL + 1] == 2.0f
            && v[INPUT_SENSOR_SNAP_REST  + 2] == 3.0f,
            "a publication did not read back whole");
   }

   /* a borrowed slot is the reader's until its next borrow, whatever
    * the writer publishes meanwhile */
   publish(4.0f, 4.0f, 4.0f);
   v = input_sensor_snap_borrow(&snap);
   for (i = 0; i < 8; i++)
      publish(5.0f + i, 5.0f + i, 5.0f + i);
   for (i = 0; i < 9 && v[i] == 4.0f; i++);
   CHECK(i == 9, "the writer wrote into a borrowed slot");
   v = input_sensor_snap_borrow(&snap);
   CHECK(v[0] == 12.0f && v[8] == 12.0f, "the newest was not borrowed");

   /* within a frame every borrow is the frame's first, whatever is
    * published meanwhile; the next frame takes the newest */
   {
      const float *f;
      publish(20.0f, 20.0f, 20.0f);
      f = input_sensor_snap_borrow_frame(&snap, 0);
      publish(21.0f, 21.0f, 21.0f);
      CHECK(f == input_sensor_snap_borrow_frame(&snap, 0) && f[0] == 20.0f,
            "a second borrow in frame 0 moved on");
      for (i = 0; i < 4; i++)
         publish(22.0f + i, 22.0f + i, 22.0f + i);
      for (i = 0; i < 9 && f[i] == 20.0f; i++);
      CHECK(i == 9, "the writer wrote into the frame's slot");
      f = input_sensor_snap_borrow_frame(&snap, 1);
      CHECK(f[0] == 25.0f && f[8] == 25.0f,
            "the next frame did not take the newest");
   }

   /* a writer publishing as fast as it can, a reader reading where it
    * lies; from a publication of noughts */
   publish(0.0f, 0.0f, 0.0f);
   t = sthread_create(writer, NULL);
   CHECK(t != NULL, "no thread");
   if (!t)
      return 1;
   while (!retro_atomic_load_acquire_int(&done))
   {
      unsigned k;
      float first;
      v     = input_sensor_snap_borrow(&snap);
      first = v[0];
      reads++;
      for (k = 1; k < 9; k++)
         if (v[k] != first)
            mixed++;
      if (first < last)
         backwards++;
      last = first;
      /* still as borrowed, the writer having had time to move on */
      for (k = 0; k < 9; k++)
         if (v[k] != first)
            written++;
   }
   sthread_join(t);
   v = input_sensor_snap_borrow(&snap);
   CHECK(!mixed, "a read mixed two publications");
   CHECK(!backwards, "a read went back to an older publication");
   CHECK(!written, "the writer wrote into a borrowed slot");
   CHECK(   v[INPUT_SENSOR_SNAP_GYRO] == (float)PUBLICATIONS
         && v[INPUT_SENSOR_SNAP_REST + 2] == (float)PUBLICATIONS,
         "the newest was not read once the writer stopped");
   CHECK(snap.published == PUBLICATIONS + 17, "publications not counted");
   printf("%u reads during %u publications\n", reads, PUBLICATIONS);
   puts(failures ? "FAIL sensor_snap_test" : "PASS sensor_snap_test");
   return failures ? 1 : 0;
}
