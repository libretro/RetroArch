#ifndef RARCH_AUDIO_SAMPLE_CONVERT_H
#define RARCH_AUDIO_SAMPLE_CONVERT_H

#include <stdint.h>
#include <string.h>
#include <retro_inline.h>

/* Match the bulk converter: round half away from zero, saturate, and
 * detect NaN by bits even when built with fast-math. */
static INLINE int32_t audio_float_to_s16_sat(float v)
{
   uint32_t bits;
   float    scaled = v * 0x8000;

   memcpy(&bits, &scaled, sizeof(bits));
   if ((bits & 0x7FFFFFFFu) > 0x7F800000u)
      return 0;

   scaled += (scaled >= 0.0f ? 0.5f : -0.5f);

   if (scaled >  32767.0f)
      return  32767;
   if (scaled < -32768.0f)
      return -32768;
   return (int32_t)scaled;
}

#endif
