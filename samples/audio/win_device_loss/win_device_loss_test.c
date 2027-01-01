/* What ASIO, WaveOut, WaveIn and WDM-KS make of a device that is gone,
 * the shipping text of each on fake Windows calls:
 *
 * - ASIO: a driver that stops calling back is lost, one that is paused
 *   or whose main thread was busy is not; the instance is released and
 *   the next init opens a new one. A parked instance that will not
 *   start or make its buffers again is not parked for ever, and one
 *   that is not the driver asked for is not played through.
 * - WaveOut, WaveIn: a device that keeps every block is lost after two
 *   seconds, and not while it is stopped.
 * - WDM-KS: a wait nothing answers asks the driver whether the device
 *   is there. */
#include <stdarg.h>
#include <stdio.h>
#include <windows.h>
#include <mmsystem.h>
#include <boolean.h>
#include <retro_atomic.h>
#include <features/features_cpu.h>
#include "configuration.h"
#include "audio/audio_driver.h"

static unsigned failures;
#define CHECK(c) do { if (!(c)) { \
   printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }
void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }

static audio_driver_state_t audio_state;
audio_driver_state_t *audio_state_get_ptr(void) { return &audio_state; }
static settings_t settings;
settings_t *config_get_ptr(void) { return &settings; }
uint32_t audio_driver_requested_layout(void) { return AUDIO_LAYOUT_STEREO; }
unsigned audio_layout_channels(uint32_t layout) { (void)layout; return 2; }
bool audio_layout_supported(uint32_t layout) { return layout == AUDIO_LAYOUT_STEREO; }
void audio_driver_set_device_latency(size_t frames) { (void)frames; }

/* ---- ASIO: two drivers, one device each ---- */

LONG RegOpenKeyExA(HKEY key, const char *name, DWORD opt, DWORD sam, HKEY *out)
{
   (void)opt; (void)sam;
   *out = key == HKEY_LOCAL_MACHINE ? (HKEY)2 : (HKEY)(uintptr_t)name[0];
   return 0;
}
LONG RegEnumKeyExA(HKEY key, DWORD i, char *name, DWORD *len,
      void *a, void *b, void *c, void *d)
{
   (void)key; (void)len; (void)a; (void)b; (void)c; (void)d;
   if (i > 1)
      return 1;
   strcpy(name, i ? "Beta" : "Alpha");
   return 0;
}
LONG RegQueryValueExA(HKEY key, const char *name, void *a, void *b, LPBYTE out, DWORD *len)
{
   (void)name; (void)a; (void)b; (void)len;
   out[0] = (unsigned char)(uintptr_t)key;
   out[1] = 0;
   return 0;
}
int MultiByteToWideChar(UINT cp, DWORD flags, const char *s, int n, wchar_t *out, int size)
{
   (void)cp; (void)flags; (void)n; (void)size;
   out[0] = s[0];
   out[1] = 0;
   return 2;
}
HRESULT CLSIDFromString(const wchar_t *s, CLSID *out)
{
   memset(out, 0, sizeof(*out));
   out->Data1 = s[0];
   return 0;
}

#include "asio_driver.inc"

typedef struct { void **vtbl; char which; bool gone; bool buffers; } fake_asio_t;
static unsigned  created, alive_instances;
static bool      unplugged;      /* no driver opens; one that was open is dead */
static bool      refuse_buffers; /* what the running instance does on a rebuild */
static fake_asio_t *playing;
static ASIOCallbacks *callbacks;
static float     halves[2][2][256];

