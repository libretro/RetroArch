/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MENU_OVERLAY_BLEND_H
#define MENU_OVERLAY_BLEND_H

/* The canvas is opaque. Convert the source to the target's opaque
 * representation and blend each native channel over the existing row.
 * Deriving the masks from the conversion covers 565, 1555 and all 4444
 * orders, including GX's opaque RGB5A3 mode. */
static void menu_overlay_blend(uint16_t *dst, unsigned count, uint32_t argb,
      uint16_t (*convert)(uint32_t))
{
   static uint16_t (*last_convert)(uint32_t);
   static unsigned masks[3], units[3], opaque;
   unsigned alpha = argb >> 24, inv = 255 - alpha;
   unsigned src = convert(argb | 0xff000000u);
   unsigned i;
   if (convert != last_convert)
   {
      opaque = convert(0xff000000u);
      masks[0] = convert(0xffff0000u) ^ opaque;
      masks[1] = convert(0xff00ff00u) ^ opaque;
      masks[2] = convert(0xff0000ffu) ^ opaque;
      for (i = 0; i < 3; i++)
         units[i] = masks[i] & (0u - masks[i]);
      last_convert = convert;
   }
   for (i = 0; i < count; i++)
   {
      unsigned out = opaque, c;
      for (c = 0; c < 3; c++)
      {
         unsigned m = masks[c];
         out |= (((src & m) * alpha + (dst[i] & m) * inv
               + 127 * units[c]) / 255) & m;
      }
      dst[i] = (uint16_t)out;
   }
}

#endif
