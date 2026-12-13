/* libretro_d3d11.h version 2's turns on the immediate context, as
 * gfx/common/d3d11_turns.h takes them: a core thread locks and unlocks
 * as fast as it can, the way a core does around each piece of work,
 * while a frontend thread asks for the context again and again.
 *
 * Held to: every time the frontend asks, it gets in within a few of the
 * core's turns, and the core never spins for it.
 *
 * And, first, without timing: with the lock held, a frontend that asks
 * and then a core that asks both park on the eventcount rather than
 * spin, and get in in the order they asked; and one thread that holds
 * the lock as the core, takes it again as the frontend and gives that
 * level up around a wait, as the frame does with no wrapper in front,
 * neither deadlocks nor lets the lock go before its outermost leave.
 *
 * D3D11_TURNS_TEST_UNFAIR runs the timed part against a plain critical
 * section, the lock a core that unlocks and locks again at once usually
 * gets back over a waiting frontend, and the test must fail.
 *
 * Only an ask made while the core is running on another CPU tells the
 * two apart: on a host that has the core off the CPU just then, either
 * lock lets the frontend straight in. So an ask is counted only when
 * the core was seen taking turns just before it, and a run with too
 * few of those says so (exit 2) rather than passing.
 *
 * Windows only; under Wine elsewhere. */
#include <stdio.h>
#include "../../../gfx/common/d3d11_turns.h"

#define ASKS        200
#define MOST_TURNS  4
/* asks made beside a running core, fewer of which tell nothing */
#define MIN_COUNTED 50

#ifdef D3D11_TURNS_TEST_UNFAIR
static CRITICAL_SECTION   turns;
#define TURNS_INIT()  InitializeCriticalSection(&turns)
#define TURNS_FREE()  DeleteCriticalSection(&turns)
#define TURNS_ENTER() EnterCriticalSection(&turns)
#define TURNS_LEAVE() LeaveCriticalSection(&turns)
#else
static d3d11_turns_t      turns;
#define TURNS_INIT()  d3d11_turns_init(&turns)
#define TURNS_FREE()  d3d11_turns_deinit(&turns)
#define TURNS_ENTER() d3d11_turns_enter(&turns)
#define TURNS_LEAVE() d3d11_turns_leave(&turns)
#endif
static retro_atomic_int_t core_turns, quit;

#ifndef D3D11_TURNS_TEST_UNFAIR
static d3d11_turns_t      st;
static retro_atomic_int_t st_order, st_first_at, st_second_at, st_nested_ok;

static DWORD WINAPI st_first(void *arg)
{
   (void)arg;
   d3d11_turns_enter(&st);
   retro_atomic_store_release_int(&st_first_at,
         retro_atomic_fetch_add_int(&st_order, 1) + 1);
   d3d11_turns_leave(&st);
   return 0;
}

static DWORD WINAPI st_second(void *arg)
{
   (void)arg;
   d3d11_turns_enter(&st);
   retro_atomic_store_release_int(&st_second_at,
         retro_atomic_fetch_add_int(&st_order, 1) + 1);
   d3d11_turns_leave(&st);
   return 0;
}

static bool st_join(HANDLE h)
{
   bool ok = WaitForSingleObject(h, 5000) == WAIT_OBJECT_0;
   CloseHandle(h);
   return ok;
}

/* Tickets handed out beyond the one being served */
static int st_queued(void)
{
   return retro_atomic_load_seq_cst_int(&st.next)
        - retro_atomic_load_seq_cst_int(&st.serving);
}

static bool st_wait_queued(int n)
{
   DWORD began = GetTickCount();
   while (st_queued() < n)
   {
      if (GetTickCount() - began > 5000)
         return false;
      Sleep(1);
   }
   return true;
}

/* This thread holds the lock as a third party while a frontend and then
 * a core ask for it. */
static bool order_check(void)
{
   HANDLE first = NULL, second = NULL;
   int    parked;
   bool   ok;

   if (!d3d11_turns_init(&st))
   {
      puts("FAIL: no eventcount");
      return false;
   }
   retro_atomic_int_init(&st_order, 0);
   retro_atomic_int_init(&st_first_at, 0);
   retro_atomic_int_init(&st_second_at, 0);

   d3d11_turns_enter(&st);
   ok = (first = CreateThread(NULL, 0, st_first, NULL, 0, NULL)) != NULL
      && st_wait_queued(2)
      && (second = CreateThread(NULL, 0, st_second, NULL, 0, NULL)) != NULL
      && st_wait_queued(3);
   Sleep(100);
   parked = retro_atomic_load_seq_cst_int(&st.turn.waiters);
   d3d11_turns_leave(&st);
   if (first)
      ok = st_join(first) && ok;
   if (second)
      ok = st_join(second) && ok;
   d3d11_turns_deinit(&st);

   printf("order: %d of 2 waiters parked, the first to ask in %s\n",
         parked, retro_atomic_load_acquire_int(&st_first_at)
         < retro_atomic_load_acquire_int(&st_second_at)
         ? "first" : "second");
   if (!ok || parked != 2
         || retro_atomic_load_acquire_int(&st_first_at)
         >= retro_atomic_load_acquire_int(&st_second_at))
   {
      puts("FAIL");
      return false;
   }
   return true;
}

