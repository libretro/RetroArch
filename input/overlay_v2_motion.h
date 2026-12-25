#ifndef INPUT_OVERLAY_V2_MOTION_H
#define INPUT_OVERLAY_V2_MOTION_H

#include <stdint.h>
#include <boolean.h>
#include <retro_inline.h>

/* One page owns an optional array, indexed exactly like its descs.
 * Zero duration leaves a slot unused. Sampled scale and opacity apply
 * to presentation alone, independently for each instance of shared art. */
struct overlay_v2_motion
{
   float scale, opacity;
   float visual_scale, visual_opacity;
   float sent_scale;
   unsigned duration_ms;
   unsigned phase_us;
   uint8_t digital_threshold;
   bool digital_pressed;
   int64_t last_us;
   bool loop, pressed, started;
   bool latched;
   uint8_t depth, threshold;
   int16_t travel;
};

/* Require a ten percentage point retreat before another click. */
static INLINE bool overlay_v2_crossed(unsigned threshold, int16_t travel, bool *latched)
{
   bool was = *latched;
   int point = (int)threshold - (was ? 10 : 0);
   *latched = threshold && travel > 0 && travel >= (point * 32767) / 100;
   return *latched && !was;
}

static INLINE bool overlay_v2_detent(struct overlay_v2_motion *m)
{
   return overlay_v2_crossed(m->threshold, m->travel, &m->latched);
}

static INLINE void overlay_v2_motion_sample(struct overlay_v2_motion *m,
      int64_t now_usec, bool pressed)
{
   unsigned span = m->duration_ms * 1000;
   unsigned phase = m->phase_us;
   unsigned progress;
   float t;
   if (!span)
      return;
   if (m->started && now_usec >= m->last_us)
   {
      uint64_t dt = (uint64_t)now_usec - (uint64_t)m->last_us;
      if (m->loop)
         phase = (phase + dt % (2 * span)) % (2 * span);
      else if (m->pressed)
         phase += dt < span - phase ? (unsigned)dt : span - phase;
      else
         phase -= dt < phase ? (unsigned)dt : phase;
   }
   m->started = true;
   m->pressed = pressed;
   m->last_us = now_usec;
   m->phase_us = phase;
   progress = phase > span ? 2 * span - phase : phase;
   t = (float)progress / span;
   m->visual_scale = 1.0f + t * (m->scale - 1.0f);
   m->visual_opacity = 1.0f + t * (m->opacity - 1.0f);
}

#endif
