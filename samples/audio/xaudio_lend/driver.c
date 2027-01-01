/* Exercise submission errors while keeping successful submissions and
 * callbacks on the native voice. Only the producer calls this wrapper. */
#include <windows.h>
#include <string.h>
#include <features/features_cpu.h>
#include <rthreads/retro_eventcount.h>
#if _WIN32_WINNT >= 0x0602
#include "../../../audio/drivers/xaudio29.h"
static int used_default_endpoint;

int last_open_used_default_endpoint(void)
{
   return used_default_endpoint;
}

#undef IXAudio2_CreateMasteringVoice
#define IXAudio2_CreateMasteringVoice(engine, voice, channels, rate, flags, id, effects, category) \
   (used_default_endpoint = ((id) == NULL), \
    (engine)->lpVtbl->CreateMasteringVoice(engine, voice, channels, rate, flags, id, effects, category))
#else
#include "../../../audio/drivers/xaudio27.h"
#endif

static WAVEFORMATEXTENSIBLE source_format;

static void capture_format(const WAVEFORMATEX *format)
{
   memset(&source_format, 0, sizeof(source_format));
   if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
         format->cbSize >= sizeof(source_format) - sizeof(*format))
      memcpy(&source_format, format, sizeof(source_format));
}

int source_format_matches(unsigned mask, unsigned channels, unsigned frame_bytes)
{
   return source_format.dwChannelMask == mask &&
      source_format.Format.nChannels == channels &&
      source_format.Format.nBlockAlign == frame_bytes;
}

#undef IXAudio2_CreateSourceVoice
#define IXAudio2_CreateSourceVoice(engine, voice, fmt, flags, ratio, cb, sends, fx) \
   (capture_format(fmt), \
    (engine)->lpVtbl->CreateSourceVoice(engine, voice, fmt, flags, ratio, cb, sends, fx))

static unsigned until_failure;
static int manual_completion;
static const unsigned char *expected_audio;
static size_t expected_bytes;
static size_t expected_slot_size;

/* A nonzero slot size checks each address and length in the lent ring.
 * Otherwise compare the submitted contents with the reference stream. */
void expect_submitted_audio(const unsigned char *bytes, size_t size, size_t slot_size)
{
   expected_audio = bytes;
   expected_bytes = size;
   expected_slot_size = slot_size;
}

int submitted_audio_matches(void)
{
   int matched = expected_audio && !expected_bytes;
   expected_audio = NULL;
   return matched;
}

void fail_nth_submit(unsigned n)
{
   until_failure = n;
}

static HRESULT test_submit(IXAudio2SourceVoice *voice, const XAUDIO2_BUFFER *buffer,
      const XAUDIO2_BUFFER_WMA *wma)
{
   HRESULT hr;
   if (manual_completion)
      return S_OK;
   if (until_failure && --until_failure == 0)
      return E_FAIL;
   hr = voice->lpVtbl->SubmitSourceBuffer(voice, buffer, wma);
   if (SUCCEEDED(hr) && expected_audio)
   {
      if (buffer->AudioBytes > expected_bytes ||
            (expected_slot_size
               ? buffer->AudioBytes != expected_slot_size || buffer->pAudioData != expected_audio
               : memcmp(buffer->pAudioData, expected_audio, buffer->AudioBytes)))
         expected_audio = NULL;
      else
      {
         expected_audio += buffer->AudioBytes;
         expected_bytes -= buffer->AudioBytes;
      }
   }
   return hr;
}

#undef IXAudio2SourceVoice_SubmitSourceBuffer
#define IXAudio2SourceVoice_SubmitSourceBuffer test_submit

/* Use a test clock so scheduler delays cannot change which deadline
 * the writer sees. The second completion races the renewed timeout. */
void complete_slot(void *stream);
static void *progress_stream;
static retro_time_t progress_time;
static bool notify_only;

static bool test_wait(retro_eventcount_t *ec, int key, int64_t timeout)
{
   if (progress_stream)
   {
      bool completes_at_timeout = !notify_only && progress_time == 160000;
      int64_t interval = notify_only ? 20000 : 160000;
      if (completes_at_timeout)
         interval = 256000;
      if (timeout < interval || progress_time >= 320000)
      {
         progress_time += timeout;
         retro_eventcount_cancel_wait(ec);
         return false;
      }
      progress_time += interval;
      if (completes_at_timeout)
      {
         /* The wait expired, but OnBufferEnd ran before the writer
          * could observe the queue. */
         retro_eventcount_cancel_wait(ec);
         complete_slot(progress_stream);
         return false;
      }
      if (notify_only)
         retro_eventcount_notify(ec);
      else
         complete_slot(progress_stream);
   }
   return retro_eventcount_commit_wait_timeout(ec, key, timeout);
}

static retro_time_t test_time_usec(void)
{
   return progress_stream ? progress_time : cpu_features_get_time_usec();
}

#define cpu_features_get_time_usec test_time_usec
#define retro_eventcount_commit_wait_timeout test_wait
#include "../../../audio/drivers/xaudio.c"

size_t wait_across_completions(void *stream, size_t bytes)
{
   size_t avail;
   progress_stream = stream;
   progress_time = 0;
   avail = audio_xa.wait_writable(stream, bytes);
   progress_stream = NULL;
   return avail;
}

bool notifications_time_out(void *stream, size_t bytes)
{
   size_t avail;
   notify_only = true;
   avail = wait_across_completions(stream, bytes);
   notify_only = false;
   return !avail && progress_time == (int64_t)XAUDIO_TIMEOUT * 1000;
}

/* For this case only, accept submissions without queuing them on the
 * native voice. Only the test can deliver OnBufferEnd for those slots. */
void set_manual_completion(int enabled)
{
   manual_completion = enabled;
}

void raise_critical_error(void *stream)
{
   xa_engine_t *engine = &((xa_t*)stream)->xa->engine;
   engine->lpVtbl->OnCriticalError((IXAudio2EngineCallback*)engine, E_FAIL);
}

void complete_slot(void *stream)
{
   xaudio2_t *handle = ((xa_t*)stream)->xa;
   handle->lpVtbl->OnBufferEnd((IXAudio2VoiceCallback*)handle, NULL);
}
