/* slock_test - rthreads' mutex as its callers use it.
 *
 *   exclusion   more threads than cores lock, check that nobody else is
 *               inside, bump a plain counter and unlock; the count must
 *               come out exact
 *   try_lock    refused while another thread holds the lock, granted
 *               once it is let go
 *   handoff     two threads pass a turn back and forth through scond
 *               under the lock, so every wait lets the lock go and takes
 *               it back
 *   timeout     a wait nobody signals ends false with the lock held
 *   stale       a wait signalled before its bound leaves nothing behind
 *               that ends the thread's next one, once that bound passes
 *
 * On Windows the lock is rthreads' own and parks the way scond does;
 * run.sh runs this under Wine on each sleep tier (RTHREADS_SCOND) with
 * and without the spin before parking (RTHREADS_SCOND_SPIN=none). A
 * lost wake hangs, which the runner's timeout turns into a failure. */
#include <stdio.h>
#include <stdlib.h>
#if defined(__linux__)
#include <time.h>
#endif

#include <boolean.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#define THREADS 8
#define ROUNDS  100000
#define TURNS   20000

static slock_t           *lock;
static scond_t           *cond;
static retro_atomic_int_t inside, overlaps;
static unsigned           counter;
static unsigned           turn;
static bool               held_flag;

static void exclusion_thread(void *arg)
{
   unsigned i;
   (void)arg;
   for (i = 0; i < ROUNDS; i++)
   {
      slock_lock(lock);
      if (retro_atomic_fetch_add_int(&inside, 1) != 0)
         retro_atomic_fetch_add_int(&overlaps, 1);
      counter++;
      retro_atomic_fetch_add_int(&inside, -1);
      slock_unlock(lock);
   }
}

static bool exclusion(void)
{
   sthread_t *t[THREADS];
   unsigned   i, n = 0;
   counter = 0;
   retro_atomic_int_init(&inside, 0);
   retro_atomic_int_init(&overlaps, 0);
   for (i = 0; i < THREADS; i++)
      if ((t[i] = sthread_create(exclusion_thread, NULL)))
         n++;
   for (i = 0; i < THREADS; i++)
      if (t[i])
         sthread_join(t[i]);
   printf("exclusion: %u threads, count %u of %u, %d overlaps\n",
         n, counter, n * ROUNDS, retro_atomic_load_acquire_int(&overlaps));
   return n == THREADS && counter == n * ROUNDS
      && !retro_atomic_load_acquire_int(&overlaps);
}

static retro_atomic_int_t holder_state; /* 1 holding, 2 let go */

static void holder_thread(void *arg)
{
   (void)arg;
   slock_lock(lock);
   retro_atomic_store_release_int(&holder_state, 1);
   while (retro_atomic_load_acquire_int(&holder_state) != 2)
      sthread_yield();
   slock_unlock(lock);
   retro_atomic_store_release_int(&holder_state, 3);
}

static bool try_lock(void)
{
   sthread_t *t;
   bool refused, granted;
   retro_atomic_int_init(&holder_state, 0);
   if (!(t = sthread_create(holder_thread, NULL)))
      return false;
   while (retro_atomic_load_acquire_int(&holder_state) != 1)
      sthread_yield();
   refused = !slock_try_lock(lock);
   retro_atomic_store_release_int(&holder_state, 2);
   while (retro_atomic_load_acquire_int(&holder_state) != 3)
      sthread_yield();
   granted = slock_try_lock(lock);
   if (granted)
      slock_unlock(lock);
   sthread_join(t);
   printf("try_lock: %s while held, %s once free\n",
         refused ? "refused" : "GRANTED", granted ? "granted" : "REFUSED");
   return refused && granted;
}

static void handoff_thread(void *arg)
{
   unsigned i, me = (unsigned)(size_t)arg;
   for (i = 0; i < TURNS; i++)
   {
      slock_lock(lock);
      while ((turn & 1) != me)
         scond_wait(cond, lock);
      turn++;
      scond_signal(cond);
      slock_unlock(lock);
   }
}