/* The core's lock, the frame inside it on the same thread, the frame
 * giving its level up around a wait and taking it back: the lock must
 * still be held after each inner leave, and free after the last. */
static DWORD WINAPI st_nested(void *arg)
{
   bool held = true;
   (void)arg;
   d3d11_turns_enter(&st);   /* the core's lock_context */
   d3d11_turns_enter(&st);   /* the frame */
   d3d11_turns_leave(&st);   /* yield around a wait */
   held = held && retro_atomic_load_seq_cst_int(&st.serving) == 0;
   d3d11_turns_enter(&st);
   d3d11_turns_leave(&st);   /* the frame is done */
   held = held && retro_atomic_load_seq_cst_int(&st.serving) == 0;
   d3d11_turns_leave(&st);   /* the core's unlock_context */
   retro_atomic_store_release_int(&st_nested_ok, held
         && retro_atomic_load_seq_cst_int(&st.serving) == 1);
   return 0;
}

static bool nested_check(void)
{
   HANDLE h;
   bool   ok;
   if (!d3d11_turns_init(&st))
   {
      puts("FAIL: no eventcount");
      return false;
   }
   retro_atomic_int_init(&st_nested_ok, 0);
   ok = (h = CreateThread(NULL, 0, st_nested, NULL, 0, NULL)) != NULL
      && st_join(h);
   /* and another thread gets straight in after it */
   if (ok)
   {
      d3d11_turns_enter(&st);
      d3d11_turns_leave(&st);
   }
   d3d11_turns_deinit(&st);
   ok = ok && retro_atomic_load_acquire_int(&st_nested_ok);
   printf("nested on one thread: %s\n", ok ? "held to the last leave"
         : "deadlocked or let go early");
   if (!ok)
      puts("FAIL");
   return ok;
}
#endif

static DWORD WINAPI core_thread(void *arg)
{
   (void)arg;
   while (!retro_atomic_load_acquire_int(&quit))
   {
      volatile unsigned i;
      TURNS_ENTER();
      /* nested, as a core's helpers lock again */
      TURNS_ENTER();
      for (i = 0; i < 200; i++) { }
      TURNS_LEAVE();
      TURNS_LEAVE();
      retro_atomic_fetch_add_int(&core_turns, 1);
   }
   return 0;
}

int main(void)
{
   HANDLE thread;
   unsigned ask, worst = 0, over = 0, counted = 0;
#ifndef D3D11_TURNS_TEST_UNFAIR
   if (!order_check() || !nested_check())
      return 1;
#endif
   TURNS_INIT();
   retro_atomic_int_init(&core_turns, 0);
   retro_atomic_int_init(&quit, 0);
   if (!(thread = CreateThread(NULL, 0, core_thread, NULL, 0, NULL)))
   {
      puts("FAIL: no thread");
      return 1;
   }
   while (retro_atomic_load_acquire_int(&core_turns) < 1000)
      Sleep(0);
   for (ask = 0; ask < ASKS; ask++)
   {
      int before;
      unsigned took = 0, tries;
      bool running = false;
      /* An ask that finds the core far ahead is asked again: the frontend
       * thread taken off its CPU between reading the count and asking
       * lets the core run on, which a fair lock cannot prevent, but not
       * twice running. An unfair lock leaves it far behind on the second
       * ask too. */
      for (tries = 0; tries < 2; tries++)
      {
         /* The core taking turns right now, beside this thread: watched
          * without sleeping, for at most 20 ms */
         {
            DWORD began = GetTickCount();
            int seen    = retro_atomic_load_acquire_int(&core_turns);
            running     = false;
            while (GetTickCount() - began < 20)
               if (retro_atomic_load_acquire_int(&core_turns) >= seen + 2)
               {
                  running = true;
                  break;
               }
         }
         before = retro_atomic_load_acquire_int(&core_turns);
         TURNS_ENTER();
         took = (unsigned)(retro_atomic_load_acquire_int(&core_turns) - before);
         TURNS_LEAVE();
         if (!running || took <= MOST_TURNS)
            break;
      }
      if (running)
      {
         counted++;
         if (took > worst)
            worst = took;
         if (took > MOST_TURNS)
            over++;
      }
      /* let the core run between asks */
      before = retro_atomic_load_acquire_int(&core_turns);
      while (retro_atomic_load_acquire_int(&core_turns) < before + 8)
         Sleep(0);
   }
   retro_atomic_store_release_int(&quit, 1);
   WaitForSingleObject(thread, INFINITE);
   CloseHandle(thread);
   TURNS_FREE();
   printf("frontend asked %u times, %u beside a running core: at most %u "
         "core turns ahead of it, %u times more than %u\n",
         ASKS, counted, worst, over, MOST_TURNS);
   if (over)
   {
      puts("FAIL");
      return 1;
   }
   if (counted < MIN_COUNTED)
   {
      puts("INCONCLUSIVE: the core was rarely running beside the frontend");
      return 2;
   }
   puts("PASS: d3d11 turns");
   return 0;
}
