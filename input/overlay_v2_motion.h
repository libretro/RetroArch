#ifndef INPUT_OVERLAY_V2_MOTION_H
#define INPUT_OVERLAY_V2_MOTION_H

#include <math.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_inline.h>

/* Stable preset values. Zero retains independent axis saturation. */
enum overlay_stick_gate
{
   OVERLAY_GATE_SQUARE,
   OVERLAY_GATE_CIRCLE,
   OVERLAY_GATE_OCTAGON,
   OVERLAY_GATE_FOUR,
   OVERLAY_GATE_EIGHT
};

enum overlay_grip_button
{
   OVERLAY_GRIP_TRIGGER,
   OVERLAY_GRIP_SHOULDER,
   OVERLAY_GRIP_OFF
};

/* Zero sensitivity and travel inherit the legacy 100% response. */
struct overlay_stick_settings
{
   uint8_t deadzone, sensitivity, travel, gate;
   bool floating;
   uint8_t spring, damping;
   bool reactive, haptics;
   uint8_t grip_button;
};

/* Return only the visual displacement. Never feed an overshoot back
 * into an axis, trigger or gate. Sample the damped oscillator directly
 * from the last held position so the path is independent of poll rate. */
struct overlay_stick_return
{
   int64_t held_us;
   float x, y;
};

static INLINE void overlay_stick_spring(const struct overlay_stick_settings *s,
      struct overlay_stick_return *state, int64_t now, bool held,
      float *x, float *y)
{
   double phase, ratio, envelope, weight;
   if (held)
   {
      state->x = *x;
      state->y = *y;
      state->held_us = now;
      return;
   }
   if (!state->x && !state->y)
      return;
   phase = (now - state->held_us) * 0.000001 * (15.0 + s->spring * 0.45);
   ratio = 0.25 + 0.0075 * s->damping;
   if (!s->spring || phase < 0 || phase * ratio >= 9)
   {
      state->x = state->y = *x = *y = 0;
      return;
   }
   envelope = exp(-ratio * phase);
   if (ratio >= 1)
      weight = envelope * (1 + phase);
   else
   {
      double frequency = sqrt(1 - ratio * ratio);
      weight = envelope * (cos(phase * frequency) +
            ratio * sin(phase * frequency) / frequency);
   }
   *x = state->x * (float)weight;
   *y = state->y * (float)weight;
}

/* Indicator bounds in the moving handle's unit rectangle. */
#define OVERLAY_GRIP_LIGHT_X 0.486f
#define OVERLAY_GRIP_LIGHT_Y 0.195f
#define OVERLAY_GRIP_LIGHT_SIZE 0.10f

/* Only the red inset at touchdown engages the grip trigger. Keep a
 * little finger padding without letting a centered drag fire it. */
static INLINE bool overlay_grip_hit(float x, float y, float w, float h)
{
   if (w <= 0 || h <= 0)
      return false;
   x /= w;
   y /= h;
   return fabs(x + 0.14f*y) <= 0.24f && fabs(y + 0.51f) <= 0.28f;
}

/* A full recenter zone follows touchdown even beyond the nominal
 * radius, since the pickup area can extend past the thumb artwork. */
static INLINE void overlay_stick_origin(unsigned zone, float x, float y,
      float cx, float cy, float w, float h, float *ox, float *oy)
{
   if (!zone || w <= 0 || h <= 0)
   {
      *ox = cx;
      *oy = cy;
      return;
   }
   if (zone < 100)
   {
      float dx = (x - cx) / w;
      float dy = (y - cy) / h;
      float distance_sq = (dx * dx + dy * dy) * 10000.0f;
      if (distance_sq > zone * zone)
      {
         float fraction = zone / (float)sqrt(distance_sq);
         *ox = cx + (x - cx) * fraction;
         *oy = cy + (y - cy) * fraction;
         return;
      }
   }
   *ox = x;
   *oy = y;
}

/* Apply the same gate to normalized physical travel and game output.
 * Octagon clips the corners while eight-way snaps the heading. */
