/* A frame's turn on the swap chain's latency object, by the drivers' own
 * dxgi_latency_wait(), cut from gfx/common/dxgi_common.c, against a
 * stand-in object: a wait that would last takes a queued present off the
 * display's queue, one that nothing will end times out. */
#include <stdio.h>
#include <stdlib.h>

typedef void *HANDLE;
typedef unsigned long DWORD;
#define TRUE 1
#define WAIT_OBJECT_0      0
#define WAIT_IO_COMPLETION 0xC0
#define WAIT_TIMEOUT       0x102
#define DXGI_LATENCY_UNUSED(owed) ((owed)--)
#define DXGI_LATENCY_OWED_MAX 16

static int turns;    /* the object's count */
static int queued;   /* presents not yet off the queue */
static int waits;    /* waits that lasted */
static int timeouts;
static int calls;    /* an APC runs on the first of them */

static void shown(void)
{
   if (queued)
   {
      queued--;
      turns++;
   }
}

static DWORD WaitForSingleObjectEx(HANDLE h, DWORD ms, int alertable)
{
   (void)h;
   if (calls && alertable)
   {
      calls--;
      return WAIT_IO_COMPLETION;
   }
   if (!turns && ms && queued)
   {
      waits++;
      shown();
   }
   if (!turns)
   {
      if (ms)
         timeouts++;
      return WAIT_TIMEOUT;
   }
   turns--;
   return WAIT_OBJECT_0;
}

#include "latency.inc"

static int fails;
static void check(int ok, const char *what)
{
   if (!ok)
      fails++;
   printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
}

static void begin(int max_latency)
{
   turns = max_latency;
   queued = waits = timeouts = calls = 0;
}

int main(void)
{
   HANDLE h = (HANDLE)&turns;
   int i, most, owed = 0;

   begin(1);
   for (i = 0, most = 0; i < 100; i++)
   {
      dxgi_latency_wait(h, &owed, 0);
      if (queued > most)
         most = queued;
      queued++;
   }
   check(!most && !owed && waits == 99, "in play the last frame is off the queue first");

   /* the queue is taken from every second frame: a GPU half as fast */
   for (i = 0, most = 0, waits = 0; i < 100; i++)
   {
      dxgi_latency_wait(h, &owed, 1);
      if (queued > most)
         most = queued;
      queued++;
   }
   check(most == 1 && !timeouts, "a fast-forward stays one frame ahead, no more");

   begin(1);
   owed = 0;
   for (i = 0; i < 100; i++)
   {
      dxgi_latency_wait(h, &owed, 1);
      queued++;
      shown();
   }
   check(!waits && !owed, "and never waits for a GPU that keeps up");

   begin(1);
   owed = 0;
   for (i = 0; i < 8; i++)
   {
      dxgi_latency_wait(h, &owed, DXGI_LATENCY_OWED_MAX);
      queued++;
   }
   check(!waits && owed == 7, "one that is not to wait at all only owes");
   dxgi_latency_wait(h, &owed, 0);
   check(!queued && !owed && !timeouts, "the first frame after takes all that is owed");

   begin(1);
   owed = 0;
   dxgi_latency_wait(h, &owed, 0);
   DXGI_LATENCY_UNUSED(owed);
   dxgi_latency_wait(h, &owed, 0);
   check(!timeouts && !owed, "a turn nothing was presented on is the next frame's");

   begin(1);
   owed = 0;
   for (i = 0; i < 40; i++)
   {
      dxgi_latency_wait(h, &owed, DXGI_LATENCY_OWED_MAX);
      /* the window takes no present */
   }
   dxgi_latency_wait(h, &owed, 0);
   check(timeouts == 1 && !owed, "turns that never come are waited for once");

   begin(1);
   owed  = 0;
   dxgi_latency_wait(h, &owed, 0);
   queued++;
   calls = 1;
   dxgi_latency_wait(h, &owed, 0);
   check(!queued && !owed, "a wait an APC cut short goes on");

   owed = 0;
   dxgi_latency_wait(NULL, &owed, 0);
   check(!owed, "without an object there is nothing to owe");
   return fails != 0;
}