static ASIOBool a_init(void *t, void *h) { (void)t; (void)h; return !unplugged; }
static void a_str(void *t, char *s) { (void)t; strcpy(s, "fake"); }
static int32_t a_version(void *t) { (void)t; return 1; }
static ASIOError a_start(void *t)
{
   fake_asio_t *d = (fake_asio_t*)t;
   if (d->gone || unplugged || !d->buffers)
      return ASE_NotPresent;
   playing = d;
   return ASE_OK;
}
static ASIOError a_stop(void *t) { (void)t; playing = NULL; return ASE_OK; }
static ASIOError a_two(void *t, int32_t *a, int32_t *b) { (void)t; *a = 2; *b = 2; return ASE_OK; }
static ASIOError a_sizes(void *t, int32_t *a, int32_t *b, int32_t *c, int32_t *d)
{
   (void)t;
   *a = 64; *b = 256; *c = 256; *d = 64;
   return ASE_OK;
}
static ASIOError a_rate(void *t, ASIOSampleRate r) { (void)t; return r == 48000 ? ASE_OK : ASE_NoClock; }
static ASIOError a_get_rate(void *t, ASIOSampleRate *r) { (void)t; *r = 48000; return ASE_OK; }
static ASIOError a_channel(void *t, ASIOChannelInfo *i)
{
   (void)t;
   i->type = ASIOSTFloat32LSB;
   strcpy(i->name, "out");
   return ASE_OK;
}
static ASIOError a_create(void *t, ASIOBufferInfo *info, int32_t n, int32_t size, ASIOCallbacks *cb)
{
   fake_asio_t *d = (fake_asio_t*)t;
   int32_t c;
   (void)size;
   if (d->gone || refuse_buffers)
      return ASE_NotPresent;
   for (c = 0; c < n; c++)
   {
      info[c].buffers[0] = halves[c][0];
      info[c].buffers[1] = halves[c][1];
   }
   callbacks  = cb;
   d->buffers = true;
   return ASE_OK;
}
static ASIOError a_dispose(void *t) { ((fake_asio_t*)t)->buffers = false; return ASE_OK; }
static ASIOError a_no(void *t) { (void)t; return ASE_NotPresent; }
static ASIOError a_release(void *t)
{
   CHECK(t != playing);
   alive_instances--;
   free(t);
   return 0;
}

HRESULT fake_create_instance(const CLSID *clsid, void **out)
{
   static void *vtbl[] = {
      NULL, NULL, (void*)a_release, (void*)a_init, (void*)a_str,
      (void*)a_version, (void*)a_str, (void*)a_start, (void*)a_stop,
      (void*)a_two, (void*)a_two, (void*)a_sizes, (void*)a_rate,
      (void*)a_get_rate, (void*)a_rate, NULL, NULL, NULL,
      (void*)a_channel, (void*)a_create, (void*)a_dispose, (void*)a_no,
      NULL, (void*)a_no };
   fake_asio_t *d = (fake_asio_t*)calloc(1, sizeof(*d));
   d->vtbl        = vtbl;
   d->which       = (char)clsid->Data1;
   refuse_buffers = false;   /* a new instance is a new start */
   created++;
   alive_instances++;
   *out = d;
   return 0;
}

static bool asio_polls_lost(void *ad, unsigned polls, bool calling)
{
   while (polls--)
   {
      if (calling && playing)
         callbacks->bufferSwitch(polls & 1, ASIOTrue);
      if (audio_asio.lost(ad))
         return true;
   }
   return false;
}

