#ifndef SINC_RESAMPLER_INTERNAL_H
#define SINC_RESAMPLER_INTERNAL_H

#include <stdint.h>
#include <string.h>
#include <retro_inline.h>

static INLINE int sinc_resampler_ratio_valid(double ratio,
      unsigned phase_bits, unsigned subphase_bits)
{
   uint64_t bits;
   unsigned phases = 1u << (phase_bits + subphase_bits);
   /* Integer classification survives the float driver's fast-math mode. */
   memcpy(&bits, &ratio, sizeof(bits));
   if (!bits || bits >= UINT64_C(0x7ff0000000000000))
      return 0;
   /* Leave room for the residual phase when advancing the 32-bit clock. */
   return ratio <= phases &&
      ratio >= (double)phases / (UINT32_MAX - phases);
}

/* After dropping a capture batch, keep the same residual phase as
 * the sample loop, including pending output when n is zero. */
static INLINE uint32_t sinc_mono_discard_time(uint32_t time, size_t n,
      unsigned phases, uint32_t step)
{
   /* Consume count inputs and stop at the first output tick at or
    * beyond (count + 1) * phases. Bound the product even on 64-bit. */
   do
   {
      uint64_t count = n > UINT32_MAX ? UINT32_MAX : n;
      uint64_t advance = count * phases;
      if (time >= advance + phases)
         time -= (uint32_t)advance;
      else
         time = phases + step - 1 - (uint32_t)((advance + phases - 1 - time) % step);
      n -= (size_t)count;
   } while (n);
   return time;
}

#endif
