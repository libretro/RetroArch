/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (slock_runtime_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* slock_t through the shipping rthreads.c: exclusion under contention,
 * try_lock, a lock handed to a waiter of higher priority, scond waits
 * releasing and retaking the lock, and a timed wait at the end that
 * must time out - a wakeup left banked by a lock handoff would end it
 * early and report a signal nobody sent.
 *
 * Every critical section yields while it holds the lock, so on the
 * consoles, whose kernels never time-slice a priority level, the other
 * workers run and queue on it: the contended path is taken on every
 * iteration, not only when a preemption happens to land there. The workers count how
 * often they found it held, and a run where that never happened
 * fails rather than passing on the uncontended path alone. */

#include <stdio.h>
#include <stdlib.h>

#include <boolean.h>
#include <rthreads/rthreads.h>

#ifdef PSP
#include <pspmoduleinfo.h>
#include <pspthreadman.h>
PSP_MODULE_INFO("slock_runtime_test", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER);
#endif

#define WORKERS 4
#define ITERS   2000
#define ITEMS   500

static slock_t *lock;
static scond_t *cond;
static unsigned counter;
static int inside;
static int overlaps;
static int contended;   /* under lock: try_lock found it held */
static int failures;

/* producer/consumer state, under lock */
static int queued;
static int consumed;
static int produced_all;

/* priority handoff state, under lock */
static int handoff_value;
static int handoff_seen;

static void fail(const char *what)
{
   printf("FAIL %s\n", what);
   failures++;
}

static void worker(void *arg)
{
   unsigned i;
   (void)arg;
   for (i = 0; i < ITERS; i++)
   {
      if (!slock_try_lock(lock))
      {
         slock_lock(lock);
         contended++;
      }
      if (inside)
         overlaps++;
      inside = 1;
      counter++;
      sthread_yield();
      inside = 0;
      slock_unlock(lock);
      sthread_yield();
   }
}

static void high_prio_waiter(void *arg)
{
   (void)arg;
   slock_lock(lock);
   handoff_seen = handoff_value;
   slock_unlock(lock);
}

static void producer(void *arg)
{
   int i;
   (void)arg;
   for (i = 0; i < ITEMS; i++)
   {
      slock_lock(lock);
      queued++;
      scond_signal(cond);
      slock_unlock(lock);
      if (!(i & 7))
         sthread_yield();
   }
   slock_lock(lock);
   produced_all = 1;
   scond_broadcast(cond);
   slock_unlock(lock);
}

static void consumer(void *arg)
{
   (void)arg;
   slock_lock(lock);
   for (;;)
   {
      while (!queued && !produced_all)
         scond_wait(cond, lock);
      if (!queued)
         break;
      queued--;
      consumed++;
   }
   slock_unlock(lock);
}

static void test_try_lock(void)
{
   if (!slock_try_lock(lock))
      fail("try_lock on a free lock");
   else
   {
      if (slock_try_lock(lock))
         fail("try_lock on a held lock");
      slock_unlock(lock);
   }
   slock_lock(lock);
   slock_unlock(lock);
   if (!slock_try_lock(lock))
      fail("try_lock after lock/unlock");
   else
      slock_unlock(lock);
}

static void test_contention(void)
{
   sthread_t *t[WORKERS];
   int i;
   for (i = 0; i < WORKERS; i++)
      if (!(t[i] = sthread_create(worker, NULL)))
         fail("worker create");
   /* The main thread takes its turn as well, so the handoffs it
    * receives are under the timed wait that ends the run. */
   worker(NULL);
   for (i = 0; i < WORKERS; i++)
      if (t[i])
         sthread_join(t[i]);
   if (overlaps)
      fail("two holders inside the lock");
   /* Without it the waiting path was never taken, and nothing above
    * says anything about it. */
   if (!contended)
      fail("no worker ever found the lock held");
   if (counter != (unsigned)(WORKERS + 1) * ITERS)
   {
      printf("counter %u, expected %u\n", counter,
            (unsigned)(WORKERS + 1) * ITERS);
      fail("lost increments");
   }
}

static void test_priority_handoff(void)
{
   sthread_t *t;
   slock_lock(lock);
   /* On the consoles the new thread outranks this one, runs at once
    * and queues on the lock; the unlock below hands it over. */
   if (!(t = sthread_create_with_priority(high_prio_waiter, NULL, 100)))
   {
      slock_unlock(lock);
      fail("high-priority waiter create");
      return;
   }
   handoff_value = 42;
   slock_unlock(lock);
   sthread_join(t);
   if (handoff_seen != 42)
      fail("waiter did not see the holder's writes");
}

static void test_cond(void)
{
   sthread_t *c[2], *p;
   int i;
   for (i = 0; i < 2; i++)
      if (!(c[i] = sthread_create(consumer, NULL)))
         fail("consumer create");
   if (!(p = sthread_create(producer, NULL)))
      fail("producer create");
   else
      sthread_join(p);
   for (i = 0; i < 2; i++)
      if (c[i])
         sthread_join(c[i]);
   if (consumed != ITEMS || queued)
   {
      printf("consumed %d queued %d, expected %d 0\n",
            consumed, queued, ITEMS);
      fail("items lost or duplicated");
   }
}

static void test_timeout(const char *when)
{
   bool woken;
   slock_lock(lock);
   woken = scond_wait_timeout(cond, lock, 20000);
   slock_unlock(lock);
   if (woken)
   {
      printf("timed wait %s reported a signal\n", when);
      fail("stray wakeup");
   }
}

int main(void)
{
   if (!(lock = slock_new()) || !(cond = scond_new()))
   {
      printf("FAIL slock_new/scond_new\n");
      return 1;
   }

   test_try_lock();
   test_timeout("before contention");
   test_contention();
   test_priority_handoff();
   test_cond();
   test_try_lock();
   test_timeout("after contention");

   scond_free(cond);
   slock_free(lock);

   if (failures)
   {
      printf("slock_runtime_test: %d failure(s)\n", failures);
      return 1;
   }
   printf("slock_runtime_test: PASS\n");
   return 0;
}
