/* Exercise submission errors while keeping successful submissions and
 * callbacks on the native voice. Only the producer calls this wrapper. */
#include <windows.h>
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

void fail_nth_submit(unsigned n)
{
   until_failure = n;
}

#undef IXAudio2SourceVoice_SubmitSourceBuffer
#define IXAudio2SourceVoice_SubmitSourceBuffer(voice, buffer, wma) \
   ((until_failure && --until_failure == 0) ? E_FAIL : \
      (voice)->lpVtbl->SubmitSourceBuffer(voice, buffer, wma))
#include "../../../audio/drivers/xaudio.c"