static INLINE void overlay_stick_limit(unsigned gate, float *x, float *y)
{
   if (gate)
   {
      float ax = (float)fabs(*x), ay = (float)fabs(*y);
      float major = ax > ay ? ax : ay;
      if (gate == OVERLAY_GATE_CIRCLE || gate == OVERLAY_GATE_OCTAGON)
      {
         float extent = gate == OVERLAY_GATE_CIRCLE
               ? (float)sqrt(ax*ax + ay*ay) : (ax+ay)*0.70710678f;
         if (extent < major)
            extent = major;
         if (extent > 1)
         {
            *x /= extent;
            *y /= extent;
         }
         return;
      }
      if (gate == OVERLAY_GATE_FOUR || gate == OVERLAY_GATE_EIGHT)
      {
         float radius = (float)sqrt(ax*ax + ay*ay);
         float value = radius > 1 ? 1 : radius;
         if (gate == OVERLAY_GATE_EIGHT && (ax < ay ? ax : ay) > major*0.41421356f)
         {
            *x = *x < 0 ? -value : value;
            *y = *y < 0 ? -value : value;
         }
         else if (ax >= ay)
         {
            *x = *x < 0 ? -value : value;
            *y = 0;
         }
         else
         {
            *x = 0;
            *y = *y < 0 ? -value : value;
         }
         return;
      }
   }
   *x = *x < -1 ? -1 : *x > 1 ? 1 : *x;
   *y = *y < -1 ? -1 : *y > 1 ? 1 : *y;
}

/* Input is relative to the saturation radius. Keep diagonals continuous
 * through the circular deadzone, then apply the gate. */
static INLINE void overlay_stick_response(const struct overlay_stick_settings *s,
      float *x, float *y)
{
   float gain = s->sensitivity ? s->sensitivity * 0.01f : 1.0f;
   if (s->deadzone)
   {
      float limit = s->deadzone * 0.01f;
      float radius = (float)sqrt(*x * *x + *y * *y);
      if (radius <= limit)
      {
         *x = *y = 0;
         return;
      }
      gain *= (radius - limit) / (radius * (1.0f - limit));
   }
   *x *= gain;
   *y *= gain;
   overlay_stick_limit(s->gate, x, y);
}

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
   bool loop, pressed, started, rainbow;
   bool keycap;
   bool preview_visible;
   bool paired_legend, upper_legend;
   unsigned preview_index; /* Nonzero for a borrowed keycap above the keys. */
   bool latched;
   bool fixed_rim; /* The stationary housing immediately precedes the cap. */
   uint8_t depth, threshold;
   bool hold_position;
   uint8_t toggle; /* 1: push-on/push-off, 2: sliding switch */
   bool toggle_down;
   int16_t travel, held_travel;
   struct overlay_stick_return spring;
};

/* Even interval counts keep both endpoints and the neutral position. */
static INLINE float overlay_v2_snap_axis(float v, unsigned intervals)
{
   if (!intervals || !(v > -1.0f && v < 1.0f))
      return v;
   return (int)((v + 1.0f) * 0.5f * intervals + 0.5f) * 2.0f / intervals - 1.0f;
}

/* Distance to the selected boundary, using the final, gated axes. */
static INLINE uint8_t overlay_stick_level(unsigned gate, float x, float y)
{
   float ax = (float)fabs(x), ay = (float)fabs(y);
   float extent = ax > ay ? ax : ay;
   if (gate == OVERLAY_GATE_CIRCLE)
      extent = (float)sqrt(x*x + y*y);
   else if (gate == OVERLAY_GATE_OCTAGON && (ax+ay)*0.70710678f > extent)
      extent = (ax+ay)*0.70710678f;
   return extent >= 1 ? 255 : (uint8_t)(extent * 255 + 0.5f);
}

static INLINE uint32_t overlay_stick_tint(uint32_t rgb, unsigned level)
{
   unsigned light = 128 + level / 2;
   return (((rgb >> 16) * light / 255) << 16)
        | ((((rgb >> 8) & 255) * light / 255) << 8)
        | ((rgb & 255) * light / 255);
}

