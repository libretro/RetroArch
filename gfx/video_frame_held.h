/*  RetroArch - A frontend for libretro.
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

/* The software frame a driver's texture holds, so that the cached frame
 * redrawn, under the menu or while paused, is drawn from there instead
 * of being copied in again. */

#ifndef _VIDEO_FRAME_HELD_H
#define _VIDEO_FRAME_HELD_H

#include <boolean.h>
#include <retro_inline.h>

#include "video_driver.h"
#include "gfx_instrument.h"

typedef struct video_frame_held
{
   const void *held_src;   /* NULL: nothing to be drawn again */
   unsigned held_dims;     /* VIDEO_SCALE_PACK */
   unsigned held_pitch;
} video_frame_held_t;

/* Whether @frame is the cached one redrawn, @repeat
 * (video_frame_info_t's frame_repeat), and held */
static INLINE bool video_frame_held_is(const video_frame_held_t *held,
      const void *frame, unsigned dims, unsigned pitch, bool repeat)
{
   if (     !repeat || !frame || frame != held->held_src
         || dims != held->held_dims || pitch != held->held_pitch)
      return false;
   GFX_INSTR_INC(GFX_INSTR_FRAME_KEPT);
   return true;
}

/* @frame went into the texture; NULL when something else did. Not kept
 * under the threaded wrapper, whose buffers are filled again. */
static INLINE void video_frame_held_set(video_frame_held_t *held,
      const void *frame, unsigned dims, unsigned pitch)
{
   held->held_src   = (frame && !video_driver_thread_wrapper_active())
      ? frame : NULL;
   held->held_dims  = dims;
   held->held_pitch = pitch;
}

#endif
