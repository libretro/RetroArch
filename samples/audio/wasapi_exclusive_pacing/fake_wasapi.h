/* A stand-in for the Windows headers audio/drivers/wasapi.c includes,
 * for the pacing harness: the types, constants and COM vtable shapes
 * the driver uses, over a fake device that runs on a real-time clock
 * and counts every period nobody answered. The driver's text is
 * compiled unmodified except for its three include lines. */

#ifndef FAKE_WASAPI_H
#define FAKE_WASAPI_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <boolean.h>
#include <retro_atomic.h>

#ifdef _WIN32
/* MinGW: the SDK's own types and constants. The Win32 calls the fake
 * answers are renamed, so the driver's text and the fake bind to each
 * other while the libretro-common units linked beside them keep
 * kernel32's. */
#include <windows.h>
#include <mmreg.h>
typedef LONGLONG REFERENCE_TIME; /* audioclient.h's, which is not included */
#ifndef CLSCTX_ALL
#define CLSCTX_ALL 23 /* objbase.h's, absent under WIN32_LEAN_AND_MEAN */
#endif
#define CreateEventA        fake_CreateEventA
#define CloseHandle         fake_CloseHandle
#define SetEvent            fake_SetEvent
#define WaitForSingleObject fake_WaitForSingleObject
#define Sleep               fake_Sleep
#define CoTaskMemFree       fake_CoTaskMemFree
#define FormatMessageA      fake_FormatMessageA
#define GetLastError        fake_GetLastError
#define GetCurrentThread    fake_GetCurrentThread
#define SetThreadPriority   fake_SetThreadPriority
#define LoadLibraryA        fake_LoadLibraryA
#define GetProcAddress      fake_GetProcAddress
#define FreeLibrary         fake_FreeLibrary
#else
/* --- Windows scalar types ------------------------------------------ */
typedef int32_t  HRESULT;
typedef int32_t  LONG;
typedef uint32_t DWORD;
typedef uint32_t UINT32;
typedef uint16_t WORD;
typedef uint8_t  BYTE;
typedef int      BOOL;
typedef int64_t  REFERENCE_TIME;
typedef void    *HANDLE;
typedef uint16_t WCHAR;
typedef WCHAR   *LPWSTR;
#define TRUE 1
#define FALSE 0
#define S_OK       ((HRESULT)0)
#define S_FALSE    ((HRESULT)1)
#define E_FAIL     ((HRESULT)0x80004005)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define FAILED(hr)    ((hr) < 0)
#define SUCCEEDED(hr) ((hr) >= 0)
#define INFINITE      0xFFFFFFFFu
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT  258u
#define WAIT_FAILED   0xFFFFFFFFu
#define CLSCTX_ALL    23

typedef struct { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } GUID;
typedef const GUID *REFIID;
#endif
extern const GUID IID_IAudioClient, IID_IAudioRenderClient, IID_IAudioCaptureClient,
       mmdevice_IID_IAudioClient3, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, KSDATAFORMAT_SUBTYPE_PCM,
       mmdevice_IID_IAudioClock, mmdevice_IID_IAudioClock2;

/* Whether the scripted endpoint offers a device clock, and which. */
void fake_device_configure_clock(int have_clock, int have_clock2);
/* How far the device's clock runs from nominal, in ppm: the QPC
 * timestamp handed back beside the position is derived from it. */
void fake_device_configure_drift(double ppm);
/* Frames the scripted engine has played, which is what the fake's
 * clock reports. */
unsigned long long fake_device_played(void);
/* Stop signalling the client's event while the engine keeps playing -
 * a pump held past its period, from the driver's side. */
void fake_device_withhold_events(int on);
/* Every call on the client fails with @hr from here on (0: works again) */
void fake_device_fail(HRESULT hr);