static void asio_case(void)
{
   unsigned rate = 0;
   void *ad;
   strcpy(settings.arrays.audio_driver, "asio");

   ad = audio_asio.init("Alpha", 48000, 64, &rate);
   CHECK(ad && playing && playing->which == 'A' && created == 1);
   if (!ad)
      return;
   CHECK(!asio_polls_lost(ad, 40, true));
   /* a busy main thread, then stopped, then playing on */
   CHECK(!asio_polls_lost(ad, 5, false));
   CHECK(!asio_polls_lost(ad, 1, true));
   audio_asio.stop(ad);
   CHECK(!asio_polls_lost(ad, 40, false));
   audio_asio.start(ad, false);
   CHECK(!asio_polls_lost(ad, 40, true));

   /* the rate it has already asks for nothing, another does */
   callbacks->sampleRateDidChange(48000);
   CHECK(!retro_atomic_load_acquire_int(&audio_state.reinit_request));
   callbacks->sampleRateDidChange(44100);
   CHECK(retro_atomic_load_acquire_int(&audio_state.reinit_request));
   retro_atomic_store_release_int(&audio_state.reinit_request, 0);

   /* a core swap keeps the instance */
   audio_asio.free(ad);
   ad = audio_asio.init("Alpha", 48000, 64, &rate);
   CHECK(ad && created == 1);

   /* unplugged: nothing calls back, tries fail, then it is there again */
   playing->gone = unplugged = true;
   CHECK(asio_polls_lost(ad, 10, false));
   audio_asio.free(ad);
   CHECK(!alive_instances);
   CHECK(!audio_asio.init("Alpha", 48000, 64, &rate));
   CHECK(!audio_asio.init("Alpha", 48000, 64, &rate));
   CHECK(!alive_instances);
   unplugged = false;
   ad = audio_asio.init("Alpha", 48000, 64, &rate);
   CHECK(ad && playing && !asio_polls_lost(ad, 40, true));

   /* a reset the parked instance cannot follow */
   created = 0;
   callbacks->asioMessage(kAsioResetRequest, 0, NULL, NULL);
   audio_asio.free(ad);
   refuse_buffers = true;
   ad = audio_asio.init("Alpha", 48000, 64, &rate);
   CHECK(ad && created == 1 && alive_instances == 1);

   /* gone while parked */
   if (ad)
   {
      playing->gone = true;
      audio_asio.free(ad);
      ad = audio_asio.init("alpha", 48000, 64, &rate);
      CHECK(ad && created == 2 && alive_instances == 1);
   }

   /* the other driver */
   if (ad)
      audio_asio.free(ad);
   ad = audio_asio.init("Beta", 48000, 64, &rate);
   CHECK(ad && playing && playing->which == 'B' && alive_instances == 1);
   if (ad)
      audio_asio.free(ad);
   strcpy(settings.arrays.audio_driver, "wasapi");
   ad = audio_asio.init("Beta", 48000, 64, &rate);
   if (ad)
      audio_asio.free(ad);
   CHECK(!alive_instances);
}

/* ---- WaveOut and WaveIn, on the test's clock ---- */

static retro_time_t now_usec = 1000000;
static bool wave_dead;
static WAVEHDR *with_device[16];
static unsigned n_with_device;

HANDLE CreateEvent(void *sec, BOOL manual, BOOL set, const char *name)
{ (void)sec; (void)manual; (void)set; (void)name; return (HANDLE)1; }
static DWORD wait_result;
/* A wait is the time the device takes over one block */
DWORD WaitForSingleObject(HANDLE h, DWORD ms)
{
   unsigned i;
   (void)h;
   now_usec += (retro_time_t)ms * 1000;
   if (!wave_dead && n_with_device)
   {
      with_device[0]->dwBytesRecorded = with_device[0]->dwBufferLength;
      with_device[0]->dwFlags        |= WHDR_DONE;
      n_with_device--;
      for (i = 0; i < n_with_device; i++)
         with_device[i] = with_device[i + 1];
   }
   return wait_result;
}
UINT waveOutWrite(HWAVEOUT h, WAVEHDR *hdr, UINT n)
{ (void)h; (void)n; with_device[n_with_device++] = hdr; return 0; }
UINT waveInAddBuffer(HWAVEIN h, WAVEHDR *hdr, UINT n)
{ hdr->dwFlags &= ~WHDR_DONE; return waveOutWrite(h, hdr, n); }

static retro_time_t test_time(void) { return now_usec; }
#define cpu_features_get_time_usec test_time
#define HAVE_MICROPHONE
#include "audio/microphone_driver.h"
extern microphone_driver_t microphone_wavein;
#include "../../../audio/drivers/waveout.c"

static void waveout_case(void)
{
   static char block[4096];
   unsigned rate = 0, i;
   void *wo = audio_waveout.init(NULL, 48000, 64, &rate);
   CHECK(wo != NULL);
   for (i = 0; i < 200; i++)
      CHECK(audio_waveout.write(wo, block, sizeof(block)) == sizeof(block));
   CHECK(!audio_waveout.lost(wo));
   /* stopped for a while, its blocks still with the device */
   audio_waveout.stop(wo);
   audio_waveout.write_avail(wo);
   now_usec += 10000000;
   audio_waveout.write_avail(wo);
   audio_waveout.start(wo, false);
   audio_waveout.write_avail(wo);
   now_usec += 1000000;
   audio_waveout.write_avail(wo);
   CHECK(!audio_waveout.lost(wo));
   for (i = 0; i < 20; i++)
      audio_waveout.write(wo, block, sizeof(block));
   CHECK(!audio_waveout.lost(wo));
   /* it takes blocks and gives none back */
   wave_dead = true;
   for (i = 0; i < 20 && !audio_waveout.lost(wo); i++)
      audio_waveout.write(wo, block, sizeof(block));
   CHECK(audio_waveout.lost(wo) && i >= 4 && i <= 8);
   CHECK(audio_waveout.write(wo, block, sizeof(block)) == -1);
   audio_waveout.free(wo);
   wave_dead     = false;
   n_with_device = 0;
}

