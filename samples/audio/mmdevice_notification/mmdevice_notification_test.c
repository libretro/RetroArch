/* The shipping device watcher's start and stop, on both thread backends:
 * what a start refused by the system leaves behind, and a stop that comes
 * before the thread has run at all, as a driver freed at once has it. */
#include <stdio.h>
#include <string.h>
#include <boolean.h>
#include <retro_atomic.h>

typedef unsigned long DWORD;
typedef struct
{
   void *thread;
   void *stop;
   retro_atomic_int_t *reinit_request;
} mmdevice_watch_t;

static unsigned starts, joins, events, failures;
static bool refuse_event, refuse_thread, stopping;
static int thread_token, event_token;
static mmdevice_watch_t *captured;

#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static void *fake_event(void)
{
   if (refuse_event)
      return NULL;
   events++;
   stopping = false;
   return &event_token;
}

static void fake_close(void *handle)
{
   if (handle == &event_token)
      events--;
}

static void *fake_thread(void *data)
{
   starts++;
   captured = (mmdevice_watch_t*)data;
   return refuse_thread ? NULL : &thread_token;
}

/* The thread first runs here: it leaves only if the stop is there to see */
static void fake_join(void *thread)
{
   joins++;
   CHECK(thread == &thread_token);
   CHECK(captured && captured->stop == &event_token && events == 1);
   CHECK(stopping);
}

#define CreateEvent(a,b,c,d) fake_event()
#define SetEvent(h)          (stopping = (h) == &event_token)
#define CloseHandle(h)       fake_close(h)
#ifdef HAVE_THREADS
#define sthread_create(entry, data) fake_thread(data)
#define sthread_join(t)             fake_join(t)
#else
#define CreateThread(a, s, entry, data, f, id) fake_thread(data)
#define WaitForSingleObject(h, ms)             fake_join(h)
#endif

#include "driver_start.inc"

int main(void)
{
   mmdevice_watch_t watch;
   retro_atomic_int_t request;
   memset(&watch, 0, sizeof(watch));
   retro_atomic_int_init(&request, 0);

   mmdevice_watch_stop(&watch);
   CHECK(!joins);

   refuse_event  = true;
   CHECK(!mmdevice_watch_start(&watch, &request));
   CHECK(!starts && !watch.thread);
   refuse_event  = false;

   refuse_thread = true;
   CHECK(!mmdevice_watch_start(&watch, &request));
   CHECK(starts == 1 && !watch.thread && !events);
   mmdevice_watch_stop(&watch);
   CHECK(!joins);
   refuse_thread = false;

   CHECK(mmdevice_watch_start(&watch, &request));
   CHECK(captured == &watch && watch.reinit_request == &request);
   CHECK(mmdevice_watch_start(&watch, &request));
   CHECK(starts == 2);
   mmdevice_watch_stop(&watch);
   CHECK(joins == 1 && !events && !watch.thread);
   mmdevice_watch_stop(&watch);
   CHECK(joins == 1);

   CHECK(mmdevice_watch_start(&watch, &request));
   mmdevice_watch_stop(&watch);
   CHECK(starts == 3 && joins == 2 && !events);

   puts(failures ? "FAIL mmdevice_notification_test" : "PASS mmdevice_notification_test");
   return failures ? 1 : 0;
}