/* Separate entry and release thresholds keep a held contact quiet. */
static INLINE bool overlay_stick_gate_step(uint8_t *state, unsigned gate,
      unsigned level, float x, float y)
{
   uint8_t old = *state;
   if (gate == OVERLAY_GATE_FOUR || gate == OVERLAY_GATE_EIGHT)
      *state = level < (old ? 64u : 90u) ? 0 :
            (uint8_t)(5 + (x > 0) - (x < 0) + 3*((y > 0) - (y < 0)));
   else
      *state = level >= (old ? 217u : 250u);
   return *state && old != *state;
}

/* Multiply the rail's own color, preserving alpha and the cap texture. */
static INLINE uint32_t overlay_v2_track_tint(float position)
{
   unsigned light = position <= -1.0f ? 55 : position >= 1.0f ? 255 :
         (unsigned)(155.5f + 100.0f * position);
   return light * 0x010101u;
}

/* The cap sinks towards the lower lip and receives less light.
 * Drop is a fraction of the full, unscaled button height. */
static INLINE float overlay_v2_cap_drop(float scale)
{
   return 0.15f * (1.0f - scale);
}

static INLINE uint32_t overlay_v2_cap_tint(float scale)
{
   unsigned light = scale >= 1.0f || scale <= 0.0f ? 255 :
         (unsigned)(255.0f * scale + 0.5f);
   return light * 0x010101u;
}

/* Both presets use the same per-control rate, independent of press
 * animation timing. Missing or invalid settings keep the original rate. */
static INLINE unsigned overlay_v2_effect_speed(const char *text)
{
   unsigned speed = 0;
   if (text)
      while (*text)
      {
         if (*text < '0' || *text > '9')
            return 100;
         speed = speed * 10 + (*text++ - '0');
         if (speed > 200)
            return 100;
      }
   return speed < 25 ? 100 : speed;
}

static INLINE unsigned overlay_v2_effect_ms(bool rainbow, unsigned speed)
{
   return ((rainbow ? 300000u : 90000u) + speed / 2) / speed;
}

/* The loop phase spans both halves of a cycle. Keep the low channel
 * at 64 so a saturated source never vanishes under the tint. */
static INLINE uint32_t overlay_v2_rainbow_rgb(unsigned phase_us, unsigned half_ms)
{
   /* At 25% speed the half-cycle is 12 s. Both products fit in 32 bits. */
   unsigned span = half_ms * 1000u;
   unsigned sector = phase_us * 3 / span;
   unsigned ramp = (phase_us * 3 % span) * 191u / span;
   unsigned mid = sector & 1 ? 255 - ramp : 64 + ramp;
   switch (sector)
   {
      case 0: return 0xff0040u | (mid << 8);
      case 1: return 0x00ff40u | (mid << 16);
      case 2: return 0x40ff00u | mid;
      case 3: return 0x4000ffu | (mid << 8);
      case 4: return 0x0040ffu | (mid << 16);
      default: return 0xff4000u | mid;
   }
}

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

/* A keyboard tap must register visually even if it lasts only one poll.
 * The return is visual only, never extending the actual key event. */
static INLINE uint8_t overlay_key_level(struct overlay_v2_motion *m,
      int64_t now, bool pressed)
{
   unsigned span = m->duration_ms * 1000;
   if (pressed)
   {
      m->last_us = now;
      m->pressed = true;
      return 255;
   }
   if (m->pressed && span && now >= m->last_us)
   {
      uint64_t dt = (uint64_t)now - (uint64_t)m->last_us;
      if (dt < span)
      {
         unsigned remaining = 255 - (unsigned)(255 * dt / span);
         return (uint8_t)((remaining * remaining + 127) / 255);
      }
   }
   m->pressed = false;
   return 0;
}

/* Cool the face while leaving blue intact for contrast on dark keys. */
static INLINE uint32_t overlay_key_tint(unsigned level)
{
   return 0xffffffu - ((level * 152 / 255) << 16) - ((level * 24 / 255) << 8);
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
