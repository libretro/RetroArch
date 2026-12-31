/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* The alpha each image of the overlay's page is handed: the page's
 * opacity, a pressed desc's highlight, and 0 for an image the LED
 * driver hides. Kept apart from input_driver.c so that
 * samples/tasks/overlay can compile this file as it is against a stub
 * driver.
 *
 * The pass runs at every input poll; an image is set only when its
 * alpha has changed since it was last handed over. A driver may pay
 * for a set - D3D10/11/12 map the sprite buffer for each one, and the
 * threaded wrapper replays every image's alpha when any is set.
 *
 * A pack that names its LED images (overlayN_descM_led = K) is the
 * only source: the image of a desc naming LED K shows while K is lit.
 * ledN_map, which names a slot of whatever page is loaded, is for a
 * legacy or decoration pack that names none, and reaches that slot whatever
 * its desc does when pressed: an LED pack may put its lights on keys
 * or buttons. */

#include <boolean.h>
#include <string.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#ifdef HAVE_OVERLAY

#include "input_overlay.h"
#include "../led/led_defines.h"

/* Hands image @i its alpha, unless it already has it. */
static void input_overlay_set_image_alpha(input_overlay_t *ol,
      unsigned i, float alpha)
{
   if (ol->alpha_sent && i < ol->alpha_cap)
   {
      if (ol->alpha_sent[i] == alpha)
         return;
      ol->alpha_sent[i] = alpha;
   }
   ol->iface->set_alpha(ol->iface_data, i, alpha);
}

void input_overlay_alpha_forget(input_overlay_t *ol)
{
   size_t i;
   if (!ol || !ol->alpha_sent)
      return;
   ol->flags &= ~INPUT_OVERLAY_ALPHA_UNIFORM;
   /* No alpha is negative: every image is set at the next pass. */
   for (i = 0; i < ol->alpha_cap; i++)
      ol->alpha_sent[i] = -1.0f;
}

/* A global slot map can otherwise hide ordinary controls on a generated
 * page (slots 1-3 are Left, Right and Up on Neo-Retropad). Explicit
 * descriptor LEDs still take precedence, including on mixed pages. */
static bool input_overlay_uses_leds(const input_overlay_t *ol)
{
   const unsigned controls = OVERLAY_TAKES_INPUT | OVERLAY_HAS_SHAPES;
   return (ol->flags & INPUT_OVERLAY_HAS_LEDS)
         || (ol->active->flags & controls) != controls;
}

bool input_overlay_image_hidden(const input_overlay_t *ol,
      unsigned image, uint32_t lit, const unsigned *led_map)
{
   size_t i;

   if (!led_map || !ol || !ol->active || !input_overlay_uses_leds(ol))
      return false;

   if (ol->flags & INPUT_OVERLAY_HAS_LEDS)
   {
      for (i = 0; i < ol->active->size; i++)
      {
         const struct overlay_desc *desc = &ol->active->descs[i];
         if (     desc->led
               && desc->image_index == image
               && (desc->flags & OVERLAY_DESC_HAS_IMAGE)
               && !(lit & (1u << (desc->led - 1))))
            return true;
      }
      return false;
   }

   for (i = 0; i < MAX_LEDS; i++)
      if (led_map[i] == image && !(lit & (1u << i)))
         return true;
   return false;
}

/* Apply LED visibility last so a press cannot reveal an unlit image.
 * Outside the alpha pass the LED driver needs the change immediately. */
static void input_overlay_hide_image(input_overlay_t *ol, float *want,
      unsigned image)
{
   if (image >= ol->active->load_images_size)
      return;
   if (want)
      want[image] = 0.0f;
   else
      input_overlay_set_image_alpha(ol, image, 0.0f);
}

static void input_overlay_apply_leds(input_overlay_t *ol,
      uint32_t lit, const unsigned *led_map, float *want)
{
   size_t i;

   if (ol->flags & INPUT_OVERLAY_HAS_LEDS)
   {
      for (i = 0; i < ol->active->size; i++)
      {
         const struct overlay_desc *desc = &ol->active->descs[i];
         if (     desc->led
               && (desc->flags & OVERLAY_DESC_HAS_IMAGE)
               && !(lit & (1u << (desc->led - 1))))
            input_overlay_hide_image(ol, want, desc->image_index);
      }
      return;
   }

   /* A map entry is read from the config with no range of its own
    * (unmapped is (unsigned)-1): only a slot the page has is touched. */
   for (i = 0; i < MAX_LEDS; i++)
      if (!(lit & (1u << i)))
         input_overlay_hide_image(ol, want, led_map[i]);
}

void input_overlay_hide_leds(input_overlay_t *ol,
      uint32_t lit, const unsigned *led_map)
{
   if (led_map && ol && ol->active && ol->iface->set_alpha
         && input_overlay_uses_leds(ol))
   {
      ol->flags &= ~INPUT_OVERLAY_ALPHA_UNIFORM;
      input_overlay_apply_leds(ol, lit, led_map, NULL);
   }
}

