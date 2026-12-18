/* Exercise submission errors while keeping successful submissions and
 * callbacks on the native voice. Only the producer calls this wrapper. */
#include <windows.h>
#include <string.h>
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
#include "../../../audio/drivers/xaudio.c"

/* For this case only, accept submissions without queuing them on the
 * native voice. Only the test can deliver OnBufferEnd for those slots. */
void set_manual_completion(int enabled)
{
   manual_completion = enabled;
}

void complete_slot(void *stream)
{
   xaudio2_t *handle = ((xa_t*)stream)->xa;
   handle->lpVtbl->OnBufferEnd((IXAudio2VoiceCallback*)handle, NULL);
}