static bool handoff(void)
{
   sthread_t *a, *b;
   turn = 0;
   a = sthread_create(handoff_thread, (void*)(size_t)0);
   b = sthread_create(handoff_thread, (void*)(size_t)1);
   if (a)
      sthread_join(a);
   if (b)
      sthread_join(b);
   printf("handoff: %u of %u turns\n", turn, 2 * TURNS);
   return a && b && turn == 2 * TURNS;
}

static void probe_thread(void *arg)
{
   (void)arg;
   held_flag = !slock_try_lock(lock);
   if (!held_flag)
      slock_unlock(lock);
}

static bool timeout(void)
{
   sthread_t *t;
   bool signalled;
   slock_lock(lock);
   signalled = scond_wait_timeout(cond, lock, 2000);
   /* still held: another thread is refused */
   held_flag = false;
   if ((t = sthread_create(probe_thread, NULL)))
      sthread_join(t);
   slock_unlock(lock);
   printf("timeout: wait %s, lock %s after it\n",
         signalled ? "SIGNALLED" : "timed out",
         held_flag ? "held" : "NOT HELD");
   return t && !signalled && held_flag;
}

/* Sleeps for @us, on a condition variable of its own */
static void nap(int64_t us)
{
   slock_t *l = slock_new();
   scond_t *c = scond_new();
   if (l && c)
   {
      slock_lock(l);
      scond_wait_timeout(c, l, us);
      slock_unlock(l);
   }
   scond_free(c);
   slock_free(l);
}

static void nap_thread(void *unused)
{
   (void)unused;
   nap(60000);
}

static void stale_thread(void *unused)
{
   (void)unused;
   nap(5000);
   slock_lock(lock);
   turn = 1;
   scond_signal(cond);
   slock_unlock(lock);
}

/* Waits for the turn stale_thread() gives, for @us at most */
static bool stale_wait(int64_t us)
{
   sthread_t *t;
   bool ok;
   slock_lock(lock);
   turn = 0;
   t    = sthread_create(stale_thread, NULL);
   ok   = t != NULL;
   while (ok && !turn)
      ok = scond_wait_timeout(cond, lock, us);
   slock_unlock(lock);
   if (t)
      sthread_join(t);
   return ok;
}

static bool stale(void)
{
   int i;
   int early = 0;
   for (i = 0; i < 5; i++)
   {
      sthread_t *t;
      stale_wait(40000);
      /* past that bound, without a wait on this thread */
      if ((t = sthread_create(nap_thread, NULL)))
         sthread_join(t);
      if (!stale_wait(5000000))
         early++;
   }
   printf("stale: %d of %d waits ended by the one before\n", early, i);
   return !early;
}

#if defined(__linux__)
/* A bounded wait nobody ends lasts as long as asked. Build with
 * CC="gcc -m32 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64" for a struct
 * timespec that is not the kernel's. */
static bool bound(void)
{
   int i;
   long shortest = 1000000;
   for (i = 0; i < 4; i++)
   {
      struct timespec a, b;
      long us;
      slock_lock(lock);
      clock_gettime(CLOCK_MONOTONIC, &a);
      scond_wait_timeout(cond, lock, 40000);
      clock_gettime(CLOCK_MONOTONIC, &b);
      slock_unlock(lock);
      us = (long)(b.tv_sec - a.tv_sec) * 1000000L
         + (long)(b.tv_nsec - a.tv_nsec) / 1000;
      if (us < shortest)
         shortest = us;
   }
   printf("bound: a 40000 us wait took %ld us at least\n", shortest);
   return shortest >= 39000;
}
#endif

int main(void)
{
   bool ok;
   lock = slock_new();
   cond = scond_new();
   if (!lock || !cond)
   {
      puts("FAIL: no lock");
      return 1;
   }
   ok = exclusion();
   ok = try_lock()  && ok;
   ok = handoff()   && ok;
   ok = timeout()   && ok;
   ok = stale()     && ok;
#if defined(__linux__)
   ok = bound()     && ok;
#endif
   scond_free(cond);
   slock_free(lock);
   puts(ok ? "PASS: slock" : "FAIL");
   return ok ? 0 : 1;
}