void input_overlay_alpha_pass(input_overlay_t *ol, float mod,
      bool show_input, float opacity,
      uint32_t lit, const unsigned *led_map)
{
   size_t i;
   size_t n;
   float *want;

   if (!ol || !ol->active || !ol->iface->set_alpha)
      return;

   if (led_map && !input_overlay_uses_leds(ol))
      led_map = NULL;

   if (ol->flags & (INPUT_OVERLAY_GAMEPAD_HIDDEN
                  | INPUT_OVERLAY_STYLUS_HIDDEN))
      mod  = 0.0f;
   n       = ol->active->load_images_size;
   want    = (ol->alpha_sent && n <= ol->alpha_cap) ? ol->alpha_want : NULL;

   if (want)
   {
      if (!show_input && !led_map && !ol->active->motions)
      {
         if (     (ol->flags & INPUT_OVERLAY_ALPHA_UNIFORM)
               && ol->alpha_sent[0] == mod)
            return;
         for (i = 0; i < n; i++)
            input_overlay_set_image_alpha(ol, (unsigned)i, mod);
         if (n)
            ol->flags |= INPUT_OVERLAY_ALPHA_UNIFORM;
         return;
      }
      ol->flags &= ~INPUT_OVERLAY_ALPHA_UNIFORM;
      for (i = 0; i < n; i++)
         want[i] = mod;
   }
   else
   {
      ol->flags &= ~INPUT_OVERLAY_ALPHA_UNIFORM;
      /* Without scratch, send each image directly. */
      for (i = 0; i < n; i++)
      {
         float a = (led_map && input_overlay_image_hidden(ol,
                     (unsigned)i, lit, led_map)) ? 0.0f : mod;
         ol->iface->set_alpha(ol->iface_data, (unsigned)i, a);
      }
   }

   /* A pressed desc is lit, unless the LED driver has hidden its
    * image: that stays hidden whatever is pressed. */
   if (show_input || ol->active->motions)
   {
      for (i = 0; i < ol->active->size; i++)
      {
         const struct overlay_desc *desc = &ol->active->descs[i];
         const struct overlay_v2_motion *m = ol->active->motions
            ? &ol->active->motions[i] : NULL;
         bool pressed = show_input && (m && m->toggle
               ? m->latched : desc->touch_mask != 0);
         float alpha;
         /* A selected modifier or lock stays visible between touches, including
          * on drivers without per-key tint or motion. */
         if (m && m->keycap && (ol->one_handed ||
                  (ol->keyboard_locks & input_overlay_lock_bit(desc->retro_key_idx))))
            pressed = m->pressed;
         if (     (!pressed && !(m && m->duration_ms))
               || !(desc->flags & OVERLAY_DESC_HAS_IMAGE)
               || desc->image_index >= n
               || (!want && led_map && input_overlay_image_hidden(ol,
                     desc->image_index, lit, led_map)))
            continue;
         alpha = pressed && mod > 0.0f ? desc->alpha_mod * opacity : mod;
         if (m && m->duration_ms)
         {
            alpha *= m->visual_opacity;
            if (m->rainbow && ol->iface->set_tint)
               ol->iface->set_tint(ol->iface_data, desc->image_index,
                     overlay_v2_rainbow_rgb(m->phase_us, m->duration_ms));
            else if (m->fixed_rim && ol->iface->set_tint)
               ol->iface->set_tint(ol->iface_data, desc->image_index,
                     overlay_v2_cap_tint(m->visual_scale));
         }
         if (desc->grip && desc->stick.grip_button != OVERLAY_GRIP_OFF &&
               desc->image_index + 1 < n)
         {
            if (want)
               want[desc->image_index + 1] = alpha;
            else
               ol->iface->set_alpha(ol->iface_data, desc->image_index + 1, alpha);
         }
         if ((desc->shaft || (m && m->fixed_rim)) && desc->image_index)
         {
            if (want)
               want[desc->image_index - 1] = alpha;
            else
               ol->iface->set_alpha(ol->iface_data, desc->image_index - 1, alpha);
         }
         if (want)
            want[desc->image_index] = alpha;
         else
            ol->iface->set_alpha(ol->iface_data, desc->image_index,
                  alpha);
      }
   }

   if (want)
   {
      if (led_map)
         input_overlay_apply_leds(ol, lit, led_map, want);
      /* Both arrays cover the page. Skip individual comparisons when
       * all LEDs and highlights stayed the same. */
      if (!memcmp(ol->alpha_sent, want, n * sizeof(*want)))
         return;
      for (i = 0; i < n; i++)
      {
         if (ol->alpha_sent[i] == want[i])
            continue;
         ol->alpha_sent[i] = want[i];
         ol->iface->set_alpha(ol->iface_data, (unsigned)i, want[i]);
      }
   }
}

#endif
