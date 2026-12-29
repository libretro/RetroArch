/* Standalone audio-driver fixtures report no signed mixer voices.
 * A cross-format fold in one of these fixtures is a test failure. */
#include <audio/audio_mixer.h>
#include <stdlib.h>

void audio_mixer_mix_unclipped(float *buffer, size_t frames, float gain, bool override)
{
   audio_mixer_mix(buffer, frames, gain, override);
}

void audio_mixer_mix_s16_into_float(float *dst, unsigned frames,
      int32_t gain_override, bool override)
{
   (void)dst;
   (void)frames;
   (void)gain_override;
   (void)override;
   abort();
}
