/* The shipping device watcher's start and stop, on both thread backends:
 * what a start refused by the system leaves behind, and a stop that comes
 * before the thread has run at all, as a driver freed at once has it.
 * And which notifications call for a new playback driver, which for the
 * microphone alone, and which for nothing. */
#include <stdio.h>
#include <string.h>
#include <boolean.h>
#include <retro_atomic.h>
#include "../../../audio/common/mmdevice_active.h"

typedef unsigned long DWORD;
typedef long HRESULT;
typedef const wchar_t *LPCWSTR;
typedef enum { eRender, eCapture } EDataFlow;
typedef enum { eConsole, eMultimedia, eCommunications } ERole;
typedef struct { int unused; } IMMNotificationClient;
typedef struct { IMMNotificationClient base; void *changed; } MyNotificationClient;
#define STDMETHODCALLTYPE
#define S_OK 0
#define HAVE_MICROPHONE
static struct { retro_atomic_int_t reopen_request; } mic_state;
#define microphone_state_get_ptr() (&mic_state)
static mmdevice_active_t mmdevice_active;
typedef struct
{
   void *thread;
   void *stop;
   retro_atomic_int_t *reinit_request;
} mmdevice_watch_t;

static unsigned starts, joins, events, failures;
static bool refuse_event, refuse_thread, stopping;
static int thread_token, event_token, changed_token;
static unsigned changes;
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
#define SetEvent(h)          ((h) == &changed_token ? (void)changes++ : (void)(stopping = true))
#define CloseHandle(h)       fake_close(h)
#ifdef HAVE_THREADS
#undef sthread_create
#define sthread_create(entry, data) fake_thread(data)
#define sthread_join(t)             fake_join(t)
#else
#define CreateThread(a, s, entry, data, f, id) fake_thread(data)
#define WaitForSingleObject(h, ms)             fake_join(h)
#endif

#include "driver_start.inc"

/* What a notification led to: 1 a new playback driver, 2 the microphone */
static int outcome(void)
{
   int out = (changes ? 1 : 0)
      | (retro_atomic_load_acquire_int(&mic_state.reopen_request) ? 2 : 0);
   changes = 0;
   retro_atomic_store_release_int(&mic_state.reopen_request, 0);
   return out;
}

static void notifications(void)
{
   MyNotificationClient client;
   IMMNotificationClient *c = &client.base;
   memset(&client, 0, sizeof(client));
   client.changed = &changed_token;
   mmdevice_active_set(&mmdevice_active, 0, L"speakers");
   mmdevice_active_set(&mmdevice_active, 1, L"mic");

   OnDefaultDeviceChanged(c, eRender, eConsole, L"headset");
   CHECK(outcome() == 1);
   OnDefaultDeviceChanged(c, eRender, eMultimedia, L"headset");
   OnDefaultDeviceChanged(c, eRender, eCommunications, L"headset");
   CHECK(!outcome());
   OnDefaultDeviceChanged(c, eCapture, eConsole, L"headset mic");
   CHECK(outcome() == 2);
   OnDefaultDeviceChanged(c, eCapture, eCommunications, L"headset mic");
   CHECK(!outcome());
   /* Opened again before the notification came */
   OnDefaultDeviceChanged(c, eRender, eConsole, L"speakers");
   OnDefaultDeviceChanged(c, eCapture, eConsole, L"mic");
   CHECK(!outcome());
   /* The last device went */
   OnDefaultDeviceChanged(c, eRender, eConsole, NULL);
   CHECK(outcome() == 1);

   OnDeviceStateChanged(c, L"speakers", 8);
   CHECK(outcome() == 1);
   OnDeviceStateChanged(c, L"mic", 8);
   OnDeviceStateChanged(c, L"webcam", 1);
   CHECK(!outcome());
   mmdevice_active_set(&mmdevice_active, 0, NULL);
   OnDeviceStateChanged(c, L"speakers", 8);
   CHECK(outcome() == 1);
   mmdevice_active_set(&mmdevice_active, 1, NULL);
}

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

   notifications();

   puts(failures ? "FAIL mmdevice_notification_test" : "PASS mmdevice_notification_test");
   return failures ? 1 : 0;
}