static void wavein_case(void)
{
   const microphone_driver_t *d = &microphone_wavein;
   static char got[1024];
   unsigned rate = 0, i;
   void *ctx = d->init();
   void *m   = d->open_mic(ctx, NULL, 48000, 64, &rate);
   CHECK(m && d->start_mic(ctx, m));
   if (!m)
      return;
   for (i = 0; i < 1000; i++)
   {
      d->wait_readable(ctx, m, 1);
      d->read(ctx, m, got, sizeof(got));
   }
   CHECK(d->mic_alive(ctx, m));
   /* off for a while, then on */
   d->wait_readable(ctx, m, 1);
   d->stop_mic(ctx, m);
   now_usec += 10000000;
   d->start_mic(ctx, m);
   d->wait_readable(ctx, m, 1);
   CHECK(d->mic_alive(ctx, m));
   wave_dead = true;
   for (i = 0; i < 1000 && d->mic_alive(ctx, m); i++)
   {
      d->wait_readable(ctx, m, 1);
      d->read(ctx, m, got, sizeof(got));
   }
   CHECK(!d->mic_alive(ctx, m) && i > 150 && i < 250);
   d->close_mic(ctx, m);
   wave_dead     = false;
   n_with_device = 0;
}

/* ---- WDM-KS ---- */

typedef struct { GUID Set; ULONG Id, Flags; } ra_ksproperty_t;
typedef struct { uint64_t PlayOffset, WriteOffset; } ra_ksaudio_position_t;
static const GUID ra_ks_propsetid_audio;
#define RA_KSPROPERTY_AUDIO_POSITION 0
#define RA_KSPROPERTY_TYPE_GET       0
#define RA_IOCTL_KS_PROPERTY         0
static DWORD ks_error;
static unsigned ks_asked;
DWORD GetLastError(void) { return ks_error; }
BOOL DeviceIoControl(HANDLE h, DWORD code, void *in, DWORD in_size,
      void *out, DWORD out_size, DWORD *returned, void *ov)
{
   (void)h; (void)code; (void)in; (void)in_size; (void)ov;
   ks_asked++;
   memset(out, 0, out_size);
   *returned = out_size;
   return !ks_error;
}
#include "wdmks_driver.inc"

static void wdmks_case(void)
{
   static const DWORD gone[] = { ERROR_DEVICE_NOT_CONNECTED, 433, 1617 };
   retro_atomic_int_t dead;
   unsigned i;
   retro_atomic_int_init(&dead, 0);
   ks_error    = 1617;
   wait_result = WAIT_OBJECT_0;
   wdmks_rt_event_wait(NULL, NULL, 10, &dead);
   CHECK(!ks_asked && !retro_atomic_load_acquire_int(&dead));
   wait_result = WAIT_TIMEOUT;
   ks_error    = 0;
   wdmks_rt_event_wait(NULL, NULL, 10, &dead);
   ks_error    = 170; /* busy */
   wdmks_rt_event_wait(NULL, NULL, 10, &dead);
   CHECK(ks_asked == 2 && !retro_atomic_load_acquire_int(&dead));
   for (i = 0; i < 3; i++)
   {
      retro_atomic_store_release_int(&dead, 0);
      ks_error = gone[i];
      wdmks_rt_event_wait(NULL, NULL, 10, &dead);
      CHECK(retro_atomic_load_acquire_int(&dead));
   }
   ks_asked = 0;
   wdmks_rt_event_wait(NULL, NULL, 10, &dead);
   CHECK(!ks_asked);
}

int main(void)
{
   asio_case();
   waveout_case();
   wavein_case();
   wdmks_case();
   puts(failures ? "FAIL win_device_loss_test" : "PASS win_device_loss_test");
   return failures ? 1 : 0;
}
