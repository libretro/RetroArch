/* RetroRSX: where the game goes on a 15 kHz CRT TV (video_rsx_crt_tv)
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * In 480i/576i, and in the 240p/288p modes that tools such as CRT Toolset
 * derive from them, the frame buffer has 480 or 576 rows and the TV gets
 * them as two fields: the even rows, then the odd ones. A game line looks
 * steady only when both fields carry it at the same place, so it must fill
 * exactly two rows, and the first of them must be an even one.
 *
 * No PS3 headers here: tests/crt-tv builds it on the computer. */

#ifndef RETRORSX_CRT_TV_H
#define RETRORSX_CRT_TV_H

typedef struct
{
   unsigned x, y, width, height;
} rsx_crt_tv_rect_t;

/* lines: the game's lines as they lie on the screen (its columns when it is
 * turned sideways). aspect: the picture's shape. tv_aspect: the screen's.
 * Returns 0, leaving out alone, when this is no SD screen or the game does
 * not fit it line by line; the usual scaling is right then. */
static int rsx_crt_tv_rect(unsigned screen_w, unsigned screen_h,
      unsigned lines, float aspect, float tv_aspect, rsx_crt_tv_rect_t *out)
{
   unsigned w, h;

   if (     (screen_h != 480 && screen_h != 576)
         || !lines || aspect <= 0.0f || tv_aspect <= 0.0f)
      return 0;

   if (lines * 2 <= screen_h)
      h = lines * 2;
   /* An interlaced or high-resolution game: one row per line. Below two
    * thirds of the screen that would leave a small picture. */
   else if (lines <= screen_h && lines * 3 >= screen_h * 2)
      h = lines;
   else
      return 0;

   /* The rows and columns of an SD screen are not square: its 720 columns
    * span the whole tube, whatever its shape */
   w = (unsigned)((float)h * aspect / tv_aspect
         * (float)screen_w / (float)screen_h + 0.5f);
   w = (w + 1) & ~1u;
   if (w > screen_w)
      w = screen_w;

   out->width  = w;
   out->height = h;
   out->x      = (screen_w - w) / 2;
   out->y      = ((screen_h - h) / 2) & ~1u;
   return 1;
}

#endif