/* --- Wave formats ---------------------------------------------------- */
#ifndef KSAUDIO_SPEAKER_MONO
#define KSAUDIO_SPEAKER_MONO   0x4
#define KSAUDIO_SPEAKER_STEREO 0x3
#endif
#ifndef _WIN32
#define WAVE_FORMAT_PCM        1
#define WAVE_FORMAT_EXTENSIBLE 0xFFFE
typedef struct {
   WORD wFormatTag, nChannels; DWORD nSamplesPerSec, nAvgBytesPerSec;
   WORD nBlockAlign, wBitsPerSample, cbSize;
} WAVEFORMATEX;
typedef struct {
   WAVEFORMATEX Format;
   union { WORD wValidBitsPerSample, wSamplesPerBlock, wReserved; } Samples;
   DWORD dwChannelMask; GUID SubFormat;
} WAVEFORMATEXTENSIBLE;
#endif
/* As mmdevice_common_inline.h defines them, for the driver's AC-3 path. */
typedef struct
{
   WAVEFORMATEXTENSIBLE FormatExt;
   DWORD dwEncodedSamplesPerSec;
   DWORD dwEncodedChannelCount;
   DWORD dwAverageBytesPerSec;
} mmdevice_iec61937_format_t;
static const GUID mmdevice_SUBTYPE_IEC61937_DOLBY_DIGITAL =
   { 0x00000092, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

/* --- AUDCLNT --------------------------------------------------------- */
typedef enum { AUDCLNT_SHAREMODE_SHARED = 0, AUDCLNT_SHAREMODE_EXCLUSIVE = 1 } AUDCLNT_SHAREMODE;
#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK 0x00040000
#define AUDCLNT_STREAMFLAGS_NOPERSIST     0x00080000
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM      0x80000000
#define AUDCLNT_BUFFERFLAGS_SILENT        0x2
#define AUDCLNT_ERR(n) ((HRESULT)(0x88890000 | (n)))
#define AUDCLNT_E_NOT_INITIALIZED          AUDCLNT_ERR(0x01)
#define AUDCLNT_E_ALREADY_INITIALIZED      AUDCLNT_ERR(0x02)
#define AUDCLNT_E_DEVICE_IN_USE            AUDCLNT_ERR(0x0a)
#define AUDCLNT_E_UNSUPPORTED_FORMAT       AUDCLNT_ERR(0x08)
#define AUDCLNT_E_NOT_STOPPED              AUDCLNT_ERR(0x05)
#define AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED AUDCLNT_ERR(0x0e)
#define AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED  AUDCLNT_ERR(0x19)
#define AUDCLNT_E_BUFFER_SIZE_ERROR        AUDCLNT_ERR(0x16)
#define AUDCLNT_E_INVALID_DEVICE_PERIOD    AUDCLNT_ERR(0x20)
#define AUDCLNT_E_BUFDURATION_PERIOD_NOT_EQUAL AUDCLNT_ERR(0x13)
#define AUDCLNT_E_ENGINE_PERIODICITY_LOCKED AUDCLNT_ERR(0x028)
#define AUDCLNT_E_ENGINE_FORMAT_LOCKED AUDCLNT_ERR(0x029)

/* --- COM objects: the vtable shapes the driver's macros dereference --- */
#ifndef _WIN32
typedef unsigned long long UINT64;
#endif

/* IAudioClock and IAudioClock2: the device's own position. The fake
 * advances it from the frames the scripted engine has actually
 * played, so a test can drop service events - which is what a
 * descheduled pump looks like - and watch the event count fall behind
 * a clock that does not. */
typedef struct IAudioClock IAudioClock;
typedef struct IAudioClock2 IAudioClock2;
typedef struct IAudioClockVtbl {
   HRESULT (*QueryInterface)(IAudioClock *, REFIID, void **);
   DWORD   (*AddRef)(IAudioClock *);
   DWORD   (*Release)(IAudioClock *);
   HRESULT (*GetFrequency)(IAudioClock *, UINT64 *);
   HRESULT (*GetPosition)(IAudioClock *, UINT64 *, UINT64 *);
} IAudioClockVtbl;
struct IAudioClock { const IAudioClockVtbl *lpVtbl; void *fake; };
typedef struct IAudioClock2Vtbl {
   HRESULT (*QueryInterface)(IAudioClock2 *, REFIID, void **);
   DWORD   (*AddRef)(IAudioClock2 *);
   DWORD   (*Release)(IAudioClock2 *);
   HRESULT (*GetDevicePosition)(IAudioClock2 *, UINT64 *, UINT64 *);
} IAudioClock2Vtbl;
struct IAudioClock2 { const IAudioClock2Vtbl *lpVtbl; void *fake; };

typedef struct IAudioClient IAudioClient;
typedef struct IAudioClient3 IAudioClient3;
typedef struct IAudioRenderClient IAudioRenderClient;
typedef struct IMMDevice IMMDevice;

typedef struct IAudioClientVtbl {
   HRESULT (*QueryInterface)(IAudioClient *, REFIID, void **);
   DWORD   (*AddRef)(IAudioClient *);
   DWORD   (*Release)(IAudioClient *);
   HRESULT (*Initialize)(IAudioClient *, AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME, REFERENCE_TIME, const WAVEFORMATEX *, const GUID *);
   HRESULT (*GetBufferSize)(IAudioClient *, UINT32 *);
   HRESULT (*GetStreamLatency)(IAudioClient *, REFERENCE_TIME *);
   HRESULT (*GetCurrentPadding)(IAudioClient *, UINT32 *);
   HRESULT (*IsFormatSupported)(IAudioClient *, AUDCLNT_SHAREMODE, const WAVEFORMATEX *, WAVEFORMATEX **);
   HRESULT (*GetMixFormat)(IAudioClient *, WAVEFORMATEX **);
   HRESULT (*GetDevicePeriod)(IAudioClient *, REFERENCE_TIME *, REFERENCE_TIME *);
   HRESULT (*Start)(IAudioClient *);
   HRESULT (*Stop)(IAudioClient *);
   HRESULT (*Reset)(IAudioClient *);
   HRESULT (*SetEventHandle)(IAudioClient *, HANDLE);
   HRESULT (*GetService)(IAudioClient *, REFIID, void **);
} IAudioClientVtbl;
struct IAudioClient { const IAudioClientVtbl *lpVtbl; void *fake; };

typedef struct IAudioRenderClientVtbl {
   HRESULT (*QueryInterface)(IAudioRenderClient *, REFIID, void **);
   DWORD   (*AddRef)(IAudioRenderClient *);
   DWORD   (*Release)(IAudioRenderClient *);
   HRESULT (*GetBuffer)(IAudioRenderClient *, UINT32, BYTE **);
   HRESULT (*ReleaseBuffer)(IAudioRenderClient *, UINT32, DWORD);
} IAudioRenderClientVtbl;
struct IAudioRenderClient { const IAudioRenderClientVtbl *lpVtbl; void *fake; };

typedef struct IMMDeviceVtbl {
   HRESULT (*QueryInterface)(IMMDevice *, REFIID, void **);
   DWORD   (*AddRef)(IMMDevice *);
   DWORD   (*Release)(IMMDevice *);
   HRESULT (*Activate)(IMMDevice *, REFIID, DWORD, void *, void **);
} IMMDeviceVtbl;
struct IMMDevice { const IMMDeviceVtbl *lpVtbl; void *fake; };

/* The driver's wrapper macros, the C branch of mmdevice_common_inline.h. */
#define RELEASE(x) do { if (x) { (x)->lpVtbl->Release(x); (x) = NULL; } } while (0)
#define _IAudioClient_Start(This)                       ((This)->lpVtbl->Start(This))
#define _IAudioClient_Stop(This)                        ((This)->lpVtbl->Stop(This))
#define _IAudioClient_Reset(This)                       ((This)->lpVtbl->Reset(This))
#define _IAudioClient_GetCurrentPadding(This,p)         ((This)->lpVtbl->GetCurrentPadding(This,p))
#define _IAudioRenderClient_GetBuffer(This,n,pp)        ((This)->lpVtbl->GetBuffer(This,n,pp))
#define _IAudioRenderClient_ReleaseBuffer(This,n,f)     ((This)->lpVtbl->ReleaseBuffer(This,n,f))
#define _IAudioClient_GetService(This,riid,ppv)         ((This)->lpVtbl->GetService(This,&(riid),ppv))
#define _IAudioClock_GetFrequency(This,p)               ((This)->lpVtbl->GetFrequency(This,p))
#define _IAudioClock_GetPosition(This,p,q)              ((This)->lpVtbl->GetPosition(This,p,q))
#define _IAudioClock_QueryInterface(This,riid,ppv)      ((This)->lpVtbl->QueryInterface(This,&(riid),ppv))
#define _IAudioClock2_GetDevicePosition(This,p,q)       ((This)->lpVtbl->GetDevicePosition(This,p,q))
#define _IAudioClient_SetEventHandle(This,h)            ((This)->lpVtbl->SetEventHandle(This,h))
#define _IAudioClient_GetBufferSize(This,p)             ((This)->lpVtbl->GetBufferSize(This,p))
#define _IAudioClient_GetStreamLatency(This,p)          ((This)->lpVtbl->GetStreamLatency(This,p))
#define _IAudioClient_GetDevicePeriod(This,a,b)         ((This)->lpVtbl->GetDevicePeriod(This,a,b))
#define _IAudioClient_Initialize(This,m,f,d,p,fmt,g)    ((This)->lpVtbl->Initialize(This,m,f,d,p,fmt,g))
#define _IAudioClient_QueryInterface(This,riid,ppv)     ((This)->lpVtbl->QueryInterface(This,riid,ppv))
#define _IAudioClient_IsFormatSupported(This,m,fmt,pp)  ((This)->lpVtbl->IsFormatSupported(This,m,fmt,pp))
#define _IAudioClient_GetMixFormat(This,pp)              ((This)->lpVtbl->GetMixFormat(This,pp))
#define _IMMDevice_Activate(This,iid,c,pa,ppv)          ((This)->lpVtbl->Activate(This,&(iid),c,pa,ppv))
/* IAudioClient3: the Windows 10 interface with selectable shared-mode
 * engine periods. Offered when configured to be; the fake's vtable
 * holds only what the driver's macros dereference. */
#define __IAudioClient3_INTERFACE_DEFINED__ 1
typedef struct IAudioClient3Vtbl {
   HRESULT (*QueryInterface)(IAudioClient3 *, REFIID, void **);
   DWORD   (*AddRef)(IAudioClient3 *);
   DWORD   (*Release)(IAudioClient3 *);
   HRESULT (*GetSharedModeEnginePeriod)(IAudioClient3 *, const WAVEFORMATEX *, UINT32 *, UINT32 *, UINT32 *, UINT32 *);
   HRESULT (*GetCurrentSharedModeEnginePeriod)(IAudioClient3 *, WAVEFORMATEX **, UINT32 *);
   HRESULT (*InitializeSharedAudioStream)(IAudioClient3 *, DWORD, UINT32, const WAVEFORMATEX *, const GUID *);
} IAudioClient3Vtbl;
struct IAudioClient3 { const IAudioClient3Vtbl *lpVtbl; void *fake; };
#define _IAudioClient3_GetSharedModeEnginePeriod(This,f,d,fu,mn,mx) ((This)->lpVtbl->GetSharedModeEnginePeriod(This,f,d,fu,mn,mx))
#define _IAudioClient3_GetCurrentSharedModeEnginePeriod(This,pf,p)   ((This)->lpVtbl->GetCurrentSharedModeEnginePeriod(This,pf,p))
#define _IAudioClient3_InitializeSharedAudioStream(This,fl,p,f,g)     ((This)->lpVtbl->InitializeSharedAudioStream(This,fl,p,f,g))
#define _IAudioClient3_Release(This)                                  ((This)->lpVtbl->Release(This))

/* --- Win32 calls ----------------------------------------------------- */
#define CreateThread fake_CreateThread
HANDLE CreateThread(void *sa, size_t stack, void (*entry)(void*),
      void *data, DWORD flags, DWORD *id);
HANDLE CreateEventA(void *sa, BOOL manual, BOOL initial, const char *name);
BOOL   CloseHandle(HANDLE h);
BOOL   SetEvent(HANDLE h);
DWORD  WaitForSingleObject(HANDLE h, DWORD ms);
void   Sleep(DWORD ms);
void   CoTaskMemFree(void *p);

/* --- mmdevice_common.h ----------------------------------------------- */
bool        mmdevice_com_init(void);
void        mmdevice_com_uninit(bool init);
void        mmdevice_set_active_device(void *data, unsigned data_flow);
void       *mmdevice_init_device(const char *id, unsigned data_flow);
const char *mmdevice_hresult_name(int hr);
void       *mmdevice_list_new(const void *u, unsigned data_flow);
char       *mmdevice_name(void *data);
typedef struct { void *thread; } mmdevice_watch_t;
bool        mmdevice_watch_start(mmdevice_watch_t *watch, retro_atomic_int_t *reinit_request);
void        mmdevice_watch_stop(mmdevice_watch_t *watch);
#define WASAPI_SH_BUFFER_AUDIO_LATENCY 0
#define WASAPI_SH_BUFFER_DEVICE_PERIOD 32
#define WASAPI_SH_BUFFER_CLIENT_BUFFER 64

/* --- The fake device's instrumentation, read by the harness --------- */
typedef struct
{
   unsigned periods;            /* device periods elapsed since Start */
   unsigned periods_unanswered; /* of those, with no buffer released for them */
   unsigned clock_requests;
   unsigned size_queries;
   unsigned latency_queries;
   unsigned buffers_released;   /* ReleaseBuffer calls */
   unsigned frames_consumed;    /* frames the device took from released buffers */
   unsigned period_frames;      /* the exclusive period, frames */
   unsigned buffer_frames;      /* the endpoint buffer, frames */
   unsigned share_mode;         /* 0 shared, 1 exclusive */
   REFERENCE_TIME period_hns;   /* as initialised */
} fake_device_stats_t;
void fake_device_configure(unsigned rate, REFERENCE_TIME min_period_hns,
      REFERENCE_TIME default_period_hns, bool accept_float);
/* IAudioClient3: offered when engine_min_frames > 0, with that minimum
 * shared-mode period; when locked_period_frames > 0 another stream
 * holds the engine there and any other period is refused with
 * AUDCLNT_E_ENGINE_PERIODICITY_LOCKED. */
unsigned fake_client_activations(void);
void fake_device_configure_engine(unsigned engine_min_frames, unsigned locked_period_frames);
/* The pin's PCM channel limit (0: any) and whether it takes AC-3 over
 * IEC 61937 in exclusive mode - a TV on HDMI: 2 and true. */
void fake_device_configure_channels(unsigned max_channels, bool accept_iec61937_ac3);
/* The channel count of the engine's mix format (0: it takes any). A
 * shared stream of another count is offered the mix format instead,
 * and opens only when it asks for the engine's converter. */
void fake_device_configure_mix_channels(unsigned channels);
/* The channel count and stream flags the last stream opened with. */
void fake_device_opened(unsigned *channels, DWORD *flags);
/* Keep every byte released to the device from now on; what was kept. */
void   fake_device_capture(bool on);
size_t fake_device_captured(const uint8_t **buf);
void fake_device_stats(fake_device_stats_t *out);
/* Outstanding mmdevice_com_init() references; zero once every driver
 * instance opened in the test has been freed. */
int  fake_com_refs(void);

DWORD FormatMessageA(DWORD flags, const void *src, DWORD id, DWORD lang, char *buf, DWORD size, void *args);
DWORD GetLastError(void);
HANDLE GetCurrentThread(void);
BOOL SetThreadPriority(HANDLE h, int prio);
/* There is no multimedia class scheduler here, so LoadLibraryA
 * answers no and the driver takes the fallback - which is the path
 * this harness keeps honest. */
void   *LoadLibraryA(const char *name);
void   *GetProcAddress(void *m, const char *name);
BOOL    FreeLibrary(void *m);

#ifndef _WIN32
#define WM_QUIT 0x12
/* Error-string plumbing the driver's wasapi_error() uses. */
#define FORMAT_MESSAGE_IGNORE_INSERTS 0x200
#define FORMAT_MESSAGE_FROM_SYSTEM    0x1000
#define LANG_ENGLISH 9
#define SUBLANG_DEFAULT 1
#define MAKELANGID(p, s) ((((WORD)(s)) << 10) | (WORD)(p))
typedef char *LPSTR;
#define THREAD_PRIORITY_TIME_CRITICAL 15
typedef void *HMODULE;
typedef const wchar_t *LPCWSTR;
typedef DWORD *LPDWORD;
#define WINAPI
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#endif

#endif
